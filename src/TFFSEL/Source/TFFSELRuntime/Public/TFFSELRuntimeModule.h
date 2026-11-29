#pragma once

#include "Modules/ModuleManager.h"

class FTFFSELViewExtension;

class FTFFSELRuntimeModule final : public IModuleInterface
{
public:
    virtual void StartupModule() override;
    virtual void ShutdownModule() override;

private:
    TSharedPtr<FTFFSELViewExtension, ESPMode::ThreadSafe> ViewExtension;
};
