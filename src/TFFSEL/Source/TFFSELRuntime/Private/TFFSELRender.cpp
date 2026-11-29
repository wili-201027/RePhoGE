#include "TFFSELRender.h"

#include "TFFSELShaders.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RHIStaticStates.h"

void BuildTFFAnchorNeighborGraph(
    TArray<FTFFAnchorGPU>& Anchors,
    float CellSize,
    float MaxNeighborDistance)
{
    check(CellSize > 0.0f);
    check(MaxNeighborDistance > 0.0f);
    check(FMath::IsFinite(CellSize) && FMath::IsFinite(MaxNeighborDistance));

    struct FAnchorCandidate
    {
        float DistanceSquared;
        uint32 Index;
    };

    TMap<FIntVector, TArray<uint32>> SpatialHash;
    SpatialHash.Reserve(Anchors.Num());

    for (int32 Index = 0; Index < Anchors.Num(); ++Index)
    {
        FTFFAnchorGPU& Anchor = Anchors[Index];
        const FVector3f Position(
            Anchor.PositionRadius.X,
            Anchor.PositionRadius.Y,
            Anchor.PositionRadius.Z);
        const FIntVector Cell(
            FMath::FloorToInt(Position.X / CellSize),
            FMath::FloorToInt(Position.Y / CellSize),
            FMath::FloorToInt(Position.Z / CellSize));
        SpatialHash.FindOrAdd(Cell).Add(static_cast<uint32>(Index));
    }

    const int32 CellSearchRadius = FMath::CeilToInt(MaxNeighborDistance / CellSize);
    const float MaxDistanceSquared = FMath::Square(MaxNeighborDistance);

    for (int32 Index = 0; Index < Anchors.Num(); ++Index)
    {
        FTFFAnchorGPU& Anchor = Anchors[Index];
        FMemory::Memset(Anchor.Neighbors, 0xFF, sizeof(Anchor.Neighbors));
        Anchor.NeighborCount = 0;

        const FVector3f Position(
            Anchor.PositionRadius.X,
            Anchor.PositionRadius.Y,
            Anchor.PositionRadius.Z);
        const FIntVector Cell(
            FMath::FloorToInt(Position.X / CellSize),
            FMath::FloorToInt(Position.Y / CellSize),
            FMath::FloorToInt(Position.Z / CellSize));

        TArray<FAnchorCandidate, TInlineAllocator<16>> Candidates;
        for (int32 Z = -CellSearchRadius; Z <= CellSearchRadius; ++Z)
        {
            for (int32 Y = -CellSearchRadius; Y <= CellSearchRadius; ++Y)
            {
                for (int32 X = -CellSearchRadius; X <= CellSearchRadius; ++X)
                {
                    const TArray<uint32>* CellAnchors =
                        SpatialHash.Find(Cell + FIntVector(X, Y, Z));
                    if (!CellAnchors)
                    {
                        continue;
                    }

                    for (const uint32 CandidateIndex : *CellAnchors)
                    {
                        if (CandidateIndex == static_cast<uint32>(Index))
                        {
                            continue;
                        }

                        const FTFFAnchorGPU& Candidate = Anchors[CandidateIndex];
                        if (Anchor.SurfaceGroup != 0 &&
                            Candidate.SurfaceGroup != 0 &&
                            Anchor.SurfaceGroup != Candidate.SurfaceGroup)
                        {
                            continue;
                        }

                        const FVector3f Delta(
                            Candidate.PositionRadius.X - Position.X,
                            Candidate.PositionRadius.Y - Position.Y,
                            Candidate.PositionRadius.Z - Position.Z);
                        const float DistanceSquared = Delta.SizeSquared();
                        if (DistanceSquared <= MaxDistanceSquared)
                        {
                            Candidates.Add({DistanceSquared, CandidateIndex});
                        }
                    }
                }
            }
        }

        Candidates.Sort([](const FAnchorCandidate& A, const FAnchorCandidate& B)
        {
            return A.DistanceSquared < B.DistanceSquared;
        });

        Anchor.NeighborCount = FMath::Min(
            static_cast<uint32>(Candidates.Num()),
            static_cast<uint32>(UE_ARRAY_COUNT(Anchor.Neighbors)));
        for (uint32 NeighborIndex = 0; NeighborIndex < Anchor.NeighborCount; ++NeighborIndex)
        {
            Anchor.Neighbors[NeighborIndex] = Candidates[NeighborIndex].Index;
        }
    }
}

namespace TFFSEL
{
    static FRDGTextureRef CreateOutputLike(
        FRDGBuilder& GraphBuilder,
        FRDGTextureRef Reference,
        const TCHAR* Name)
    {
        check(Reference);
        FRDGTextureDesc Desc = Reference->Desc;
        Desc.Format = PF_FloatRGBA;
        Desc.Flags |= TexCreate_ShaderResource | TexCreate_UAV;
        Desc.ClearValue = FClearValueBinding::Black;
        return GraphBuilder.CreateTexture(Desc, Name);
    }

    static FIntVector GetGroupCount(FRDGTextureRef Texture)
    {
        return FComputeShaderUtils::GetGroupCount(
            Texture->Desc.Extent, FIntPoint(8, 8));
    }
}

FRDGBufferRef AddTFFAnchorTransportPass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGBufferRef CurrentAnchors,
    FRDGBufferRef PreviousAnchors,
    FRDGBufferRef DirectDiffusePerAnchor,
    uint32 AnchorCount,
    float DeltaTime,
    const FTFFSELParameters& Parameters,
    bool bResetHistory)
{
    check(CurrentAnchors && PreviousAnchors && DirectDiffusePerAnchor);
    check(AnchorCount > 0);
    check(CurrentAnchors->Desc.BytesPerElement == sizeof(FTFFAnchorGPU));
    check(PreviousAnchors->Desc.BytesPerElement == sizeof(FTFFAnchorGPU));
    check(DirectDiffusePerAnchor->Desc.BytesPerElement == sizeof(FVector4f));
    check(CurrentAnchors->Desc.NumElements >= AnchorCount);
    check(PreviousAnchors->Desc.NumElements >= AnchorCount);
    check(DirectDiffusePerAnchor->Desc.NumElements >= AnchorCount);

    FRDGBufferRef OutputAnchors = GraphBuilder.CreateBuffer(
        FRDGBufferDesc::CreateStructuredDesc(sizeof(FTFFAnchorGPU), AnchorCount),
        TEXT("TFF.WorldAnchorField"));

    TShaderMapRef<FTFFAnchorTransportCS> Shader(
        GetGlobalShaderMap(FeatureLevel));
    FTFFAnchorTransportCS::FParameters* PassParameters =
        GraphBuilder.AllocParameters<FTFFAnchorTransportCS::FParameters>();
    PassParameters->CurrentAnchors = GraphBuilder.CreateSRV(CurrentAnchors);
    PassParameters->PreviousAnchors = GraphBuilder.CreateSRV(PreviousAnchors);
    PassParameters->DirectDiffuseInput = GraphBuilder.CreateSRV(DirectDiffusePerAnchor);
    PassParameters->OutputAnchors = GraphBuilder.CreateUAV(OutputAnchors);
    PassParameters->AnchorCount = AnchorCount;
    PassParameters->DeltaTime = FMath::Clamp(DeltaTime, 0.0f, 0.1f);
    PassParameters->RelaxTime = FMath::Max(Parameters.RelaxTime, 0.001f);
    PassParameters->BounceGain = FMath::Clamp(Parameters.BounceGain, 0.0f, 0.95f);
    PassParameters->MaxHistoryWeight = FMath::Clamp(
        Parameters.MaxHistoryWeight, 0.0f, 0.99f);
    PassParameters->bResetHistory = bResetHistory ? 1u : 0u;

    FComputeShaderUtils::AddPass(
        GraphBuilder,
        RDG_EVENT_NAME("TFF.WorldAnchorTransport"),
        Shader,
        PassParameters,
        FComputeShaderUtils::GetGroupCount(
            FIntVector(static_cast<int32>(AnchorCount), 1, 1),
            FIntVector(64, 1, 1)));

    return OutputAnchors;
}

FRDGTextureRef AddTFFAnchorDebugViewPass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef AnchorIndexTexture,
    FRDGBufferRef AnchorField,
    uint32 AnchorCount,
    uint32 DebugMode)
{
    check(AnchorIndexTexture && AnchorField);
    check(AnchorCount > 0);
    check(AnchorField->Desc.BytesPerElement == sizeof(FTFFAnchorGPU));
    check(AnchorField->Desc.NumElements >= AnchorCount);

    FRDGTextureRef Output = TFFSEL::CreateOutputLike(
        GraphBuilder, AnchorIndexTexture, TEXT("TFF.WorldAnchorDebugView"));

    TShaderMapRef<FTFFAnchorDebugViewCS> Shader(
        GetGlobalShaderMap(FeatureLevel));
    FTFFAnchorDebugViewCS::FParameters* PassParameters =
        GraphBuilder.AllocParameters<FTFFAnchorDebugViewCS::FParameters>();
    PassParameters->AnchorIndexTexture = AnchorIndexTexture;
    PassParameters->AnchorField = GraphBuilder.CreateSRV(AnchorField);
    PassParameters->OutputColor = GraphBuilder.CreateUAV(Output);
    PassParameters->BufferExtent = Output->Desc.Extent;
    PassParameters->AnchorCount = AnchorCount;
    PassParameters->DebugMode = FMath::Min(DebugMode, 2u);

    FComputeShaderUtils::AddPass(
        GraphBuilder,
        RDG_EVENT_NAME("TFF.WorldAnchorDebugView"),
        Shader,
        PassParameters,
        TFFSEL::GetGroupCount(Output));

    return Output;
}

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
    bool bResetHistory)
{
    check(DirectDiffuseInput && SceneDepth && WorldNormal && BaseColorRoughness);
    check(PreviousField);

    FRDGTextureRef Output = TFFSEL::CreateOutputLike(
        GraphBuilder, DirectDiffuseInput, TEXT("TFF.TransportField"));

    TShaderMapRef<FTFFTransportCS> Shader(
        GetGlobalShaderMap(FeatureLevel));

    FTFFTransportCS::FParameters* PassParameters =
        GraphBuilder.AllocParameters<FTFFTransportCS::FParameters>();

    PassParameters->PreviousField = PreviousField;
    PassParameters->DirectDiffuseInput = DirectDiffuseInput;
    PassParameters->SceneDepth = SceneDepth;
    PassParameters->WorldNormal = WorldNormal;
    PassParameters->BaseColorRoughness = BaseColorRoughness;
    PassParameters->OutputField = GraphBuilder.CreateUAV(Output);
    PassParameters->BufferExtent = Output->Desc.Extent;
    PassParameters->DeltaTime = FMath::Clamp(DeltaTime, 0.0f, 0.1f);
    PassParameters->RelaxTime = FMath::Max(Parameters.RelaxTime, 0.001f);
    PassParameters->BounceGain = FMath::Clamp(Parameters.BounceGain, 0.0f, 0.95f);
    PassParameters->bResetHistory = bResetHistory ? 1u : 0u;

    FComputeShaderUtils::AddPass(
        GraphBuilder,
        RDG_EVENT_NAME("TFF.TransportRelax"),
        Shader,
        PassParameters,
        TFFSEL::GetGroupCount(Output));

    return Output;
}

FRDGTextureRef AddTFFOraclePass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef TFFField,
    FRDGTextureRef SceneDepth,
    FRDGTextureRef WorldNormal,
    FRDGTextureRef BaseColorRoughness,
    FRDGTextureRef BaseVisibility,
    FRDGTextureRef MaterialFlags,
    const FTFFSELParameters& Parameters)
{
    check(TFFField && SceneDepth && WorldNormal && BaseColorRoughness);
    check(BaseVisibility && MaterialFlags);

    FRDGTextureRef Output = TFFSEL::CreateOutputLike(
        GraphBuilder, TFFField, TEXT("TFFSEL.OracleMask"));

    TShaderMapRef<FTFFOracleCS> Shader(
        GetGlobalShaderMap(FeatureLevel));

    FTFFOracleCS::FParameters* PassParameters =
        GraphBuilder.AllocParameters<FTFFOracleCS::FParameters>();

    PassParameters->TFFField = TFFField;
    PassParameters->SceneDepth = SceneDepth;
    PassParameters->WorldNormal = WorldNormal;
    PassParameters->BaseColorRoughness = BaseColorRoughness;
    PassParameters->BaseVisibility = BaseVisibility;
    PassParameters->MaterialFlags = MaterialFlags;
    PassParameters->OracleMask = GraphBuilder.CreateUAV(Output);
    PassParameters->BufferExtent = Output->Desc.Extent;
    PassParameters->ShadowThreshold = Parameters.ShadowResidualThreshold;
    PassParameters->RoughnessThreshold = Parameters.SpecularRoughnessThreshold;

    FComputeShaderUtils::AddPass(
        GraphBuilder,
        RDG_EVENT_NAME("TFFSEL.SingularityOracle"),
        Shader,
        PassParameters,
        TFFSEL::GetGroupCount(Output));

    return Output;
}

FRDGTextureRef AddSELShadowCorrectionPass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef OracleMask,
    FRDGTextureRef DirectUnshadowed,
    FRDGTextureRef BaseVisibility,
    FRDGTextureRef ExactVisibility)
{
    check(OracleMask && DirectUnshadowed && BaseVisibility && ExactVisibility);

    FRDGTextureRef Output = TFFSEL::CreateOutputLike(
        GraphBuilder, DirectUnshadowed, TEXT("SEL.ShadowCorrection"));

    TShaderMapRef<FSELShadowCorrectionCS> Shader(
        GetGlobalShaderMap(FeatureLevel));

    FSELShadowCorrectionCS::FParameters* PassParameters =
        GraphBuilder.AllocParameters<FSELShadowCorrectionCS::FParameters>();

    PassParameters->OracleMask = OracleMask;
    PassParameters->DirectUnshadowed = DirectUnshadowed;
    PassParameters->BaseVisibility = BaseVisibility;
    PassParameters->ExactVisibility = ExactVisibility;
    PassParameters->ShadowCorrection = GraphBuilder.CreateUAV(Output);
    PassParameters->BufferExtent = Output->Desc.Extent;

    FComputeShaderUtils::AddPass(
        GraphBuilder,
        RDG_EVENT_NAME("SEL.ShadowCorrection"),
        Shader,
        PassParameters,
        TFFSEL::GetGroupCount(Output));

    return Output;
}

FRDGTextureRef AddSELSpecularResolvePass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef OracleMask,
    FRDGTextureRef TracedSpecularRadiance)
{
    check(OracleMask && TracedSpecularRadiance);
    FRDGTextureRef Output = TFFSEL::CreateOutputLike(
        GraphBuilder, TracedSpecularRadiance, TEXT("SEL.SpecularContribution"));

    TShaderMapRef<FSELSpecularResolveCS> Shader(
        GetGlobalShaderMap(FeatureLevel));
    FSELSpecularResolveCS::FParameters* PassParameters =
        GraphBuilder.AllocParameters<FSELSpecularResolveCS::FParameters>();
    PassParameters->OracleMask = OracleMask;
    PassParameters->TracedSpecularRadiance = TracedSpecularRadiance;
    PassParameters->SELSpecularContribution = GraphBuilder.CreateUAV(Output);
    PassParameters->BufferExtent = Output->Desc.Extent;

    FComputeShaderUtils::AddPass(
        GraphBuilder, RDG_EVENT_NAME("SEL.SpecularResolve"), Shader,
        PassParameters, TFFSEL::GetGroupCount(Output));
    return Output;
}

FRDGTextureRef AddSELCausticResolvePass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef OracleMask,
    FRDGTextureRef PhotonDensity,
    float CausticScale)
{
    check(OracleMask && PhotonDensity);
    FRDGTextureRef Output = TFFSEL::CreateOutputLike(
        GraphBuilder, PhotonDensity, TEXT("SEL.CausticContribution"));

    TShaderMapRef<FSELCausticResolveCS> Shader(
        GetGlobalShaderMap(FeatureLevel));
    FSELCausticResolveCS::FParameters* PassParameters =
        GraphBuilder.AllocParameters<FSELCausticResolveCS::FParameters>();
    PassParameters->OracleMask = OracleMask;
    PassParameters->PhotonDensity = PhotonDensity;
    PassParameters->SELCausticContribution = GraphBuilder.CreateUAV(Output);
    PassParameters->BufferExtent = Output->Desc.Extent;
    PassParameters->CausticScale = FMath::Max(CausticScale, 0.0f);

    FComputeShaderUtils::AddPass(
        GraphBuilder, RDG_EVENT_NAME("SEL.CausticResolve"), Shader,
        PassParameters, TFFSEL::GetGroupCount(Output));
    return Output;
}

FRDGTextureRef AddTFFSELCompositionPass(
    FRDGBuilder& GraphBuilder,
    ERHIFeatureLevel::Type FeatureLevel,
    FRDGTextureRef SceneColorDirectOnly,
    FRDGTextureRef TFFIndirect,
    FRDGTextureRef ShadowCorrection,
    FRDGTextureRef SELSpecularContribution,
    FRDGTextureRef SELCausticContribution,
    uint32 DebugMode)
{
    check(SceneColorDirectOnly && TFFIndirect && ShadowCorrection);

    // Optional event contributions can be black-cleared textures.
    check(SELSpecularContribution && SELCausticContribution);

    FRDGTextureRef Output = TFFSEL::CreateOutputLike(
        GraphBuilder, SceneColorDirectOnly, TEXT("TFFSEL.CompositedHDR"));

    TShaderMapRef<FTFFSELCompositionCS> Shader(
        GetGlobalShaderMap(FeatureLevel));

    FTFFSELCompositionCS::FParameters* PassParameters =
        GraphBuilder.AllocParameters<FTFFSELCompositionCS::FParameters>();

    PassParameters->SceneColorDirectOnly = SceneColorDirectOnly;
    PassParameters->TFFIndirect = TFFIndirect;
    PassParameters->ShadowCorrection = ShadowCorrection;
    PassParameters->SELSpecularContribution = SELSpecularContribution;
    PassParameters->SELCausticContribution = SELCausticContribution;
    PassParameters->OutputColor = GraphBuilder.CreateUAV(Output);
    PassParameters->BufferExtent = Output->Desc.Extent;
    PassParameters->DebugMode = DebugMode;

    FComputeShaderUtils::AddPass(
        GraphBuilder,
        RDG_EVENT_NAME("TFFSEL.ComposeHDR"),
        Shader,
        PassParameters,
        TFFSEL::GetGroupCount(Output));

    return Output;
}
