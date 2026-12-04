#pragma once

#include "Dom/JsonObject.h"
#include "Modules/ModuleInterface.h"

class UBlueprint;

class IUAssetAgentRig : public IModuleInterface
{
public:
    virtual bool Run(UBlueprint* Blueprint, const FJsonObject& Request, FJsonObject& Response, FString& Error) = 0;
};
