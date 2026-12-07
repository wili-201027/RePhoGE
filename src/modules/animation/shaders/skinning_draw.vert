#version 450

struct SkinnedVertex {
    vec4 position;
    vec4 normal;
    vec4 previousPosition;
};

layout(std430, set = 0, binding = 0) readonly buffer SkinnedVertices {
    SkinnedVertex vertices[];
};

layout(std140, set = 0, binding = 1) uniform DrawParams {
    mat4 currentMvp;
    mat4 previousMvp;
    vec4 color;
} drawParams;

layout(location = 0) out vec3 worldNormal;
layout(location = 1) out vec4 vertexColor;
layout(location = 2) out vec4 currentClip;
layout(location = 3) out vec4 previousClip;

void main() {
    SkinnedVertex vertex = vertices[gl_VertexIndex];
    worldNormal = vertex.normal.xyz;
    vertexColor = drawParams.color;
    currentClip = drawParams.currentMvp * vertex.position;
    previousClip = drawParams.previousMvp * vertex.previousPosition;
    gl_Position = currentClip;
}
