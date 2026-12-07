#include "modules/host/ModuleHost.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>

namespace fs = std::filesystem;

struct CounterService { uint64_t (*ticks)(void); };

int main() {
    rpge::ModuleHost host;
    host.setLogSink([](int, const char*) {});

    const fs::path a = SAMPLE_MODULE_A;
    const fs::path b = SAMPLE_MODULE_B;
    const fs::path live = fs::temp_directory_path() / ("rpge_sample_live" + a.extension().string());
    fs::copy_file(a, live, fs::copy_options::overwrite_existing);

    const std::string name = host.load(live);
    assert(name == "sample");
    assert(host.isLoaded("sample") && host.moduleVersion("sample") == 1);

    auto* svc = static_cast<CounterService*>(host.queryService("sample.counter", 1));
    assert(svc);
    assert(host.queryService("sample.counter", 2) == nullptr);  // versión mínima

    for (int i = 0; i < 3; ++i) host.update(0.016);
    assert(svc->ticks() == 3);
    assert(host.pollReload() == 0);  // nada cambió

    // "Recompilar": sobrescribe la biblioteca con la v2 mientras la v1 está cargada.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    fs::copy_file(b, live, fs::copy_options::overwrite_existing);
    fs::last_write_time(live, fs::file_time_type::clock::now() + std::chrono::seconds(2));
    assert(host.pollReload() == 1);
    assert(host.moduleVersion("sample") == 2);

    svc = static_cast<CounterService*>(host.queryService("sample.counter", 1));
    assert(svc);
    assert(svc->ticks() == 3);        // el estado sobrevivió a la recarga
    host.update(0.016);
    assert(svc->ticks() == 13);       // y el código nuevo se ejecuta (+10)

    // Un archivo corrupto no tumba el módulo: rollback a la versión cargada.
    { std::FILE* f = std::fopen(live.string().c_str(), "wb"); std::fputs("not a library", f); std::fclose(f); }
    fs::last_write_time(live, fs::file_time_type::clock::now() + std::chrono::seconds(4));
    assert(host.pollReload() == 0);
    assert(host.isLoaded("sample") && host.moduleVersion("sample") == 2);
    host.update(0.016);
    svc = static_cast<CounterService*>(host.queryService("sample.counter", 1));
    assert(svc && svc->ticks() == 23);

    assert(host.unload("sample"));
    assert(!host.isLoaded("sample"));
    assert(host.queryService("sample.counter") == nullptr);  // servicios retirados
    fs::remove(live);
    std::cout << "ModuleHostTests OK\n";
    return 0;
}
