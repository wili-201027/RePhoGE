#pragma once
#include "modules/ModuleAPI.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace rpge {

// Carga, actualiza, recarga en caliente y descarga módulos dinámicos.
//
// Recarga: la biblioteca se COPIA a un archivo temporal antes de cargarla, de
// modo que el compilador puede sobrescribir el original mientras el módulo
// está en uso (imprescindible en Windows). pollReload() compara la fecha del
// original; si cambió serializa el estado (onSave), descarga, carga la nueva y
// se lo entrega (onLoad). Si la nueva versión falla, se restaura la anterior.
class ModuleHost {
public:
    ModuleHost();
    ~ModuleHost();
    ModuleHost(const ModuleHost&) = delete;
    ModuleHost& operator=(const ModuleHost&) = delete;

    // Devuelve el nombre del módulo o "" si falla (ver lastError()).
    std::string load(const std::filesystem::path& library);
    bool unload(const std::string& name);
    bool reload(const std::string& name);
    // Recarga los módulos cuyo archivo cambió. Devuelve cuántos recargó.
    int pollReload();
    void update(double dt);
    void unloadAll();

    bool isLoaded(const std::string& name) const;
    std::vector<std::string> loadedModules() const;
    uint32_t moduleVersion(const std::string& name) const;
    const std::string& lastError() const { return lastError_; }

    // Servicios entre módulos / motor.
    bool registerService(const std::string& name, uint32_t version, void* iface,
                         const std::string& owner = "<host>");
    void* queryService(const std::string& name, uint32_t minVersion = 0) const;

    // Mensajes de log de los módulos (por defecto stderr).
    using LogSink = void (*)(int level, const char* message);
    void setLogSink(LogSink sink) { logSink_ = sink; }

private:
    struct Module;
    struct Service {
        uint32_t version = 0;
        void* iface = nullptr;
        std::string owner;
    };

    bool open(Module& module, const void* state, uint64_t stateSize);
    void close(Module& module);
    void dropServicesOf(const std::string& owner);
    void fail(const std::string& message);

    std::vector<std::unique_ptr<Module>> modules_;
    std::map<std::string, Service> services_;
    mutable std::mutex mutex_;
    std::string lastError_;
    std::string currentOwner_ = "<host>";
    LogSink logSink_ = nullptr;
    RpgeHostApi api_{};
    std::uint64_t tempCounter_ = 0;
};

}  // namespace rpge
