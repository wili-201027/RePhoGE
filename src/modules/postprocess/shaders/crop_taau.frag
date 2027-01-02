#version 450

layout(set = 0, binding = 0) uniform sampler2D taauColor;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

void main() {
    // TAAU already samples the valid padded source region. A second crop
    // introduced an unintended extra edge shrink and another resampling pass.
    outColor = texture(taauColor, uv);
}
