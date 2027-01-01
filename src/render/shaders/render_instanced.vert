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
layout(location = 10) in vec3 inPositionDelta;

layout(set = 0, binding = 0, std140) uniform LightingBlock {
    mat4 prevMvps[8];
} lighting;

struct RenderInstanceData {
    mat4 worldFromLocal;
    mat4 previousWorldFromLocal;
    vec4 colorAlpha;
    vec4 indirectRoom;
    vec4 pbrProperties;
    vec4 surfaceEffects;
    vec4 emissiveData;
};
layout(set = 0, binding = 7, std430) readonly buffer RenderInstanceBuffer {
    RenderInstanceData instances[];
} renderInstances;

layout(push_constant) uniform DrawConstants {
    mat4 mvp;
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
layout(location = 10) out vec4 currentClip;
layout(location = 11) out vec4 previousClip;

void main() {
    RenderInstanceData instance = renderInstances.instances[gl_InstanceIndex];
    vec4 localPosition = vec4(inPosition, 1.0);
    vec4 worldPosition4 = instance.worldFromLocal * localPosition;
    mat3 linearTransform = mat3(instance.worldFromLocal);
    float determinant = determinant(linearTransform);
    mat3 normalTransform = abs(determinant) > 1e-8
        ? transpose(inverse(linearTransform))
        : linearTransform;
    // A reflection reverses triangle winding. Include the determinant sign so
    // the transformed normal matches the geometric face orientation used by
    // the CPU triangle builder.
    float orientationSign = determinant < 0.0 ? -1.0 : 1.0;

    worldPosition = worldPosition4.xyz;
    worldNormal = normalize(
        orientationSign * normalTransform * inNormal);
    vertexColor = inColor * instance.colorAlpha.rgb;
    emissive = inEmissive + instance.emissiveData.x;
    alpha = inAlpha * instance.colorAlpha.a;
    indirectColor = inIndirectColor + instance.indirectRoom.xyz;
    roomId = int(round(inRoomId + instance.indirectRoom.w));
    pbrProperties = inPbrProperties + instance.pbrProperties;
    surfaceEffects = inSurfaceEffects + instance.surfaceEffects;
    textureOrigin = (instance.worldFromLocal * vec4(inTextureOrigin, 1.0)).xyz;

    gl_Position = drawConstants.mvp * worldPosition4;
    currentClip = gl_Position;

    vec4 previousLocalPosition = vec4(inPosition - inPositionDelta, 1.0);
    vec4 previousWorldPosition =
        instance.previousWorldFromLocal * previousLocalPosition;
    previousClip = lighting.prevMvps[drawConstants.passIndex] *
        previousWorldPosition;
}
