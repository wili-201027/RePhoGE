#include "modules/ModuleAPI.h"
#include "modules/streaming/Streaming.h"

#include <memory>

namespace {
std::unique_ptr<streaming::LevelStreamer> g_streamer;
const RpgeHostApi* g_host = nullptr;
struct StreamingService {
    void (*addChunk)(int id, double x, double y, double z);
    int (*update)(double x, double y, double z, double budgetMs);
    int (*isLoaded)(int id);
};
void svcAdd(int id, double x, double y, double z) { if (g_streamer) g_streamer->addChunk(id, Vec3(x, y, z)); }
int svcUpdate(double x, double y, double z, double b) { return g_streamer ? g_streamer->update(Vec3(x, y, z), b) : 0; }
int svcLoaded(int id) { return g_streamer && g_streamer->state(id) == streaming::ChunkState::Loaded; }
StreamingService g_service = {svcAdd, svcUpdate, svcLoaded};

int onLoad(const RpgeHostApi* host, const void*, uint64_t) {
    g_host = host;
    g_streamer = std::make_unique<streaming::LevelStreamer>(2);
    // El motor define qué significa cargar un chunk registrando LoadFn por su cuenta (API C++ del núcleo)
    // o delegando en scripts; el plugin solo ofrece la planificación.
    host->registerService("streaming", 1, &g_service);
    return 0;
}
void onUnload() { if (g_host) g_host->unregisterService("streaming", &g_service); g_streamer.reset(); }
const RpgeModuleDesc desc = {RPGE_ABI_VERSION, "streaming", 1, onLoad, nullptr, nullptr, onUnload};
}  // namespace
extern "C" RPGE_EXPORT const RpgeModuleDesc* rpge_module_describe(void) { return &desc; }
