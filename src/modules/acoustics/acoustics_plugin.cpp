#include "modules/ModuleAPI.h"
#include "modules/acoustics/Acoustics.h"

namespace {
struct AcousticsService {
    // Devuelve ganancia/pan/doppler/lowpass/reverbSend para listener y fuente (sin portales).
    int (*evaluate)(const double lpos[3], const double lfwd[3], const double spos[3], double out[5]);
};
acoustics::AcousticScene g_scene;
int svcEvaluate(const double lp[3], const double lf[3], const double sp[3], double out[5]) {
    acoustics::Listener l; l.position = Vec3(lp[0], lp[1], lp[2]); l.forward = Vec3(lf[0], lf[1], lf[2]);
    acoustics::Source s; s.position = Vec3(sp[0], sp[1], sp[2]);
    const acoustics::Result r = g_scene.evaluate(l, s);
    out[0] = r.gain; out[1] = r.pan; out[2] = r.dopplerPitch; out[3] = r.lowpassHz; out[4] = r.reverbSend;
    return r.occluded ? 1 : 0;
}
AcousticsService g_service = {svcEvaluate};
const RpgeHostApi* g_host = nullptr;
int onLoad(const RpgeHostApi* host, const void*, uint64_t) { g_host = host; host->registerService("acoustics", 1, &g_service); return 0; }
void onUnload() { if (g_host) g_host->unregisterService("acoustics", &g_service); }
const RpgeModuleDesc desc = {RPGE_ABI_VERSION, "acoustics", 1, onLoad, nullptr, nullptr, onUnload};
}  // namespace
extern "C" RPGE_EXPORT const RpgeModuleDesc* rpge_module_describe(void) { return &desc; }
