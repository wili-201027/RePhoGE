#include "TFFSELRuntimeModule.h"

#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "ShaderCore.h"
#include "SceneViewExtension.h"
#include "TFFSELViewExtension.h"

DEFINE_LOG_CATEGORY_STATIC(LogTFFSEL, Log, All);

void FTFFSELRuntimeModule::StartupModule()
{
    const TSharedPtr<IPlugin> Plugin =
        IPluginManager::Get().FindPlugin(TEXT("TFFSEL"));

    if (!Plugin.IsValid())
    {
        UE_LOG(LogTFFSEL, Error, TEXT("TFFSEL plugin descriptor was not found."));
        return;
    }

    const FString ShaderDirectory = FPaths::Combine(
        Plugin->GetBaseDir(), TEXT("Shaders"));

    AddShaderSourceDirectoryMapping(
        TEXT("/Plugin/TFFSEL"), ShaderDirectory);

    ViewExtension = FSceneViewExtensions::NewExtension<FTFFSELViewExtension>();
    UE_LOG(LogTFFSEL, Log, TEXT("TFFSEL runtime module started. RDG integration passes are available to Renderer."));
}

void FTFFSELRuntimeModule::ShutdownModule()
{
    ViewExtension.Reset();
}

IMPLEMENT_MODULE(FTFFSELRuntimeModule, TFFSELRuntime)
