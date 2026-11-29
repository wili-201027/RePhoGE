#include "TFFSELViewExtension.h"
#include "TFFSELShaders.h"

#include "PostProcess/PostProcessMaterialInputs.h"
#include "RenderGraphUtils.h"

static TAutoConsoleVariable<int32> CVarTFFSELHook(
    TEXT("r.TFFSEL.Hook"),
    0,
    TEXT("0: Disabled | 1: Enable the TFFSEL post-process integration hook."),
    ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarTFFSELDebugMode(
    TEXT("r.TFFSEL.DebugMode"),
    0,
    TEXT("0: SceneColor | 1: World normal | 2: Roughness | 3: Geometry edges | 4: Oracle candidates | 5: SceneColor reference."),
    ECVF_RenderThreadSafe);

FTFFSELViewExtension::FTFFSELViewExtension(const FAutoRegister& AutoRegister)
    : FSceneViewExtensionBase(AutoRegister)
{
}

void FTFFSELViewExtension::SubscribeToPostProcessingPass(
    EPostProcessingPass Pass,
    const FSceneView&,
    FAfterPassCallbackDelegateArray& InOutPassCallbacks,
    bool)
{
    if (CVarTFFSELHook.GetValueOnAnyThread() == 0 &&
        CVarTFFSELDebugMode.GetValueOnAnyThread() == 0)
    {
        return;
    }

    if (Pass == EPostProcessingPass::MotionBlur)
    {
        InOutPassCallbacks.Add(
            FAfterPassCallbackDelegate::CreateRaw(
                this, &FTFFSELViewExtension::AfterPass_RenderThread));
    }
}

FScreenPassTexture FTFFSELViewExtension::AfterPass_RenderThread(
    FRDGBuilder& GraphBuilder,
    const FSceneView& View,
    const FPostProcessMaterialInputs& Inputs)
{
    const FScreenPassTexture SceneColor = FScreenPassTexture::CopyFromSlice(
        GraphBuilder,
        Inputs.GetInput(EPostProcessMaterialInput::SceneColor));

    const int32 DebugMode = FMath::Clamp(
        CVarTFFSELDebugMode.GetValueOnRenderThread(), 0, 5);
    if (DebugMode == 0 || !SceneColor.IsValid() ||
        !Inputs.SceneTextures.SceneTextures)
    {
        return SceneColor;
    }
    if (View.GetFeatureLevel() < ERHIFeatureLevel::SM5)
    {
        return SceneColor;
    }

    FRDGTextureDesc OutputDesc = SceneColor.Texture->Desc;
    OutputDesc.Format = PF_FloatRGBA;
    OutputDesc.Flags |= TexCreate_ShaderResource | TexCreate_UAV;
    OutputDesc.ClearValue = FClearValueBinding::Black;
    FRDGTextureRef Output = GraphBuilder.CreateTexture(
        OutputDesc, TEXT("TFFSEL.DebugView"));

    TShaderMapRef<FTFFSELDebugViewCS> Shader(
        GetGlobalShaderMap(View.GetFeatureLevel()));
    FTFFSELDebugViewCS::FParameters* PassParameters =
        GraphBuilder.AllocParameters<FTFFSELDebugViewCS::FParameters>();
    PassParameters->SceneColorInput = SceneColor.Texture;
    PassParameters->SceneTexturesStruct = Inputs.SceneTextures.SceneTextures;
    PassParameters->View = View.ViewUniformBuffer;
    PassParameters->OutputColor = GraphBuilder.CreateUAV(Output);
    PassParameters->BufferExtent = OutputDesc.Extent;
    PassParameters->ViewRectMin = SceneColor.ViewRect.Min;
    PassParameters->ViewRectSize = SceneColor.ViewRect.Size();
    PassParameters->DebugMode = static_cast<uint32>(DebugMode);

    FComputeShaderUtils::AddPass(
        GraphBuilder,
        RDG_EVENT_NAME("TFFSEL.DebugView(%d)", DebugMode),
        Shader,
        PassParameters,
        FComputeShaderUtils::GetGroupCount(
            SceneColor.ViewRect.Size(), FIntPoint(8, 8)));

    return FScreenPassTexture(Output, SceneColor.ViewRect);
}
