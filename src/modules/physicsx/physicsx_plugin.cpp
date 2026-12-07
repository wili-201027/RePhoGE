#include "modules/ModuleAPI.h"
#include "modules/physicsx/CCD.h"
#include "modules/physicsx/Fracture.h"

namespace {
// Servicio C: barrido esfera-AABB y número de fragmentos (para scripts/otros módulos).
struct PhysicsxService {
    int (*sweepSphereAabb)(const double p0[3], const double d[3], double r, const double mn[3],
                           const double mx[3], double* tOut);
};
int svcSweep(const double p0[3], const double d[3], double r, const double mn[3], const double mx[3], double* t) {
    physicsx::SweepHit h = physicsx::sweepSphereAabb(Vec3(p0[0], p0[1], p0[2]), Vec3(d[0], d[1], d[2]), r,
                                                     Vec3(mn[0], mn[1], mn[2]), Vec3(mx[0], mx[1], mx[2]));
    if (t) *t = h.t;
    return h.hit ? 1 : 0;
}
PhysicsxService g_service = {svcSweep};
const RpgeHostApi* g_host = nullptr;

int onLoad(const RpgeHostApi* host, const void*, uint64_t) {
    g_host = host;
    host->registerService("physicsx", 1, &g_service);
    return 0;
}
void onUnload() { if (g_host) g_host->unregisterService("physicsx", &g_service); }
const RpgeModuleDesc desc = {RPGE_ABI_VERSION, "physicsx", 1, onLoad, nullptr, nullptr, onUnload};
}  // namespace

extern "C" RPGE_EXPORT const RpgeModuleDesc* rpge_module_describe(void) { return &desc; }
