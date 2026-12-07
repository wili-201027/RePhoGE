// render.vert
#version 450

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec3 inColor;
layout(location = 3) in float inEmissive;
layout(location = 4) in float inAlpha;
layout(location = 5) in vec3 inIndirectColor;
layout(location = 6) in float inRoomId;
layout(location = 7) in vec4 inPbrProperties;
layout(location = 8) in vec4 inSurfaceEffects;
layout(location = 9) in vec3 inTextureOrigin;
// position - previousPosition (mundo). (0,0,0) para geometría estática.
layout(location = 10) in vec3 inPositionDelta;

// Solo se declara el inicio del bloque de iluminación (std140, offset 0): las
// matrices viewProj+jitter del fotograma anterior, una por pasada de cámara.
layout(set = 0, binding = 0, std140) uniform LightingBlock {
    mat4 prevMvps[8];
} lighting;

layout(push_constant) uniform DrawConstants {
    mat4 mvp;       // Con jitter (para dibujar)
    vec4 clipPlane;
    uint clipEnabled;
    uint debugMode;
    float depthNear;
    float depthFar;
    vec4 cameraPosition;
    uint passIndex;
} drawConstants;

layout(location = 0) out vec3 worldPosition;
layout(location = 1) out vec3 worldNormal;
layout(location = 2) out vec3 vertexColor;
layout(location = 3) out float emissive;
layout(location = 4) out float alpha;
layout(location = 5) out vec3 indirectColor;
layout(location = 6) flat out int roomId;
layout(location = 7) out vec4 pbrProperties;
layout(location = 8) out vec4 surfaceEffects;
layout(location = 9) out vec3 textureOrigin;
layout(location = 10) out vec4 currentClip;   // clip actual (con jitter)
layout(location = 11) out vec4 previousClip;  // clip anterior (con jitter previo)

void main() {
    worldPosition = inPosition;
    worldNormal = inNormal;
    vertexColor = inColor;
    emissive = inEmissive;
    alpha = inAlpha;
    indirectColor = inIndirectColor;
    roomId = int(round(inRoomId));
    pbrProperties = inPbrProperties;
    surfaceEffects = inSurfaceEffects;
    textureOrigin = inTextureOrigin;
    
    vec4 pos = vec4(inPosition, 1.0);
    gl_Position = drawConstants.mvp * pos;

    // Motion vector completo: el vértice se proyecta con la matriz actual y
    // con la del fotograma anterior aplicada a SU posición anterior. Así los
    // objetos que se mueven (y los portales, vía prevMvps[passIndex]) dejan
    // de heredar la velocidad de la cámara. El jitter de ambas matrices se
    // cancela en taau.frag.
    currentClip = gl_Position;
    previousClip = lighting.prevMvps[drawConstants.passIndex] *
        vec4(inPosition - inPositionDelta, 1.0);
}
