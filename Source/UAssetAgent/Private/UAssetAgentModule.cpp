#include "Modules/ModuleManager.h"

namespace UAssetAgent
{
    void StartLiveEditor();
    void StopLiveEditor();
}

class FUAssetAgentModule final : public IModuleInterface
{
public:
    virtual void StartupModule() override { UAssetAgent::StartLiveEditor(); }
    virtual void ShutdownModule() override { UAssetAgent::StopLiveEditor(); }
};

IMPLEMENT_MODULE(FUAssetAgentModule, UAssetAgent)
