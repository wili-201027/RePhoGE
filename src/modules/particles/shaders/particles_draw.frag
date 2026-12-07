#version 450

layout(input_attachment_index = 0, binding = 1) uniform subpassInput sceneDepth;

layout(location = 0) in vec2 particleUv;
layout(location = 1) in vec4 particleColor;
layout(location = 0) out vec4 outColor;

void main() {
    vec2 centered = particleUv * 2.0 - 1.0;
    float radial = dot(centered, centered);
    if (radial >= 1.0) discard;

    float opaqueDepth = subpassLoad(sceneDepth).r;
    float softFade = clamp(
        (opaqueDepth - gl_FragCoord.z) * 160.0, 0.0, 1.0);
    float alpha = particleColor.a * (1.0 - smoothstep(0.55, 1.0, radial)) *
        softFade;
    if (alpha <= 0.001) discard;
    outColor = vec4(particleColor.rgb, alpha);
}
