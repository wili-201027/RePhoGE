#include "modules/shadergraph/ShaderGraph.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace shadergraph {

struct KindInfo { NodeKind kind; const char* name; int inputs; const char* in[7]; };
static const KindInfo kKinds[] = {
    {NodeKind::Constant, "Constant", 0, {}},
    {NodeKind::UV, "UV", 0, {}},
    {NodeKind::Time, "Time", 0, {}},
    {NodeKind::WorldPosition, "WorldPosition", 0, {}},
    {NodeKind::WorldNormal, "WorldNormal", 0, {}},
    {NodeKind::ViewDirection, "ViewDirection", 0, {}},
    {NodeKind::TextureSample, "TextureSample", 1, {"uv"}},
    {NodeKind::Triplanar, "Triplanar", 0, {}},
    {NodeKind::Add, "Add", 2, {"a", "b"}},
    {NodeKind::Subtract, "Subtract", 2, {"a", "b"}},
    {NodeKind::Multiply, "Multiply", 2, {"a", "b"}},
    {NodeKind::Divide, "Divide", 2, {"a", "b"}},
    {NodeKind::Lerp, "Lerp", 3, {"a", "b", "t"}},
    {NodeKind::Saturate, "Saturate", 1, {"in"}},
    {NodeKind::Dot, "Dot", 2, {"a", "b"}},
    {NodeKind::Normalize, "Normalize", 1, {"in"}},
    {NodeKind::Fresnel, "Fresnel", 2, {"normal", "power"}},
    {NodeKind::Power, "Power", 2, {"base", "exp"}},
    {NodeKind::Remap, "Remap", 5, {"in", "inMin", "inMax", "outMin", "outMax"}},
    {NodeKind::OutputPBR, "OutputPBR", 7,
     {"baseColor", "metallic", "roughness", "normal", "emissive", "ao", "alpha"}},
};
static const KindInfo& info(NodeKind k) {
    for (const auto& i : kKinds) if (i.kind == k) return i;
    return kKinds[0];
}
const char* kindName(NodeKind k) { return info(k).name; }
int inputCount(NodeKind k) { return info(k).inputs; }
const char* inputName(NodeKind k, int i) { return (i >= 0 && i < info(k).inputs) ? info(k).in[i] : ""; }
bool kindFromName(const std::string& n, NodeKind& out) {
    for (const auto& i : kKinds) if (n == i.name) { out = i.kind; return true; }
    return false;
}

int Graph::addNode(NodeKind kind, std::vector<double> values, std::string text) {
    Node n;
    n.id = nextId_++;
    n.kind = kind;
    n.values = std::move(values);
    n.text = std::move(text);
    n.inputs.assign(static_cast<size_t>(inputCount(kind)), Link{});
    nodes_.push_back(std::move(n));
    return nodes_.back().id;
}
Node* Graph::find(int id) {
    for (auto& n : nodes_) if (n.id == id) return &n;
    return nullptr;
}
const Node* Graph::find(int id) const {
    for (const auto& n : nodes_) if (n.id == id) return &n;
    return nullptr;
}
bool Graph::connect(int from, int to, int input) {
    Node* t = find(to);
    if (!find(from) || !t || input < 0 || input >= static_cast<int>(t->inputs.size())) return false;
    t->inputs[static_cast<size_t>(input)].node = from;
    return true;
}

// ---------------------------------------------------------------------------
// Análisis: orden topológico alcanzable, ciclos, tipos.
struct Analysis {
    const Graph& g;
    std::vector<std::string> errors;
    std::vector<int> order;               // alcanzables desde Output, dependencias primero
    std::map<int, int> type;              // nº de componentes de la salida
    std::map<int, int> state;             // 0 sin visitar, 1 en curso, 2 hecho
    bool cyclic = false;

    explicit Analysis(const Graph& graph) : g(graph) {}

    static std::string label(const Node& n) {
        return std::string(kindName(n.kind)) + "#" + std::to_string(n.id);
    }
    void err(const std::string& m) { errors.push_back(m); }

    void visit(int id) {
        int& s = state[id];
        if (s == 2) return;
        if (s == 1) { cyclic = true; return; }
        s = 1;
        const Node* n = g.find(id);
        for (const Link& l : n->inputs) if (l.node >= 0) visit(l.node);
        state[id] = 2;
        order.push_back(id);
    }

    int inType(const Node& n, size_t i) const {
        const Link& l = n.inputs[i];
        if (l.node < 0) return 0;
        auto it = type.find(l.node);
        return it == type.end() ? 0 : it->second;
    }

    void run() {
        const Node* out = nullptr;
        int outputs = 0;
        for (const auto& n : g.nodes()) if (n.kind == NodeKind::OutputPBR) { out = &n; ++outputs; }
        if (outputs != 1) { err("graph needs exactly one OutputPBR node (found " + std::to_string(outputs) + ")"); }
        // Ciclos en TODO el grafo (también ramas muertas).
        for (const auto& n : g.nodes()) visit(n.id);
        if (cyclic) { err("graph contains a cycle"); return; }
        // Orden solo de lo alcanzable desde la salida.
        std::set<int> live;
        if (out) {
            std::vector<int> stack{out->id};
            while (!stack.empty()) {
                int id = stack.back(); stack.pop_back();
                if (!live.insert(id).second) continue;
                for (const Link& l : g.find(id)->inputs) if (l.node >= 0) stack.push_back(l.node);
            }
        }
        std::vector<int> full = order;
        order.clear();
        for (int id : full) if (live.count(id)) order.push_back(id);
        for (int id : order) inferNode(*g.find(id));
    }

    // Requiere promoción implícita from -> to (solo escalar -> vector o igual).
    bool promotes(int from, int to) const { return from == to || (from == 1 && to >= 1); }

    void need(const Node& n, size_t i, bool required) {
        if (required && n.inputs[i].node < 0)
            err(label(n) + ": input '" + inputName(n.kind, static_cast<int>(i)) + "' is not connected");
    }

    int binary(const Node& n) {
        need(n, 0, true); need(n, 1, true);
        int a = inType(n, 0), b = inType(n, 1);
        if (!a || !b) return 1;
        if (!promotes(a, std::max(a, b)) || !promotes(b, std::max(a, b))) {
            err(label(n) + ": type mismatch (" + std::to_string(a) + " vs " + std::to_string(b) + " components)");
            return std::max(a, b);
        }
        return std::max(a, b);
    }

    void expect(const Node& n, size_t i, int want, bool allowSplat = true) {
        int t = inType(n, i);
        if (!t) return;
        if (!(t == want || (allowSplat && t == 1 && want > 1)))
            err(label(n) + ": input '" + inputName(n.kind, static_cast<int>(i)) + "' expects " +
                std::to_string(want) + " components, got " + std::to_string(t));
    }

    void inferNode(const Node& n) {
        int t = 1;
        switch (n.kind) {
        case NodeKind::Constant:
            if (n.values.empty() || n.values.size() > 4) err(label(n) + ": constant needs 1..4 values");
            t = static_cast<int>(std::min<size_t>(std::max<size_t>(n.values.size(), 1), 4));
            break;
        case NodeKind::UV: t = 2; break;
        case NodeKind::Time: t = 1; break;
        case NodeKind::WorldPosition: case NodeKind::WorldNormal: case NodeKind::ViewDirection: t = 3; break;
        case NodeKind::TextureSample:
            if (n.text.empty()) err(label(n) + ": missing texture name");
            expect(n, 0, 2, false); t = 4; break;
        case NodeKind::Triplanar:
            if (n.text.empty()) err(label(n) + ": missing texture name");
            t = 4; break;
        case NodeKind::Add: case NodeKind::Subtract: case NodeKind::Multiply:
        case NodeKind::Divide: case NodeKind::Power:
            t = binary(n); break;
        case NodeKind::Lerp: {
            need(n, 0, true); need(n, 1, true); need(n, 2, true);
            int a = inType(n, 0), b = inType(n, 1), c = inType(n, 2);
            if (a && b) {
                t = std::max(a, b);
                if (!promotes(a, t) || !promotes(b, t)) err(label(n) + ": type mismatch between a and b");
                if (c && c != 1 && c != t) err(label(n) + ": t must be float or match a/b");
            }
            break;
        }
        case NodeKind::Saturate: case NodeKind::Normalize:
            need(n, 0, true); t = std::max(1, inType(n, 0)); break;
        case NodeKind::Dot: {
            int b = binary(n); (void)b; t = 1; break;
        }
        case NodeKind::Fresnel:
            expect(n, 0, 3, false); expect(n, 1, 1, false); t = 1; break;
        case NodeKind::Remap:
            need(n, 0, true);
            for (size_t i = 1; i < 5; ++i) expect(n, i, 1, false);
            t = std::max(1, inType(n, 0)); break;
        case NodeKind::OutputPBR: {
            static const int want[7] = {3, 1, 1, 3, 3, 1, 1};
            for (size_t i = 0; i < 7; ++i) expect(n, i, want[i], true);
            t = 4; break;
        }
        }
        type[n.id] = t;
    }
};

std::vector<std::string> Graph::validate() const {
    Analysis a(*this);
    a.run();
    return a.errors;
}

// ---------------------------------------------------------------------------
namespace {
std::string num(double v) {
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.9g", v);
    std::string s = buf;
    if (s.find_first_of(".eEn") == std::string::npos) s += ".0";
    return s;
}

struct Emitter {
    Dialect d;
    const char* vec(int n) const {
        static const char* glsl[] = {"", "float", "vec2", "vec3", "vec4"};
        static const char* hlsl[] = {"", "float", "float2", "float3", "float4"};
        return (d == Dialect::GLSL ? glsl : hlsl)[n];
    }
    std::string splat(const std::string& v, int n) const {
        if (n == 1) return v;
        std::string s = std::string(vec(n)) + "(" + v;
        for (int i = 1; i < n && d == Dialect::HLSL; ++i) s += ", " + v;
        return s + ")";
    }
    const char* mix() const { return d == Dialect::GLSL ? "mix" : "lerp"; }
};

std::string varName(int id) { return "n" + std::to_string(id); }
}  // namespace

GenerateResult Graph::generate(Dialect dialect) const {
    GenerateResult res;
    Analysis a(*this);
    a.run();
    res.errors = a.errors;
    if (!res.errors.empty()) return res;

    Emitter e{dialect};
    const bool glsl = dialect == Dialect::GLSL;
    std::ostringstream body;
    std::vector<TextureBinding> textures;
    auto texBinding = [&](const std::string& name) {
        for (auto& t : textures) if (t.name == name) return;
        textures.push_back({name, static_cast<int>(textures.size()) + 1});
    };
    auto sampleExpr = [&](const std::string& tex, const std::string& uv) {
        return glsl ? "texture(tex_" + tex + ", " + uv + ")"
                    : "tex_" + tex + ".Sample(smp_" + tex + ", " + uv + ")";
    };

    for (int id : a.order) {
        const Node& n = *find(id);
        if (n.kind == NodeKind::OutputPBR) continue;
        const int t = a.type[id];
        const std::string v = varName(id);
        auto in = [&](size_t i, int target) {      // operando con promoción
            const Link& l = n.inputs[i];
            std::string s = varName(l.node);
            int from = a.type[l.node];
            return from == target ? s : e.splat(s, target);
        };
        auto raw = [&](size_t i) { return varName(n.inputs[i].node); };
        std::string expr;
        std::string pre;
        switch (n.kind) {
        case NodeKind::Constant: {
            expr = std::string(e.vec(t)) + "(";
            for (int i = 0; i < t; ++i) expr += (i ? ", " : "") + num(n.values[static_cast<size_t>(i)]);
            expr += ")";
            if (t == 1) expr = num(n.values[0]);
            break;
        }
        case NodeKind::UV: expr = "uv"; break;
        case NodeKind::Time: expr = "g_time"; break;
        case NodeKind::WorldPosition: expr = "worldPos"; break;
        case NodeKind::WorldNormal: expr = "worldNormal"; break;
        case NodeKind::ViewDirection: expr = "viewDir"; break;
        case NodeKind::TextureSample:
            texBinding(n.text);
            expr = sampleExpr(n.text, n.inputs[0].node >= 0 ? raw(0) : "uv");
            break;
        case NodeKind::Triplanar: {
            texBinding(n.text);
            const std::string s = num(n.values.empty() ? 1.0 : n.values[0]);
            pre = std::string("    ") + e.vec(3) + " " + v + "_w = pow(abs(worldNormal), " + e.splat("4.0", 3) +
                  ");\n    " + v + "_w = " + v + "_w / (" + v + "_w.x + " + v + "_w.y + " + v + "_w.z);\n";
            expr = sampleExpr(n.text, "worldPos.yz * " + s) + " * " + v + "_w.x + " +
                   sampleExpr(n.text, "worldPos.xz * " + s) + " * " + v + "_w.y + " +
                   sampleExpr(n.text, "worldPos.xy * " + s) + " * " + v + "_w.z";
            break;
        }
        case NodeKind::Add: expr = in(0, t) + " + " + in(1, t); break;
        case NodeKind::Subtract: expr = in(0, t) + " - " + in(1, t); break;
        case NodeKind::Multiply: expr = in(0, t) + " * " + in(1, t); break;
        case NodeKind::Divide: expr = in(0, t) + " / " + in(1, t); break;
        case NodeKind::Power: expr = "pow(" + in(0, t) + ", " + in(1, t) + ")"; break;
        case NodeKind::Lerp: {
            const int tt = a.type[n.inputs[2].node];
            expr = std::string(e.mix()) + "(" + in(0, t) + ", " + in(1, t) + ", " + in(2, tt == 1 ? 1 : t) + ")";
            break;
        }
        case NodeKind::Saturate:
            expr = glsl ? "clamp(" + raw(0) + ", " + e.splat("0.0", t) + ", " + e.splat("1.0", t) + ")"
                        : "saturate(" + raw(0) + ")";
            break;
        case NodeKind::Dot: {
            int m = std::max(a.type[n.inputs[0].node], a.type[n.inputs[1].node]);
            expr = m == 1 ? in(0, 1) + " * " + in(1, 1) : "dot(" + in(0, m) + ", " + in(1, m) + ")";
            break;
        }
        case NodeKind::Normalize: expr = "normalize(" + raw(0) + ")"; break;
        case NodeKind::Fresnel: {
            const std::string nrm = n.inputs[0].node >= 0 ? raw(0) : "worldNormal";
            const std::string pw = n.inputs[1].node >= 0 ? raw(1) : "5.0";
            expr = "pow(1.0 - " + std::string(glsl ? "clamp(dot(normalize(" + nrm + "), normalize(viewDir)), 0.0, 1.0)"
                                               : "saturate(dot(normalize(" + nrm + "), normalize(viewDir)))") + ", " + pw + ")";
            break;
        }
        case NodeKind::Remap:
            expr = in(3, 1) + " + (" + raw(0) + " - " + in(1, 1) + ") * (" + in(4, 1) + " - " + in(3, 1) + ") / (" +
                   in(2, 1) + " - " + in(1, 1) + ")";
            break;
        case NodeKind::OutputPBR: break;
        }
        body << pre << "    " << e.vec(t) << " " << v << " = " << expr << ";\n";
        ++res.emittedNodes;
    }

    // Salidas (con valores por defecto si no hay conexión).
    const Node* out = nullptr;
    for (const auto& n : nodes_) if (n.kind == NodeKind::OutputPBR) out = &n;
    auto outIn = [&](size_t i, int target, const std::string& def) {
        const Link& l = out->inputs[i];
        if (l.node < 0) return def;
        int from = a.type[l.node];
        return from == target ? varName(l.node) : e.splat(varName(l.node), target);
    };
    const std::string f3 = e.vec(3);
    const std::string baseDef = e.splat("0.5", 3), zero3 = e.splat("0.0", 3);
    std::ostringstream src;
    if (glsl) {
        src << "#version 450\n// Generado por RePhoGE shadergraph (GLSL 450 / Vulkan)\n\n"
            << "layout(set = 1, binding = 0) uniform MaterialParams { float g_time; };\n";
        for (const auto& t : textures)
            src << "layout(set = 1, binding = " << t.binding << ") uniform sampler2D tex_" << t.name << ";\n";
        src << "\nstruct MaterialOutput {\n    vec3 baseColor;\n    float metallic;\n    float roughness;\n"
               "    vec3 normal;\n    vec3 emissive;\n    float ao;\n    float alpha;\n};\n\n"
               "MaterialOutput evaluateMaterial(vec2 uv, vec3 worldPos, vec3 worldNormal, vec3 viewDir) {\n";
    } else {
        src << "// Generado por RePhoGE shadergraph (HLSL)\n\ncbuffer MaterialParams : register(b0) { float g_time; };\n";
        for (const auto& t : textures)
            src << "Texture2D tex_" << t.name << " : register(t" << t.binding << ");\nSamplerState smp_" << t.name
                << " : register(s" << t.binding << ");\n";
        src << "\nstruct MaterialOutput {\n    float3 baseColor;\n    float metallic;\n    float roughness;\n"
               "    float3 normal;\n    float3 emissive;\n    float ao;\n    float alpha;\n};\n\n"
               "MaterialOutput evaluateMaterial(float2 uv, float3 worldPos, float3 worldNormal, float3 viewDir) {\n";
    }
    src << body.str() << "    MaterialOutput o;\n"
        << "    o.baseColor = " << outIn(0, 3, baseDef) << ";\n"
        << "    o.metallic = " << outIn(1, 1, "0.0") << ";\n"
        << "    o.roughness = " << outIn(2, 1, "0.5") << ";\n"
        << "    o.normal = " << outIn(3, 3, "worldNormal") << ";\n"
        << "    o.emissive = " << outIn(4, 3, zero3) << ";\n"
        << "    o.ao = " << outIn(5, 1, "1.0") << ";\n"
        << "    o.alpha = " << outIn(6, 1, "1.0") << ";\n    return o;\n}\n\n";
    if (glsl) {
        src << "layout(location = 0) in vec2 vUV;\nlayout(location = 1) in vec3 vWorldPos;\n"
               "layout(location = 2) in vec3 vWorldNormal;\nlayout(location = 3) in vec3 vViewDir;\n"
               "layout(location = 0) out vec4 outColor;\n\n"
               "void main() {\n    MaterialOutput m = evaluateMaterial(vUV, vWorldPos, vWorldNormal, vViewDir);\n"
               "    outColor = vec4(m.baseColor * m.ao + m.emissive, m.alpha);\n}\n";
    } else {
        src << "float4 main(float2 vUV : TEXCOORD0, float3 vWorldPos : TEXCOORD1, float3 vWorldNormal : TEXCOORD2,\n"
               "            float3 vViewDir : TEXCOORD3) : SV_Target {\n"
               "    MaterialOutput m = evaluateMaterial(vUV, vWorldPos, vWorldNormal, vViewDir);\n"
               "    return float4(m.baseColor * m.ao + m.emissive, m.alpha);\n}\n";
    }
    res.source = src.str();
    res.textures = textures;
    res.ok = true;
    return res;
}

// ---------------------------------------------------------------------------
std::string Graph::serialize() const {
    std::ostringstream o;
    o << "shadergraph 1\n";
    for (const auto& n : nodes_) {
        o << "node " << n.id << " " << kindName(n.kind);
        if (!n.text.empty()) o << " " << n.text;
        for (double v : n.values) o << " " << num(v);
        o << "\n";
    }
    for (const auto& n : nodes_)
        for (size_t i = 0; i < n.inputs.size(); ++i)
            if (n.inputs[i].node >= 0) o << "link " << n.inputs[i].node << " " << n.id << " " << i << "\n";
    return o.str();
}

bool Graph::parse(const std::string& text, Graph& out, std::string& error) {
    Graph g;
    std::istringstream in(text);
    std::string line;
    int lineNo = 0;
    bool header = false;
    std::map<int, int> remap;  // id en archivo -> id real
    auto bad = [&](const std::string& m) { error = "line " + std::to_string(lineNo) + ": " + m; return false; };
    while (std::getline(in, line)) {
        ++lineNo;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ls(line);
        std::string tag;
        ls >> tag;
        if (tag == "shadergraph") {
            int version = 0;
            if (!(ls >> version) || version != 1) return bad("unsupported version");
            header = true;
        } else if (tag == "node") {
            if (!header) return bad("missing header");
            int id; std::string kindText;
            if (!(ls >> id >> kindText)) return bad("malformed node");
            NodeKind kind;
            if (!kindFromName(kindText, kind)) return bad("unknown node kind '" + kindText + "'");
            if (remap.count(id)) return bad("duplicate node id");
            std::string textArg;
            std::vector<double> values;
            if (kind == NodeKind::TextureSample || kind == NodeKind::Triplanar) {
                if (!(ls >> textArg)) return bad("missing texture name");
            }
            std::string tok;
            while (ls >> tok) {
                char* end = nullptr;
                double v = std::strtod(tok.c_str(), &end);
                if (end == tok.c_str() || *end) return bad("bad number '" + tok + "'");
                values.push_back(v);
            }
            remap[id] = g.addNode(kind, values, textArg);
        } else if (tag == "link") {
            int from, to, idx;
            if (!(ls >> from >> to >> idx)) return bad("malformed link");
            if (!remap.count(from) || !remap.count(to) || !g.connect(remap[from], remap[to], idx))
                return bad("invalid link");
        } else {
            return bad("unknown directive '" + tag + "'");
        }
    }
    if (!header) { error = "missing header"; return false; }
    out = std::move(g);
    return true;
}

// ---------------------------------------------------------------------------
std::uint64_t hashSource(const std::string& s) {
    std::uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
    return h;
}

bool glslcAvailable() {
    static const bool available = [] {
#if defined(_WIN32)
        return std::system("glslc --version >nul 2>&1") == 0;
#else
        return std::system("glslc --version >/dev/null 2>&1") == 0;
#endif
    }();
    return available;
}

SpirvResult compileToSpirv(const std::string& source, const std::string& cacheDirArg) {
    namespace fs = std::filesystem;
    SpirvResult r;
    std::error_code ec;
    fs::path dir = cacheDirArg.empty() ? fs::temp_directory_path(ec) / "rephoge_spv_cache" : fs::path(cacheDirArg);
    fs::create_directories(dir, ec);
    char name[40];
    std::snprintf(name, sizeof name, "%016llx", static_cast<unsigned long long>(hashSource(source)));
    const fs::path spv = dir / (std::string(name) + ".spv");
    const fs::path src = dir / (std::string(name) + ".frag");
    if (fs::exists(spv, ec) && fs::file_size(spv, ec) > 0) { r.ok = r.cached = true; r.path = spv.string(); return r; }
    if (!glslcAvailable()) { r.error = "glslc not found in PATH"; return r; }
    { std::ofstream f(src); f << source; if (!f) { r.error = "cannot write " + src.string(); return r; } }
    // Rutas generadas por nosotros (hash hexadecimal); no entra texto del usuario.
    const std::string cmd = "glslc -fshader-stage=frag -O \"" + src.string() + "\" -o \"" + spv.string() + "\"" +
#if defined(_WIN32)
        " 2>nul";
#else
        " 2>/dev/null";
#endif
    if (std::system(cmd.c_str()) != 0) { fs::remove(spv, ec); r.error = "glslc failed"; return r; }
    r.ok = true; r.path = spv.string();
    return r;
}

}  // namespace shadergraph
