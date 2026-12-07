#pragma once
// Shader Graph PBR: grafo de nodos -> GLSL 450 (Vulkan) o HLSL.
// Pipeline: validate() (tipos, ciclos) -> orden topológico solo de lo alcanzable
// desde Output (eliminación de código muerto) -> generate().
#include <cstdint>
#include <string>
#include <vector>

namespace shadergraph {

enum class NodeKind {
    Constant, UV, Time, WorldPosition, WorldNormal, ViewDirection,
    TextureSample, Triplanar,
    Add, Subtract, Multiply, Divide, Lerp, Saturate, Dot, Normalize,
    Fresnel, Power, Remap, OutputPBR
};

enum class Dialect { GLSL, HLSL };

struct Link { int node = -1; };  // nodo de origen (-1 = sin conectar)

struct Node {
    int id = 0;
    NodeKind kind = NodeKind::Constant;
    std::vector<double> values;   // Constant: 1..4 componentes; Triplanar: {escala}
    std::string text;             // TextureSample/Triplanar: nombre de textura
    std::vector<Link> inputs;     // tamaño fijo por tipo (ver inputCount)
};

struct TextureBinding { std::string name; int binding = 0; };

struct GenerateResult {
    bool ok = false;
    std::string source;
    std::vector<TextureBinding> textures;
    std::vector<std::string> errors;
    int emittedNodes = 0;         // nodos vivos (tras eliminar código muerto)
};

const char* kindName(NodeKind kind);
bool kindFromName(const std::string& name, NodeKind& out);
int inputCount(NodeKind kind);
const char* inputName(NodeKind kind, int index);

class Graph {
public:
    int addNode(NodeKind kind, std::vector<double> values = {}, std::string text = {});
    // Conecta la salida de `from` a la entrada `input` de `to`.
    bool connect(int from, int to, int input);
    Node* find(int id);
    const Node* find(int id) const;
    const std::vector<Node>& nodes() const { return nodes_; }

    // Tipos (nº de componentes) y errores; vacío = válido.
    std::vector<std::string> validate() const;
    GenerateResult generate(Dialect dialect) const;

    std::string serialize() const;
    static bool parse(const std::string& text, Graph& out, std::string& error);

private:
    std::vector<Node> nodes_;
    int nextId_ = 0;
    friend struct Analysis;
};

// Compilación opcional a SPIR-V con glslc (si está en PATH). Caché por hash.
struct SpirvResult { bool ok = false; std::string path; std::string error; bool cached = false; };
std::uint64_t hashSource(const std::string& source);
bool glslcAvailable();
SpirvResult compileToSpirv(const std::string& glslSource, const std::string& cacheDir = {});

}  // namespace shadergraph
