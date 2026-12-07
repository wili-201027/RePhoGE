#include "modules/ModuleAPI.h"
#include "modules/postprocess/PostProcess.h"

namespace {
postfx::PostProcessStack g_stack;
const RpgeHostApi* g_host = nullptr;
struct PostProcessService {
    void (*setExposure)(float exposure);
    void (*setBloom)(int enabled, float threshold, float intensity);
    void (*setTonemap)(unsigned op);   // 0 none, 1 reinhard, 2 aces, 3 agx-lite
    unsigned (*passCount)(void);
};
void svcExposure(float e) { g_stack.settings.exposure = e; }
void svcBloom(int en, float t, float i) { g_stack.settings.bloom.enabled = en != 0; g_stack.settings.bloom.threshold = t; g_stack.settings.bloom.intensity = i; }
void svcTonemap(unsigned op) { g_stack.settings.tonemap = static_cast<postfx::Tonemap>(op & 3u); }
unsigned svcPasses() { return static_cast<unsigned>(g_stack.buildPassList().size()); }
PostProcessService g_service = {svcExposure, svcBloom, svcTonemap, svcPasses};
int onLoad(const RpgeHostApi* host, const void*, uint64_t) { g_host = host; host->registerService("postprocess", 1, &g_service); return 0; }
void onUnload() { if (g_host) g_host->unregisterService("postprocess", &g_service); }
const RpgeModuleDesc desc = {RPGE_ABI_VERSION, "postprocess", 1, onLoad, nullptr, nullptr, onUnload};
}  // namespace
extern "C" RPGE_EXPORT const RpgeModuleDesc* rpge_module_describe(void) { return &desc; }
