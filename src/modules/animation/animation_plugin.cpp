#include "modules/ModuleAPI.h"
#include "modules/animation/Animation.h"

namespace {
// Servicio C mínimo: IK two-bone para scripts y otros módulos (posiciones xyz en double).
struct AnimationService {
    int (*twoBoneIk)(const double root[3], double l1, double l2, const double target[3], const double pole[3],
                     double midOut[3], double endOut[3]);
};
int svcTwoBone(const double r[3], double l1, double l2, const double t[3], const double p[3], double m[3], double e[3]) {
    auto res = anim::solveTwoBoneLengths(Vec3(r[0], r[1], r[2]), l1, l2, Vec3(t[0], t[1], t[2]), Vec3(p[0], p[1], p[2]));
    m[0] = res.mid.x; m[1] = res.mid.y; m[2] = res.mid.z;
    e[0] = res.end.x; e[1] = res.end.y; e[2] = res.end.z;
    return res.reached ? 1 : 0;
}
AnimationService g_service = {svcTwoBone};
const RpgeHostApi* g_host = nullptr;
int onLoad(const RpgeHostApi* host, const void*, uint64_t) { g_host = host; host->registerService("animation", 1, &g_service); return 0; }
void onUnload() { if (g_host) g_host->unregisterService("animation", &g_service); }
const RpgeModuleDesc desc = {RPGE_ABI_VERSION, "animation", 1, onLoad, nullptr, nullptr, onUnload};
}  // namespace
extern "C" RPGE_EXPORT const RpgeModuleDesc* rpge_module_describe(void) { return &desc; }
