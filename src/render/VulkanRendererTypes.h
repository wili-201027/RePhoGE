#pragma once

namespace VulkanRendererInternal {

struct Vertex {
    float position[3];
    float normal[3];
    float color[3];
    float emissive;
    float alpha;
    float indirectColor[3];
    float roomId;
    float pbrProperties[4];
    float surfaceEffects[4];
    float textureOrigin[3];
    // position - previousPosition (mundo), para motion vectors. Cero = estático.
    float positionDelta[3];
};

struct Mat4 {
    float values[16] = {};
};

inline constexpr float CAMERA_NEAR_PLANE = 0.08f;
inline constexpr float CAMERA_FAR_PLANE = 100.0f;

}
