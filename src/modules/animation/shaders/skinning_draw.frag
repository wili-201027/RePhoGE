#version 450

layout(location = 0) in vec3 worldNormal;
layout(location = 1) in vec4 vertexColor;
layout(location = 2) in vec4 currentClip;
layout(location = 3) in vec4 previousClip;

layout(location = 0) out vec4 outColor;
layout(location = 1) out vec2 outVelocity;

void main() {
    vec3 normal = normalize(worldNormal);
    vec3 lightDirection = normalize(vec3(-0.4, 0.8, 0.3));
    float diffuse = max(dot(normal, lightDirection), 0.0);
    outColor = vec4(vertexColor.rgb * (0.22 + 0.78 * diffuse), vertexColor.a);
    if (currentClip.w <= 1e-6 || previousClip.w <= 1e-6) {
        outVelocity = vec2(2.0);
    } else {
        vec2 currentUv = currentClip.xy / currentClip.w * 0.5 + 0.5;
        vec2 previousUv = previousClip.xy / previousClip.w * 0.5 + 0.5;
        outVelocity = currentUv - previousUv;
    }
}
