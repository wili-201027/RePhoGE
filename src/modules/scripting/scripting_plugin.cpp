#include "modules/ModuleAPI.h"
#include "modules/scripting/VisualScript.h"

#include <cmath>
#include <string>

namespace {
script::ScriptRuntime g_runtime;
const RpgeHostApi* g_host = nullptr;

struct ScriptingService {
    int (*load)(const char* path);
    void (*fireEvent)(const char* name);
    double (*getVar)(const char* name);
    void (*setVar)(const char* name, double value);
};
int svcLoad(const char* p) { return g_runtime.load(p) ? 1 : 0; }
void svcFire(const char* n) { g_runtime.fireEvent(n); }
double svcGet(const char* n) { return g_runtime.var(n); }
void svcSet(const char* n, double v) { g_runtime.setVar(n, v); }
ScriptingService g_service = {svcLoad, svcFire, svcGet, svcSet};

int onLoad(const RpgeHostApi* host, const void* saved, uint64_t size) {
    g_host = host;
    g_runtime.registerFunction("sin", [](const double* a, int n) { return n > 0 ? std::sin(a[0]) : 0.0; });
    g_runtime.registerFunction("sqrt", [](const double* a, int n) { return n > 0 ? std::sqrt(a[0]) : 0.0; });
    g_runtime.registerFunction("min", [](const double* a, int n) { return n > 1 ? std::fmin(a[0], a[1]) : 0.0; });
    g_runtime.registerFunction("max", [](const double* a, int n) { return n > 1 ? std::fmax(a[0], a[1]) : 0.0; });
    g_runtime.printSink = [](const std::string& s) { if (g_host) g_host->log(RPGE_LOG_INFO, s.c_str()); };
    if (saved && size) g_runtime.restoreState(std::string(static_cast<const char*>(saved), static_cast<size_t>(size)));
    host->registerService("scripting", 1, &g_service);
    return 0;
}
void onUpdate(double dt) { g_runtime.update(dt); }
uint64_t onSave(void* buf, uint64_t cap) {
    const std::string s = g_runtime.saveState();
    if (buf && cap >= s.size()) std::copy(s.begin(), s.end(), static_cast<char*>(buf));
    return s.size();
}
void onUnload() { if (g_host) g_host->unregisterService("scripting", &g_service); }
const RpgeModuleDesc desc = {RPGE_ABI_VERSION, "scripting", 1, onLoad, onUpdate, onSave, onUnload};
}  // namespace
extern "C" RPGE_EXPORT const RpgeModuleDesc* rpge_module_describe(void) { return &desc; }
