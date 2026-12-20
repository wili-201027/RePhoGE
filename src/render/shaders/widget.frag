#version 450

layout(set = 0, binding = 0) uniform sampler2D widgetSurface;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

void main() {
    // The host sends straight-alpha RGBA8. The Vulkan pipeline applies
    // SRC_ALPHA / ONE_MINUS_SRC_ALPHA blending over the post-FXAA frame.
    outColor = texture(widgetSurface, uv);
}