#include "modules/host/ModuleHost.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <system_error>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace rpge {
namespace fs = std::filesystem;

namespace {
ModuleHost* g_activeHost = nullptr;  // el host que atiende los callbacks C

#if defined(_WIN32)
using LibHandle = HMODULE;
LibHandle openLib(const fs::path& p) { return LoadLibraryW(p.wstring().c_str()); }
void* symbol(LibHandle h, const char* n) {
    return reinterpret_cast<void*>(GetProcAddress(h, n));
}
void closeLib(LibHandle h) { if (h) FreeLibrary(h); }
std::string libError() { return "LoadLibrary error " + std::to_string(GetLastError()); }
#else
using LibHandle = void*;
LibHandle openLib(const fs::path& p) { return dlopen(p.c_str(), RTLD_NOW | RTLD_LOCAL); }
void* symbol(LibHandle h, const char* n) { return dlsym(h, n); }
void closeLib(LibHandle h) { if (h) dlclose(h); }
std::string libError() { const char* e = dlerror(); return e ? e : "dlopen error"; }
#endif

void defaultLog(int level, const char* message) {
    static const char* tags[] = {"[module]", "[module:warn]", "[module:error]"};
    std::fprintf(stderr, "%s %s\n", tags[level < 0 || level > 2 ? 0 : level], message);
}
}  // namespace

struct ModuleHost::Module {
    fs::path original;
    fs::path temp;
    fs::file_time_type stamp{};
    LibHandle handle = nullptr;
    const RpgeModuleDesc* desc = nullptr;
    std::string name;
};

ModuleHost::ModuleHost() {
    api_.abiVersion = RPGE_ABI_VERSION;
    api_.structSize = sizeof(RpgeHostApi);
    api_.log = [](int level, const char* message) {
        if (g_activeHost && g_activeHost->logSink_) g_activeHost->logSink_(level, message);
        else defaultLog(level, message);
    };
    api_.registerService = [](const char* name, uint32_t version, void* iface) -> int {
        return g_activeHost && name &&
            g_activeHost->registerService(name, version, iface, g_activeHost->currentOwner_) ? 1 : 0;
    };
    api_.queryService = [](const char* name, uint32_t minVersion) -> void* {
        return g_activeHost && name ? g_activeHost->queryService(name, minVersion) : nullptr;
    };
    api_.unregisterService = [](const char* name, void* iface) {
        if (!g_activeHost || !name) return;
        std::lock_guard<std::mutex> lock(g_activeHost->mutex_);
        auto it = g_activeHost->services_.find(name);
        if (it != g_activeHost->services_.end() && it->second.iface == iface)
            g_activeHost->services_.erase(it);
    };
    g_activeHost = this;
}

ModuleHost::~ModuleHost() {
    unloadAll();
    if (g_activeHost == this) g_activeHost = nullptr;
}

void ModuleHost::fail(const std::string& message) {
    lastError_ = message;
    api_.log(RPGE_LOG_ERROR, message.c_str());
}

bool ModuleHost::open(Module& m, const void* state, uint64_t stateSize) {
    std::error_code ec;
    m.stamp = fs::last_write_time(m.original, ec);
    if (ec) { fail("cannot stat " + m.original.string()); return false; }

    // Copia temporal única: el original queda libre para recompilar.
    fs::path dir = fs::temp_directory_path(ec) / "rephoge_modules";
    fs::create_directories(dir, ec);
    m.temp = dir / (std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
        std::to_string(tempCounter_++) + "_" + m.original.filename().string());
    fs::copy_file(m.original, m.temp, fs::copy_options::overwrite_existing, ec);
    if (ec) { fail("cannot copy module: " + ec.message()); return false; }

    m.handle = openLib(m.temp);
    if (!m.handle) { fail(libError()); fs::remove(m.temp, ec); return false; }
    auto describe = reinterpret_cast<RpgeDescribeFn>(symbol(m.handle, RPGE_DESCRIBE_SYMBOL));
    if (!describe) {
        fail(m.original.string() + ": missing " RPGE_DESCRIBE_SYMBOL);
        close(m); return false;
    }
    m.desc = describe();
    if (!m.desc || m.desc->abiVersion != RPGE_ABI_VERSION || !m.desc->name) {
        fail(m.original.string() + ": incompatible ABI");
        close(m); return false;
    }
    m.name = m.desc->name;
    currentOwner_ = m.name;
    const int rc = m.desc->onLoad
        ? m.desc->onLoad(&api_, state, stateSize) : 0;
    currentOwner_ = "<host>";
    if (rc != 0) {
        fail(m.name + ": onLoad failed (" + std::to_string(rc) + ")");
        dropServicesOf(m.name);
        close(m); return false;
    }
    return true;
}

void ModuleHost::close(Module& m) {
    closeLib(m.handle);
    m.handle = nullptr;
    m.desc = nullptr;
    std::error_code ec;
    if (!m.temp.empty()) fs::remove(m.temp, ec);
    m.temp.clear();
}

void ModuleHost::dropServicesOf(const std::string& owner) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = services_.begin(); it != services_.end();) {
        if (it->second.owner == owner) it = services_.erase(it);
        else ++it;
    }
}

std::string ModuleHost::load(const fs::path& library) {
    auto m = std::make_unique<Module>();
    m->original = fs::absolute(library);
    if (!open(*m, nullptr, 0)) return {};
    if (isLoaded(m->name)) {
        fail("module already loaded: " + m->name);
        if (m->desc && m->desc->onUnload) m->desc->onUnload();
        close(*m);
        return {};
    }
    std::string name = m->name;
    modules_.push_back(std::move(m));
    return name;
}

bool ModuleHost::unload(const std::string& name) {
    for (auto it = modules_.begin(); it != modules_.end(); ++it) {
        if ((*it)->name != name) continue;
        if ((*it)->desc && (*it)->desc->onUnload) (*it)->desc->onUnload();
        dropServicesOf(name);
        close(**it);
        modules_.erase(it);
        return true;
    }
    return false;
}

bool ModuleHost::reload(const std::string& name) {
    for (auto& mp : modules_) {
        Module& m = *mp;
        if (m.name != name) continue;
        std::vector<unsigned char> state;
        if (m.desc && m.desc->onSave) {
            const uint64_t size = m.desc->onSave(nullptr, 0);
            state.resize(size);
            if (size) m.desc->onSave(state.data(), size);
        }
        const fs::path oldTemp = m.temp;  // para el rollback
        const fs::path original = m.original;
        // Se mantiene el módulo viejo cargado hasta saber que el nuevo abre.
        Module candidate;
        candidate.original = original;
        if (m.desc && m.desc->onUnload) m.desc->onUnload();
        dropServicesOf(name);
        closeLib(m.handle); m.handle = nullptr; m.desc = nullptr;
        if (open(candidate, state.data(), state.size()) && candidate.name == name) {
            std::error_code ec;
            fs::remove(oldTemp, ec);
            m.temp = candidate.temp; m.handle = candidate.handle;
            m.desc = candidate.desc; m.stamp = candidate.stamp;
            return true;
        }
        if (!candidate.name.empty() && candidate.name != name && candidate.handle) {
            if (candidate.desc && candidate.desc->onUnload) candidate.desc->onUnload();
            dropServicesOf(candidate.name);
            close(candidate);
            fail("reloaded library changed module name");
        }
        // Rollback: la copia temporal anterior sigue en disco.
        m.handle = openLib(oldTemp);
        if (m.handle) {
            auto describe = reinterpret_cast<RpgeDescribeFn>(symbol(m.handle, RPGE_DESCRIBE_SYMBOL));
            m.desc = describe ? describe() : nullptr;
            if (m.desc) {
                currentOwner_ = name;
                if (m.desc->onLoad) m.desc->onLoad(&api_, state.data(), state.size());
                currentOwner_ = "<host>";
                m.temp = oldTemp;
                std::error_code ec;
                m.stamp = fs::last_write_time(m.original, ec);  // no reintentar en bucle
                return false;
            }
        }
        // Rollback imposible: el módulo queda descargado.
        std::error_code ec;
        fs::remove(oldTemp, ec);
        for (auto it = modules_.begin(); it != modules_.end(); ++it)
            if (it->get() == &m) { modules_.erase(it); break; }
        return false;
    }
    return false;
}

int ModuleHost::pollReload() {
    std::vector<std::string> stale;
    for (auto& m : modules_) {
        std::error_code ec;
        const auto now = fs::last_write_time(m->original, ec);
        if (!ec && now != m->stamp) stale.push_back(m->name);
    }
    int count = 0;
    for (const auto& name : stale) if (reload(name)) ++count;
    return count;
}

void ModuleHost::update(double dt) {
    for (auto& m : modules_)
        if (m->desc && m->desc->onUpdate) m->desc->onUpdate(dt);
}

void ModuleHost::unloadAll() {
    while (!modules_.empty()) unload(modules_.back()->name);
    std::lock_guard<std::mutex> lock(mutex_);
    services_.clear();
}

bool ModuleHost::isLoaded(const std::string& name) const {
    return std::any_of(modules_.begin(), modules_.end(),
        [&](const std::unique_ptr<Module>& m) { return m->name == name; });
}

std::vector<std::string> ModuleHost::loadedModules() const {
    std::vector<std::string> out;
    for (const auto& m : modules_) out.push_back(m->name);
    return out;
}

uint32_t ModuleHost::moduleVersion(const std::string& name) const {
    for (const auto& m : modules_)
        if (m->name == name && m->desc) return m->desc->version;
    return 0;
}

bool ModuleHost::registerService(const std::string& name, uint32_t version, void* iface,
                                 const std::string& owner) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (services_.count(name)) return false;
    services_[name] = {version, iface, owner};
    return true;
}

void* ModuleHost::queryService(const std::string& name, uint32_t minVersion) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = services_.find(name);
    return (it != services_.end() && it->second.version >= minVersion)
        ? it->second.iface : nullptr;
}

}  // namespace rpge
