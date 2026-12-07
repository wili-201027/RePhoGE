#include "modules/ModuleAPI.h"
#include "modules/navigation/NavMesh.h"
#include "modules/navigation/NavigationService.h"

#include <memory>
#include <vector>

namespace {
std::vector<std::unique_ptr<nav::NavMesh>> g_meshes;
const RpgeHostApi* g_host = nullptr;

nav::NavMesh* get(int h) {
    return h >= 0 && h < static_cast<int>(g_meshes.size()) ? g_meshes[h].get() : nullptr;
}

int svcCreate() {
    for (size_t i = 0; i < g_meshes.size(); ++i)
        if (!g_meshes[i]) { g_meshes[i] = std::make_unique<nav::NavMesh>(); return static_cast<int>(i); }
    g_meshes.push_back(std::make_unique<nav::NavMesh>());
    return static_cast<int>(g_meshes.size() - 1);
}
void svcDestroy(int h) { if (get(h)) g_meshes[h].reset(); }

int svcBuild(int h, const float* v, uint32_t vc, const uint32_t* idx, uint32_t ic, const float* prm) {
    nav::NavMesh* m = get(h);
    if (!m || !v || !idx) return 0;
    nav::Params p;
    if (prm) { p.cellSize = prm[0]; p.agentHeight = prm[1]; p.agentRadius = prm[2];
               p.maxSlopeDeg = prm[3]; p.maxStep = prm[4]; }
    std::vector<nav::Triangle> tris;
    tris.reserve(ic / 3);
    for (uint32_t i = 0; i + 2 < ic; i += 3) {
        if (idx[i] >= vc || idx[i + 1] >= vc || idx[i + 2] >= vc) return 0;
        const auto vert = [&](uint32_t k) { return nav::Vec{v[3 * k], v[3 * k + 1], v[3 * k + 2]}; };
        tris.push_back({vert(idx[i]), vert(idx[i + 1]), vert(idx[i + 2])});
    }
    return m->build(tris.data(), tris.size(), p) ? 1 : 0;
}

int svcFindPath(int h, const float* s, const float* e, float* out, uint32_t maxPoints) {
    nav::NavMesh* m = get(h);
    if (!m || !s || !e || !out) return 0;
    static thread_local std::vector<nav::Vec> path;
    if (!m->findPath({s[0], s[1], s[2]}, {e[0], e[1], e[2]}, path)) return 0;
    const uint32_t count = static_cast<uint32_t>(path.size() < maxPoints ? path.size() : maxPoints);
    for (uint32_t i = 0; i < count; ++i) { out[3 * i] = path[i].x; out[3 * i + 1] = path[i].y; out[3 * i + 2] = path[i].z; }
    return static_cast<int>(count);
}
int svcBox(int h, const float* a, const float* b) {
    nav::NavMesh* m = get(h);
    return m && a && b ? m->addBoxObstacle({a[0], a[1], a[2]}, {b[0], b[1], b[2]}) : -1;
}
int svcCircle(int h, float x, float z, float r, float y0, float y1) {
    nav::NavMesh* m = get(h);
    return m ? m->addCircleObstacle(x, z, r, y0, y1) : -1;
}
int svcRemove(int h, int id) { nav::NavMesh* m = get(h); return m && m->removeObstacle(id) ? 1 : 0; }
uint32_t svcPolys(int h) { nav::NavMesh* m = get(h); return m ? static_cast<uint32_t>(m->polygonCount()) : 0; }

RpgeNavigationService g_service = {sizeof(RpgeNavigationService), svcCreate, svcDestroy, svcBuild,
                                   svcFindPath, svcBox, svcCircle, svcRemove, svcPolys};

int onLoad(const RpgeHostApi* host, const void*, uint64_t) {
    g_host = host;
    return host->registerService("navigation", 1, &g_service) ? 0 : 1;
}
void onUnload() { if (g_host) g_host->unregisterService("navigation", &g_service); g_meshes.clear(); }
const RpgeModuleDesc desc = {RPGE_ABI_VERSION, "navigation", 1, onLoad, nullptr, nullptr, onUnload};
}  // namespace

extern "C" RPGE_EXPORT const RpgeModuleDesc* rpge_module_describe(void) { return &desc; }
