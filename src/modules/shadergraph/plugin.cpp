#include "modules/ModuleAPI.h"
#include "modules/shadergraph/ShaderGraph.h"

#include <cstring>

namespace {
struct ShaderGraphService {
    // Convierte un grafo en texto a shader. dialect: 0 GLSL, 1 HLSL.
    // Devuelve el tamaño necesario (incluye NUL), o -1 si el grafo es inválido
    // (el motivo se copia en out).
    int64_t (*generate)(const char* graphText, int dialect, char* out, uint64_t capacity);
};

int64_t generate(const char* text, int dialect, char* out, uint64_t cap) {
    shadergraph::Graph g;
    std::string err;
    std::string result;
    int64_t code;
    if (!text || !shadergraph::Graph::parse(text, g, err)) {
        result = err.empty() ? "null graph" : err;
        code = -1;
    } else {
        auto r = g.generate(dialect == 1 ? shadergraph::Dialect::HLSL : shadergraph::Dialect::GLSL);
        if (!r.ok) { result = r.errors.empty() ? "invalid graph" : r.errors.front(); code = -1; }
        else { result = r.source; code = static_cast<int64_t>(result.size() + 1); }
    }
    if (out && cap) {
        const size_t n = std::min<size_t>(result.size(), static_cast<size_t>(cap - 1));
        std::memcpy(out, result.data(), n);
        out[n] = 0;
    }
    return code == -1 ? -1 : code;
}

ShaderGraphService g_service = {generate};
const RpgeHostApi* g_host = nullptr;

int onLoad(const RpgeHostApi* host, const void*, uint64_t) {
    g_host = host;
    host->registerService("shadergraph", 1, &g_service);
    return 0;
}
void onUnload() { if (g_host) g_host->unregisterService("shadergraph", &g_service); }
const RpgeModuleDesc desc = {RPGE_ABI_VERSION, "shadergraph", 1, onLoad, nullptr, nullptr, onUnload};
}  // namespace

extern "C" RPGE_EXPORT const RpgeModuleDesc* rpge_module_describe(void) { return &desc; }
