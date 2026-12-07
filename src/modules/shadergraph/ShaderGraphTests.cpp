#include "modules/shadergraph/ShaderGraph.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>

using namespace shadergraph;

static bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

static Graph sample(int* deadOut = nullptr) {
    Graph g;
    int uv = g.addNode(NodeKind::UV);
    int tex = g.addNode(NodeKind::TextureSample, {}, "albedo");
    int tint = g.addNode(NodeKind::Constant, {1.0, 0.8, 0.6});
    int mul = g.addNode(NodeKind::Multiply);
    int fres = g.addNode(NodeKind::Fresnel);
    int power = g.addNode(NodeKind::Constant, {3.0});
    int rough = g.addNode(NodeKind::Constant, {0.4});
    int out = g.addNode(NodeKind::OutputPBR);
    int dead = g.addNode(NodeKind::Time);  // no alcanzable
    if (deadOut) *deadOut = dead;
    // baseColor = texture(albedo).rgb * tint: texture es vec4 -> usar mix con splat no valido; usamos tint vec3 * fresnel
    assert(g.connect(uv, tex, 0));
    assert(g.connect(tint, mul, 0));
    assert(g.connect(fres, mul, 1));       // vec3 * float (promoción)
    assert(g.connect(power, fres, 1));
    assert(g.connect(mul, out, 0));        // baseColor
    assert(g.connect(rough, out, 2));
    assert(g.connect(fres, out, 4));       // emissive: float -> vec3 splat
    int t2 = g.addNode(NodeKind::TextureSample, {}, "albedo");
    int sat = g.addNode(NodeKind::Saturate);
    int remap = g.addNode(NodeKind::Remap);
    int a = g.addNode(NodeKind::Constant, {0.0}), b = g.addNode(NodeKind::Constant, {1.0});
    int c = g.addNode(NodeKind::Constant, {0.2}), d = g.addNode(NodeKind::Constant, {0.9});
    int dotn = g.addNode(NodeKind::Dot);
    int nrm = g.addNode(NodeKind::WorldNormal), up = g.addNode(NodeKind::Constant, {0.0, 1.0, 0.0});
    g.connect(nrm, dotn, 0); g.connect(up, dotn, 1);
    g.connect(dotn, sat, 0); g.connect(sat, remap, 0);
    g.connect(a, remap, 1); g.connect(b, remap, 2); g.connect(c, remap, 3); g.connect(d, remap, 4);
    g.connect(remap, out, 5);              // ao
    (void)t2;
    return g;
}

int main() {
    int dead = -1;
    Graph g = sample(&dead);
    assert(g.validate().empty());

    GenerateResult glsl = g.generate(Dialect::GLSL);
    assert(glsl.ok);
    assert(has(glsl.source, "#version 450"));
    assert(has(glsl.source, "MaterialOutput evaluateMaterial("));
    assert(has(glsl.source, "vec3 n2 = vec3(1.0, 0.8, 0.6);"));
    assert(has(glsl.source, "float n4 = pow(1.0 - clamp(dot(normalize(worldNormal), normalize(viewDir)), 0.0, 1.0), n5)"));
    assert(has(glsl.source, "mix") == false);
    assert(has(glsl.source, "vec3 n3 = n2 * vec3(n4);"));      // promoción float -> vec3
    assert(has(glsl.source, "o.emissive = vec3(n4);"));
    // código muerto: ni Time ni la textura sin usar
    assert(!has(glsl.source, "g_time;\n    float n8"));
    assert(!has(glsl.source, "sampler2D tex_albedo"));  // TextureSample no alcanzable desde Output
    assert(glsl.textures.empty());
    int liveBefore = glsl.emittedNodes;
    assert(liveBefore < static_cast<int>(g.nodes().size()));

    // HLSL: tipos y funciones cambian
    GenerateResult hlsl = g.generate(Dialect::HLSL);
    assert(hlsl.ok);
    assert(has(hlsl.source, "float3 n2 = float3(1.0, 0.8, 0.6);"));
    assert(has(hlsl.source, "saturate("));
    assert(has(hlsl.source, "SV_Target"));
    assert(!has(hlsl.source, "vec3"));
    assert(!has(hlsl.source, "#version"));
    assert(has(hlsl.source, "float3(n4, n4, n4)") || has(hlsl.source, "float3(n5, n5, n5)"));

    // Textura + lerp + dialectos
    Graph t;
    int uv = t.addNode(NodeKind::UV);
    int tx = t.addNode(NodeKind::TextureSample, {}, "albedo");
    int col = t.addNode(NodeKind::Constant, {1.0, 0.0, 0.0});
    int fl = t.addNode(NodeKind::Constant, {0.25});
    int lr = t.addNode(NodeKind::Lerp);
    int tp = t.addNode(NodeKind::Triplanar, {2.0}, "rock");
    int out = t.addNode(NodeKind::OutputPBR);
    int ts = t.addNode(NodeKind::Time);
    (void)ts;
    t.connect(uv, tx, 0);
    t.connect(col, lr, 0); t.connect(col, lr, 1); t.connect(fl, lr, 2);
    t.connect(lr, out, 0);
    int alpha = t.addNode(NodeKind::Saturate);
    t.connect(tx, alpha, 0);  // vec4 -> alpha (float): mismatch
    t.connect(alpha, out, 6);
    auto errs = t.validate();
    assert(!errs.empty());
    t.connect(fl, alpha, 0);  // arreglado
    assert(t.validate().empty());
    t.connect(tp, out, 4);    // vec4 -> emissive vec3: mismatch
    assert(!t.validate().empty());
    t.connect(lr, out, 4);
    GenerateResult tg = t.generate(Dialect::GLSL);
    assert(tg.ok);
    assert(tg.textures.empty());  // tx y tp quedaron muertos
    t.connect(tx, alpha, 0);
    t.connect(fl, alpha, 0);
    // usar la textura realmente: multiplicar color por texture.a no es posible sin swizzle -> usar Triplanar en un nodo vec4 hacia Dot con vec4
    int c4 = t.addNode(NodeKind::Constant, {1.0, 1.0, 1.0, 1.0});
    int dt = t.addNode(NodeKind::Dot);
    t.connect(tx, dt, 0); t.connect(c4, dt, 1); t.connect(dt, out, 1);   // metallic = dot(tex, 1)
    int dt2 = t.addNode(NodeKind::Dot);
    t.connect(tp, dt2, 0); t.connect(c4, dt2, 1); t.connect(dt2, out, 2);
    GenerateResult tg2 = t.generate(Dialect::GLSL);
    assert(tg2.ok);
    assert(tg2.textures.size() == 2);
    assert(has(tg2.source, "uniform sampler2D tex_albedo;"));
    assert(has(tg2.source, "uniform sampler2D tex_rock;"));
    assert(has(tg2.source, "mix(n"));
    assert(has(tg2.source, "worldPos.yz * 2.0"));
    GenerateResult th = t.generate(Dialect::HLSL);
    assert(th.ok && has(th.source, "lerp(n") && has(th.source, "tex_albedo.Sample(smp_albedo,"));
    assert(has(th.source, "Texture2D tex_rock : register(t"));

    // Ciclo (incluso en rama muerta)
    Graph cyc;
    int o = cyc.addNode(NodeKind::OutputPBR);
    (void)o;
    int a1 = cyc.addNode(NodeKind::Add), a2 = cyc.addNode(NodeKind::Add);
    cyc.connect(a1, a2, 0); cyc.connect(a2, a1, 0);
    auto ce = cyc.validate();
    bool found = false;
    for (auto& e : ce) if (e.find("cycle") != std::string::npos) found = true;
    assert(found);
    assert(!cyc.generate(Dialect::GLSL).ok);

    // Sin conectar / sin salida
    Graph noOut;
    noOut.addNode(NodeKind::Add);
    assert(!noOut.validate().empty());
    Graph unconnected;
    int u = unconnected.addNode(NodeKind::OutputPBR), ad = unconnected.addNode(NodeKind::Add);
    unconnected.connect(ad, u, 1);
    assert(!unconnected.validate().empty());

    // Salida con valores por defecto
    Graph empty;
    empty.addNode(NodeKind::OutputPBR);
    GenerateResult er = empty.generate(Dialect::GLSL);
    assert(er.ok && has(er.source, "o.roughness = 0.5;") && has(er.source, "o.normal = worldNormal;"));

    // Serialización ida y vuelta
    std::string text = g.serialize();
    Graph g2;
    std::string perr;
    assert(Graph::parse(text, g2, perr));
    assert(g2.serialize() == text);
    assert(g2.generate(Dialect::GLSL).source == glsl.source);
    assert(!Graph::parse("node 0 Foo\n", g2, perr));
    assert(!Graph::parse("shadergraph 1\nnode 0 Add\nlink 0 5 0\n", g2, perr));

    // Hash estable / SPIR-V (solo si hay glslc)
    assert(hashSource("a") == hashSource("a") && hashSource("a") != hashSource("b"));
    SpirvResult sp = compileToSpirv(glsl.source, "/tmp/rpge_sg_cache_test");
    if (glslcAvailable()) { assert(sp.ok); assert(compileToSpirv(glsl.source, "/tmp/rpge_sg_cache_test").cached); }
    else assert(!sp.ok && !sp.error.empty());

    std::cout << "ShaderGraphTests OK (glslc " << (glslcAvailable() ? "present" : "absent") << ")\n";
    return 0;
}
