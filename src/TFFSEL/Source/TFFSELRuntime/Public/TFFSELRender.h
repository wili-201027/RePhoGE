#pragma once

#include "CoreMinimal.h"
#include "RenderGraphFwd.h"
#include "RenderGraphResources.h"
#include "TFFSELTypes.h"

/** Inputs supplied by an integration point inside Renderer. All textures must
 * cover the same dispatch extent (or be adapted before calling these helpers).
 * DirectDiffuseInput is the direct diffuse source radiance delegated to TFF,
 * not already-composited SceneColor or Lumen GI. PreviousField and the
 * transport result contain indirect radiance only.
 */
struct FTFFSELRenderInputs
{
    FRDGBufferRef CurrentAnchors = nullptr;
    FRDGBufferRef PreviousAnchors = nullptr;
    FRDGBufferRef DirectDiffusePerAnchor = nullptr;
    uint32 AnchorCount = 0;
    FRDGTextureRef PreviousField = nullptr;
    FRDGTextureRef DirectDiffuseInput = nullptr;
    FRDGTextureRef SceneDepth = nullptr;
    FRDGTextureRef WorldNormal = nullptr;
    FRDGTextureRef BaseColorRoughness = nullptr;
    FRDGTextureRef BaseVisibility = nullptr;
    FRDGTextureRef ExactVisibility = nullptr;
    FRDGTextureRef MaterialFlags = nullptr;
    FRDGTextureRef SceneColorDirectOnly = nullptr;
    FRDGTextureRef SELSpecularContribution = nullptr;
    FRDGTextureRef SELCausticContribution = nullptr;
};

struct FTFFSELRenderOutputs
{
    FRDGBufferRef TFFAnchorField = nullptr;
    FRDGTextureRef TFFIndirect = nullptr;
    FRDGTextureRef OracleMask = nullptr;
    FRDGTextureRef ShadowCorrection = nullptr;
    FRDGTextureRef CompositedHDR = nullptr;
};

/** Builds up to eight nearest same-surface-group links per world-space anchor.
 * This is a geometric spatial-hash builder, not an occlusion/visibility test.
 */
void BuildTFFAnchorNeighborGraph(
    TArray<FTFFAnchorGPU>& Anchors,
    float CellSize,
    float MaxNeighborDistance);

/**
 * Propagates diffuse energy over a caller-provided world-space anchor graph.
 * DirectDiffusePerAnchor is outgoing direct diffuse radiance; the returned
 * anchor buffer contains indirect radiance and first-order incident direction.
 * Neighbour links must describe valid nearby surface connections; this pass
 * performs no ray tracing or visibility queries.
 */
FRDGBufferRef AddTFFAnchorTransportPass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGBufferRef CurrentAnchors,
    FRDGBufferRef PreviousAnchors,
    FRDGBufferRef DirectDiffusePerAnchor,
    uint32 AnchorCount,
    float DeltaTime,
    const FTFFSELParameters& Parameters,
    bool bResetHistory);

/** Visualizes an anchor field through a per-pixel anchor-index texture.
 * DebugMode 0 = indirect radiance, 1 = incident-flow direction, 2 = confidence.
 */
FRDGTextureRef AddTFFAnchorDebugViewPass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef AnchorIndexTexture,
    FRDGBufferRef AnchorField,
    uint32 AnchorCount,
    uint32 DebugMode);

/** Adds the TFF compute pass. Returns indirect radiance plus residual in alpha. */
FRDGTextureRef AddTFFTransportPass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef PreviousField,
    FRDGTextureRef DirectDiffuseInput,
    FRDGTextureRef SceneDepth,
    FRDGTextureRef WorldNormal,
    FRDGTextureRef BaseColorRoughness,
    float DeltaTime,
    const FTFFSELParameters& Parameters,
    bool bResetHistory);

/** Builds an RGBA mask: R shadow, G specular, B transmission, A caustic. */
FRDGTextureRef AddTFFOraclePass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef TFFField,
    FRDGTextureRef SceneDepth,
    FRDGTextureRef WorldNormal,
    FRDGTextureRef BaseColorRoughness,
    FRDGTextureRef BaseVisibility,
    FRDGTextureRef MaterialFlags,
    const FTFFSELParameters& Parameters);

/** Computes direct-light correction: Direct * (V_exact - V_base) * Oracle. */
FRDGTextureRef AddSELShadowCorrectionPass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef OracleMask,
    FRDGTextureRef DirectUnshadowed,
    FRDGTextureRef BaseVisibility,
    FRDGTextureRef ExactVisibility);

/** Resolve a pre-traced specular radiance texture through the Oracle mask. */
FRDGTextureRef AddSELSpecularResolvePass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef OracleMask,
    FRDGTextureRef TracedSpecularRadiance);

/** Resolve a radiometrically weighted photon/beam density texture. */
FRDGTextureRef AddSELCausticResolvePass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef OracleMask,
    FRDGTextureRef PhotonDensity,
    float CausticScale);

/** Composition expects direct-only scene color and TFF indirect only once. */
FRDGTextureRef AddTFFSELCompositionPass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef SceneColorDirectOnly,
    FRDGTextureRef TFFIndirect,
    FRDGTextureRef ShadowCorrection,
    FRDGTextureRef SELSpecularContribution,
    FRDGTextureRef SELCausticContribution,
    uint32 DebugMode);
