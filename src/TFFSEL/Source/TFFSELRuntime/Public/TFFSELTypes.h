#pragma once

#include "CoreMinimal.h"

/** Event bits shared by CPU tooling and GPU material classification. */
enum class ETFFSELMaterialFlags : uint32
{
    None          = 0,
    Specular      = 1u << 0,
    Transmissive  = 1u << 1,
    CausticSource = 1u << 2,
    CausticRecv   = 1u << 3,
    Collimated    = 1u << 4
};
ENUM_CLASS_FLAGS(ETFFSELMaterialFlags)

/**
 * GPU layout: seven float4 values, eight neighbour indices, and four metadata
 * uints = 160 bytes.
 * Keep this layout in sync with FTFFAnchor in TFFCommon.ush.
 * Neighbor links are world-space indices; index order must remain stable for
 * history reuse. Invalid neighbour index is 0xFFFFFFFF.
 */
struct alignas(16) FTFFAnchorGPU
{
    FVector4f PositionRadius = FVector4f(0, 0, 0, 0);
    FVector4f NormalRoughness = FVector4f(0, 0, 1, 1);
    FVector4f BaseColorConfidence = FVector4f(1, 1, 1, 0);
    FVector4f RadianceSH0 = FVector4f(0, 0, 0, 0);
    FVector4f IncidentSHX = FVector4f(0, 0, 0, 0);
    FVector4f IncidentSHY = FVector4f(0, 0, 0, 0);
    FVector4f IncidentSHZ = FVector4f(0, 0, 0, 0);
    uint32 Neighbors[8] = {
        0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
        0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu
    };
    uint32 SurfaceGroup = 0;
    uint32 NeighborCount = 0;
    uint32 Flags = 0;
    uint32 Padding = 0;
};
static_assert(sizeof(FTFFAnchorGPU) == 160, "FTFFAnchorGPU must match HLSL layout");

struct FTFFSELParameters
{
    float RelaxTime = 0.15f;
    float BounceGain = 0.25f;
    float ShadowResidualThreshold = 0.20f;
    float SpecularRoughnessThreshold = 0.12f;
    float MaxHistoryWeight = 0.95f;
    uint32 DebugMode = 0;
};
