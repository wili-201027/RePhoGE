#include "modules/ModuleAPI.h"
#include "modules/particles/ParticleSystem.h"

#include <memory>
#include <vector>

namespace {
std::vector<std::unique_ptr<particles::ParticleSystem>> g_systems;
const RpgeHostApi* g_host = nullptr;
struct ParticlesService {
    int (*create)(unsigned maxParticles);
    void (*burst)(int handle, unsigned count);
    void (*setPosition)(int handle, float x, float y, float z);
    unsigned (*count)(int handle);
};
particles::ParticleSystem* get(int h) { return h >= 0 && h < static_cast<int>(g_systems.size()) ? g_systems[h].get() : nullptr; }
int svcCreate(unsigned n) { g_systems.push_back(std::make_unique<particles::ParticleSystem>(n)); return static_cast<int>(g_systems.size()) - 1; }
void svcBurst(int h, unsigned c) { if (auto* s = get(h)) s->burst(c); }
void svcPos(int h, float x, float y, float z) { if (auto* s = get(h)) s->emitter.position = {x, y, z}; }
unsigned svcCount(int h) { auto* s = get(h); return s ? static_cast<unsigned>(s->count()) : 0u; }
ParticlesService g_service = {svcCreate, svcBurst, svcPos, svcCount};

int onLoad(const RpgeHostApi* host, const void*, uint64_t) { g_host = host; host->registerService("particles", 1, &g_service); return 0; }
void onUpdate(double dt) { for (auto& s : g_systems) s->update(static_cast<float>(dt)); }
void onUnload() { if (g_host) g_host->unregisterService("particles", &g_service); g_systems.clear(); }
const RpgeModuleDesc desc = {RPGE_ABI_VERSION, "particles", 1, onLoad, onUpdate, nullptr, onUnload};
}  // namespace
extern "C" RPGE_EXPORT const RpgeModuleDesc* rpge_module_describe(void) { return &desc; }
