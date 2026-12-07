#version 450
// Profundidad de campo simple: círculo de confusión por distancia al plano focal
// y desenfoque de disco (golden-angle) de 16 taps ponderado por el CoC de la muestra.
layout(set = 0, binding = 0) uniform sampler2D sceneColor;
layout(set = 0, binding = 1) uniform sampler2D depthTex;
layout(push_constant) uniform P { float focusDistance, focusRange, maxBlurPixels; } pc;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

const float NEAR = 0.1;
const float FAR = 200.0;
float linearDepth(float d) { return NEAR * FAR / (FAR - d * (FAR - NEAR)); }
float coc(float d) {
    return clamp(abs(linearDepth(d) - pc.focusDistance) / max(pc.focusRange, 1e-3), 0.0, 1.0);
}
void main() {
    vec2 texel = 1.0 / vec2(textureSize(sceneColor, 0));
    float c0 = coc(texture(depthTex, uv).r);
    vec3 sum = texture(sceneColor, uv).rgb;
    float wsum = 1.0;
    for (int i = 1; i <= 16; ++i) {
        float a = float(i) * 2.399963;
        float r = sqrt(float(i) / 16.0);
        vec2 off = vec2(cos(a), sin(a)) * r * c0 * pc.maxBlurPixels * texel;
        float cs = coc(texture(depthTex, uv + off).r);
        float w = (cs >= c0 * 0.5) ? 1.0 : cs / max(c0, 1e-3);   // evita sangrado de nítido sobre borroso
        sum += texture(sceneColor, uv + off).rgb * w;
        wsum += w;
    }
    outColor = vec4(sum / wsum, 1.0);
}
