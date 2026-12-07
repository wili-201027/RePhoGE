#include "modules/ModuleAPI.h"
#include "modules/fluids/Fluids.h"

#include <memory>
#include <vector>

namespace {
std::vector<std::unique_ptr<fluids::SmokeGrid>> g_grids;
const RpgeHostApi* g_host = nullptr;
struct FluidsService {
    int (*createSmoke)(int nx, int ny, int nz, float cell);
    void (*addSource)(int h, int x, int y, int z, float density, float temperature);
    float (*totalDensity)(int h);
};
fluids::SmokeGrid* get(int h) { return h >= 0 && h < static_cast<int>(g_grids.size()) ? g_grids[h].get() : nullptr; }
int svcCreate(int x, int y, int z, float c) { g_grids.push_back(std::make_unique<fluids::SmokeGrid>(x, y, z, c)); return static_cast<int>(g_grids.size()) - 1; }
void svcSrc(int h, int x, int y, int z, float d, float t) { if (auto* g = get(h)) g->addSource(x, y, z, d, t); }
float svcTotal(int h) { auto* g = get(h); return g ? g->totalDensity() : 0.0f; }
FluidsService g_service = {svcCreate, svcSrc, svcTotal};
int onLoad(const RpgeHostApi* host, const void*, uint64_t) { g_host = host; host->registerService("fluids", 1, &g_service); return 0; }
void onUpdate(double dt) { for (auto& g : g_grids) g->step(static_cast<float>(dt)); }
void onUnload() { if (g_host) g_host->unregisterService("fluids", &g_service); g_grids.clear(); }
const RpgeModuleDesc desc = {RPGE_ABI_VERSION, "fluids", 1, onLoad, onUpdate, nullptr, onUnload};
}  // namespace
extern "C" RPGE_EXPORT const RpgeModuleDesc* rpge_module_describe(void) { return &desc; }
