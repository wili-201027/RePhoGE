#pragma once
// Pila de postproceso: configuración de efectos, orden de pasadas y referencia
// CPU de las matemáticas (para tests). Los shaders GLSL están en shaders/.
// El render real consume buildPassList(): cada pasada dice qué shader usar,
// qué lee, qué escribe, a qué escala y los push constants ya empaquetados.
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace postfx {

enum class Tonemap : std::uint32_t { None = 0, Reinhard = 1, ACES = 2, AgXLite = 3 };

struct Bloom { bool enabled = true; float threshold = 1.0f, knee = 0.5f, intensity = 0.5f; int mips = 5; };
struct ColorGrade { bool enabled = true; float lift[3] = {0, 0, 0}, gamma[3] = {1, 1, 1}, gain[3] = {1, 1, 1};
                    float saturation = 1.0f, contrast = 1.0f; };
struct Vignette { bool enabled = true; float intensity = 0.35f, smoothness = 0.6f; };
struct ChromaticAberration { bool enabled = false; float strength = 0.002f; };
struct Grain { bool enabled = false; float amount = 0.03f; };
struct Ssao { bool enabled = false; float radius = 0.5f, bias = 0.03f, intensity = 1.0f; int samples = 12; };
struct Dof { bool enabled = false; float focusDistance = 8.0f, focusRange = 4.0f, maxBlurPixels = 8.0f; };

struct Settings {
    Tonemap tonemap = Tonemap::ACES;
    float exposure = 1.0f;
    Bloom bloom; ColorGrade grade; Vignette vignette; ChromaticAberration chroma; Grain grain; Ssao ssao; Dof dof;
};

struct PassDesc {
    std::string name;
    std::string shader;                  // archivo en shaders/ (sin .spv)
    std::vector<std::string> inputs;     // nombres de recursos (render targets lógicos)
    std::string output;
    float resolutionScale = 1.0f;        // respecto a la resolución de salida
    std::array<float, 24> push{};        // push constants ya empaquetados (floats)
    int pushCount = 0;
};

struct TargetLifetime {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::size_t firstWrite = 0;
    std::size_t lastUse = 0;
};

// Returns one physical allocation index per logical target. Allocations can
// be reused only when dimensions match and lifetimes do not overlap.
std::vector<std::size_t> aliasTransientTargets(
    const std::vector<TargetLifetime>& targets);

class PostProcessStack {
public:
    Settings settings;
    // Recursos de entrada esperados: "sceneColor", "depth". Salida final: "postColor".
    std::vector<PassDesc> buildPassList(std::uint32_t frameIndex = 0) const;
};

// ---- Referencia CPU (idéntica a composite.frag) ------------------------------
struct Rgb { float r, g, b; };
Rgb tonemapAces(Rgb c);      // Narkowicz fit
Rgb tonemapReinhard(Rgb c);
Rgb applyTonemap(Tonemap op, Rgb c, float exposure);
Rgb bloomPrefilter(Rgb c, float threshold, float knee);   // soft threshold (Unity/Karis)
float vignetteFactor(float u, float v, float intensity, float smoothness);
Rgb applyGrade(Rgb c, const ColorGrade& g);
float luminance(Rgb c);

}  // namespace postfx
