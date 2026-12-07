#version 450
// Upsample con filtro de tienda 3x3 y suma con el nivel de mayor resolución.
layout(set = 0, binding = 0) uniform sampler2D lowerMip;   // nivel acumulado más pequeño
layout(set = 0, binding = 1) uniform sampler2D higherMip;  // nivel descendente a esta resolución
layout(push_constant) uniform P { float scatter; } pc;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;
void main() {
    vec2 t = 1.0 / vec2(textureSize(lowerMip, 0));
    vec3 s = texture(lowerMip, uv + t * vec2(-1.0, -1.0)).rgb * 1.0 +
             texture(lowerMip, uv + t * vec2( 0.0, -1.0)).rgb * 2.0 +
             texture(lowerMip, uv + t * vec2( 1.0, -1.0)).rgb * 1.0 +
             texture(lowerMip, uv + t * vec2(-1.0,  0.0)).rgb * 2.0 +
             texture(lowerMip, uv).rgb * 4.0 +
             texture(lowerMip, uv + t * vec2( 1.0,  0.0)).rgb * 2.0 +
             texture(lowerMip, uv + t * vec2(-1.0,  1.0)).rgb * 1.0 +
             texture(lowerMip, uv + t * vec2( 0.0,  1.0)).rgb * 2.0 +
             texture(lowerMip, uv + t * vec2( 1.0,  1.0)).rgb * 1.0;
    s /= 16.0;
    outColor = vec4(texture(higherMip, uv).rgb + s * pc.scatter, 1.0);
}
