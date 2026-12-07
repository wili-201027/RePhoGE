#version 450

layout(set = 0, binding = 0) uniform sampler2D taauColor;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

void main() {
    vec2 margin = vec2(4.0) / vec2(textureSize(taauColor, 0));
    vec2 sourceUv = margin + uv * (vec2(1.0) - 2.0 * margin);
    outColor = texture(taauColor, sourceUv);
}
