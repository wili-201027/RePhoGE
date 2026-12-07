#version 450

struct Particle {
    vec4 posLife;
    vec4 velAge;
    vec4 color;
    vec4 sizeSeed;
};

layout(std430, binding = 0) readonly buffer Particles {
    Particle particles[];
};

layout(push_constant) uniform DrawParams {
    mat4 viewProjection;
    vec4 cameraRight; // xyz camera right, w soft fade distance
    vec4 cameraUp;
} drawParams;

layout(location = 0) out vec2 particleUv;
layout(location = 1) out vec4 particleColor;

const vec2 corners[6] = vec2[](
    vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0),
    vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));

void main() {
    Particle particle = particles[gl_InstanceIndex];
    float life = max(particle.posLife.w, 0.0);
    float age = max(particle.velAge.w, 0.0);
    if (life <= 0.0 || age >= life) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        particleUv = vec2(0.0);
        particleColor = vec4(0.0);
        return;
    }

    vec2 corner = corners[gl_VertexIndex];
    float ageFraction = clamp(age / life, 0.0, 1.0);
    float size = mix(particle.sizeSeed.x, particle.sizeSeed.y, ageFraction);
    vec3 worldPosition = particle.posLife.xyz +
        drawParams.cameraRight.xyz * (corner.x * size) +
        drawParams.cameraUp.xyz * (corner.y * size);
    gl_Position = drawParams.viewProjection * vec4(worldPosition, 1.0);
    particleUv = corner * 0.5 + 0.5;
    particleColor = vec4(
        particle.color.rgb, particle.color.a * (1.0 - ageFraction));
}
