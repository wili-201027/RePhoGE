// fullscreen.vert
#version 450
layout(location = 0) out vec2 outUV;

void main() {
    // Genera 3 vértices que cubren [-1, 1] automáticamente usando gl_VertexIndex (0, 1, 2)
    outUV = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(outUV * 2.0 - 1.0, 0.0, 1.0);
}
