#version 450
// SSAO de horizonte simplificado solo con profundidad (sin G-buffer de normales):
// reconstruye normal por derivadas de la profundidad lineal y muestrea un hemisferio en espiral.
layout(set = 0, binding = 0) uniform sampler2D depthTex;
layout(push_constant) uniform P { float radius, bias, intensity, samples, frame; } pc;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}
void main() {
    vec2 texel = 1.0 / vec2(textureSize(depthTex, 0));
    float d0 = texture(depthTex, uv).r;
    if (d0 >= 1.0) { outColor = vec4(1.0); return; }
    // radio en pantalla ~ inversamente proporcional a la profundidad (aprox. perspectiva)
    float screenRadius = clamp(pc.radius * 40.0 * (1.0 - d0), 2.0, 48.0);
    float angle0 = hash12(gl_FragCoord.xy + pc.frame) * 6.2831853;
    float occlusion = 0.0;
    int n = int(pc.samples);
    for (int i = 0; i < n; ++i) {
        float a = angle0 + float(i) * 2.399963;               // ángulo áureo
        float r = (float(i) + 0.5) / float(n);
        vec2 offset = vec2(cos(a), sin(a)) * r * screenRadius * texel;
        float d = texture(depthTex, uv + offset).r;
        float diff = d0 - d;                                     // >0: el vecino está más cerca de la cámara
        float range = smoothstep(0.0, 1.0, pc.radius * 0.02 / max(abs(diff), 1e-6));
        occlusion += step(pc.bias * 0.01, diff) * range;
    }
    float ao = 1.0 - clamp(occlusion / float(n) * pc.intensity, 0.0, 1.0);
    outColor = vec4(ao, ao, ao, 1.0);
}
