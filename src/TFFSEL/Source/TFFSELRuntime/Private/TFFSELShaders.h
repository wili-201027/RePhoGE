#pragma once

#include "GlobalShader.h"
#include "ShaderParameterStruct.h"
#include "SceneTexturesConfig.h"
#include "TFFSELTypes.h"

class FTFFTransportCS : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FTFFTransportCS);
    SHADER_USE_PARAMETER_STRUCT(FTFFTransportCS, FGlobalShader);
public:
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, PreviousField)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, DirectDiffuseInput)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneDepth)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, WorldNormal)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, BaseColorRoughness)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutputField)
        SHADER_PARAMETER(FIntPoint, BufferExtent)
        SHADER_PARAMETER(float, DeltaTime)
        SHADER_PARAMETER(float, RelaxTime)
        SHADER_PARAMETER(float, BounceGain)
        SHADER_PARAMETER(uint32, bResetHistory)
    END_SHADER_PARAMETER_STRUCT()
};

class FTFFAnchorTransportCS : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FTFFAnchorTransportCS);
    SHADER_USE_PARAMETER_STRUCT(FTFFAnchorTransportCS, FGlobalShader);
public:
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FTFFAnchorGPU>, CurrentAnchors)
        SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FTFFAnchorGPU>, PreviousAnchors)
        SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, DirectDiffuseInput)
        SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<FTFFAnchorGPU>, OutputAnchors)
        SHADER_PARAMETER(uint32, AnchorCount)
        SHADER_PARAMETER(float, DeltaTime)
        SHADER_PARAMETER(float, RelaxTime)
        SHADER_PARAMETER(float, BounceGain)
        SHADER_PARAMETER(float, MaxHistoryWeight)
        SHADER_PARAMETER(uint32, bResetHistory)
    END_SHADER_PARAMETER_STRUCT()

    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
    {
        return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
    }
};

class FTFFAnchorDebugViewCS : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FTFFAnchorDebugViewCS);
    SHADER_USE_PARAMETER_STRUCT(FTFFAnchorDebugViewCS, FGlobalShader);
public:
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, AnchorIndexTexture)
        SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FTFFAnchorGPU>, AnchorField)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutputColor)
        SHADER_PARAMETER(FIntPoint, BufferExtent)
        SHADER_PARAMETER(uint32, AnchorCount)
        SHADER_PARAMETER(uint32, DebugMode)
    END_SHADER_PARAMETER_STRUCT()
};

class FTFFOracleCS : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FTFFOracleCS);
    SHADER_USE_PARAMETER_STRUCT(FTFFOracleCS, FGlobalShader);
public:
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, TFFField)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneDepth)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, WorldNormal)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, BaseColorRoughness)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, BaseVisibility)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, MaterialFlags)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OracleMask)
        SHADER_PARAMETER(FIntPoint, BufferExtent)
        SHADER_PARAMETER(float, ShadowThreshold)
        SHADER_PARAMETER(float, RoughnessThreshold)
    END_SHADER_PARAMETER_STRUCT()
};

class FSELShadowCorrectionCS : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FSELShadowCorrectionCS);
    SHADER_USE_PARAMETER_STRUCT(FSELShadowCorrectionCS, FGlobalShader);
public:
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, OracleMask)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, DirectUnshadowed)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, BaseVisibility)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, ExactVisibility)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, ShadowCorrection)
        SHADER_PARAMETER(FIntPoint, BufferExtent)
    END_SHADER_PARAMETER_STRUCT()
};

class FTFFSELCompositionCS : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FTFFSELCompositionCS);
    SHADER_USE_PARAMETER_STRUCT(FTFFSELCompositionCS, FGlobalShader);
public:
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneColorDirectOnly)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, TFFIndirect)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, ShadowCorrection)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SELSpecularContribution)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SELCausticContribution)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutputColor)
        SHADER_PARAMETER(FIntPoint, BufferExtent)
        SHADER_PARAMETER(uint32, DebugMode)
    END_SHADER_PARAMETER_STRUCT()
};

class FSELSpecularResolveCS : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FSELSpecularResolveCS);
    SHADER_USE_PARAMETER_STRUCT(FSELSpecularResolveCS, FGlobalShader);
public:
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, OracleMask)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, TracedSpecularRadiance)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, SELSpecularContribution)
        SHADER_PARAMETER(FIntPoint, BufferExtent)
    END_SHADER_PARAMETER_STRUCT()
};

class FSELCausticResolveCS : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FSELCausticResolveCS);
    SHADER_USE_PARAMETER_STRUCT(FSELCausticResolveCS, FGlobalShader);
public:
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, OracleMask)
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, PhotonDensity)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, SELCausticContribution)
        SHADER_PARAMETER(FIntPoint, BufferExtent)
        SHADER_PARAMETER(float, CausticScale)
    END_SHADER_PARAMETER_STRUCT()
};

class FTFFSELDebugViewCS : public FGlobalShader
{
    DECLARE_GLOBAL_SHADER(FTFFSELDebugViewCS);
    SHADER_USE_PARAMETER_STRUCT(FTFFSELDebugViewCS, FGlobalShader);
public:
    BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
        SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneColorInput)
        SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneTextureUniformParameters, SceneTexturesStruct)
        SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
        SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutputColor)
        SHADER_PARAMETER(FIntPoint, BufferExtent)
        SHADER_PARAMETER(FIntPoint, ViewRectMin)
        SHADER_PARAMETER(FIntPoint, ViewRectSize)
        SHADER_PARAMETER(uint32, DebugMode)
    END_SHADER_PARAMETER_STRUCT()

    static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
    {
        return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
    }
};
