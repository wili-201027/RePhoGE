// Módulo de ejemplo v2 (recarga de v1): cuenta actualizaciones y conserva el contador al recargar.
#include "modules/ModuleAPI.h"
#include <cstring>

namespace {
struct State { uint64_t ticks = 0; };
State g_state;
const RpgeHostApi* g_host = nullptr;
struct CounterService { uint64_t (*ticks)(void); } g_service = {[]() { return g_state.ticks; }};

int onLoad(const RpgeHostApi* host, const void* saved, uint64_t size) {
    g_host = host;
    if (saved && size == sizeof(State)) std::memcpy(&g_state, saved, sizeof(State));
    host->registerService("sample.counter", 1, &g_service);
    host->log(RPGE_LOG_INFO, "sample v2 loaded");
    return 0;
}
void onUpdate(double) { g_state.ticks += 10; }  // comportamiento nuevo tras la recarga
uint64_t onSave(void* buffer, uint64_t capacity) {
    if (buffer && capacity >= sizeof(State)) std::memcpy(buffer, &g_state, sizeof(State));
    return sizeof(State);
}
void onUnload() {}
const RpgeModuleDesc desc = {RPGE_ABI_VERSION, "sample", 2, onLoad, onUpdate, onSave, onUnload};
}  // namespace

extern "C" RPGE_EXPORT const RpgeModuleDesc* rpge_module_describe(void) { return &desc; }
