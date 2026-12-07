#version 450
// Composición final: SSAO, bloom, aberración cromática, grading, tonemap,
// viñeta y grano. Las matemáticas coinciden con la referencia CPU (PostProcess.cpp).
layout(set = 0, binding = 0) uniform sampler2D sceneColor;
layout(set = 0, binding = 1) uniform sampler2D bloomTex;
layout(set = 0, binding = 2) uniform sampler2D aoTex;

layout(push_constant) uniform P {
    float exposure, bloomIntensity, vignetteIntensity, vignetteSmoothness;
    float chroma, grain, frame, tonemapOp;
    float flags, saturation, contrast;
    float lift_r, lift_g, lift_b;
    float gamma_r, gamma_g, gamma_b;
    float gain_r, gain_g, gain_b;
} pc;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

const uint F_BLOOM = 1u, F_AO = 2u, F_VIGNETTE = 4u, F_CHROMA = 8u, F_GRAIN = 16u, F_GRADE = 32u;

vec3 acesFilm(vec3 x) {
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}
vec3 agxLite(vec3 x) {
    vec3 l = log2(max(x, vec3(1e-6)) / 0.18);
    return clamp(1.0 / (1.0 + exp(-1.1 * l)), 0.0, 1.0);
}
float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

void main() {
    uint flags = uint(pc.flags + 0.5);
    vec3 color;
    if ((flags & F_CHROMA) != 0u) {
        vec2 dir = (uv - 0.5) * pc.chroma;
        color = vec3(texture(sceneColor, uv + dir).r, texture(sceneColor, uv).g, texture(sceneColor, uv - dir).b);
    } else {
        color = texture(sceneColor, uv).rgb;
    }
    if ((flags & F_AO) != 0u) color *= texture(aoTex, uv).r;
    if ((flags & F_BLOOM) != 0u) color += texture(bloomTex, uv).rgb * pc.bloomIntensity;

    color *= pc.exposure;
    int op = int(pc.tonemapOp + 0.5);
    if (op == 1) color = color / (1.0 + color);
    else if (op == 2) color = acesFilm(color);
    else if (op == 3) color = agxLite(color);
    else color = clamp(color, 0.0, 1.0);

    if ((flags & F_GRADE) != 0u) {
        vec3 lift = vec3(pc.lift_r, pc.lift_g, pc.lift_b);
        vec3 gamma = max(vec3(pc.gamma_r, pc.gamma_g, pc.gamma_b), vec3(1e-3));
        vec3 gain = vec3(pc.gain_r, pc.gain_g, pc.gain_b);
        color = color * gain + lift * (1.0 - color);
        color = pow(max(color, vec3(0.0)), 1.0 / gamma);
        color = (color - 0.5) * pc.contrast + 0.5;
        float l = dot(color, vec3(0.2126, 0.7152, 0.0722));
        color = vec3(l) + (color - vec3(l)) * pc.saturation;
    }
    if ((flags & F_VIGNETTE) != 0u) {
        vec2 d = uv - 0.5;
        float r = length(d) * 1.41421356;
        float t = clamp((r - (1.0 - pc.vignetteSmoothness)) / max(pc.vignetteSmoothness, 1e-4), 0.0, 1.0);
        color *= 1.0 - pc.vignetteIntensity * t * t * (3.0 - 2.0 * t);
    }
    if ((flags & F_GRAIN) != 0u) {
        color += (hash12(uv * vec2(textureSize(sceneColor, 0)) + pc.frame) - 0.5) * pc.grain;
    }
    outColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
