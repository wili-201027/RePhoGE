#version 450
// Umbral suave (soft knee) + reducción 2x con 4 taps bilineales y media de Karis.
layout(set = 0, binding = 0) uniform sampler2D src;
layout(push_constant) uniform P { float threshold; float knee; } pc;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

vec3 prefilter(vec3 c) {
    float brightness = max(c.r, max(c.g, c.b));
    float soft = clamp((brightness - pc.threshold + pc.knee) / (2.0 * pc.knee + 1e-5), 0.0, 1.0);
    soft = soft * soft * pc.knee;
    float contribution = max(soft, brightness - pc.threshold) / max(brightness, 1e-5);
    return c * contribution;
}
void main() {
    vec2 t = 1.0 / vec2(textureSize(src, 0));
    vec3 a = texture(src, uv + t * vec2(-0.5, -0.5)).rgb;
    vec3 b = texture(src, uv + t * vec2( 0.5, -0.5)).rgb;
    vec3 c = texture(src, uv + t * vec2(-0.5,  0.5)).rgb;
    vec3 d = texture(src, uv + t * vec2( 0.5,  0.5)).rgb;
    // media de Karis: pondera por 1/(1+luma) para domar los fireflies
    float wa = 1.0 / (1.0 + dot(a, vec3(0.2126, 0.7152, 0.0722)));
    float wb = 1.0 / (1.0 + dot(b, vec3(0.2126, 0.7152, 0.0722)));
    float wc = 1.0 / (1.0 + dot(c, vec3(0.2126, 0.7152, 0.0722)));
    float wd = 1.0 / (1.0 + dot(d, vec3(0.2126, 0.7152, 0.0722)));
    vec3 avg = (a * wa + b * wb + c * wc + d * wd) / (wa + wb + wc + wd);
    outColor = vec4(prefilter(avg), 1.0);
}
