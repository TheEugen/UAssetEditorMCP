static void ControlRigAction(const FString& Action, UBlueprint* Blueprint, const FJson& Request, const FJson& Response)
{
    Require(Action == TEXT("inspect") || Action == TEXT("apply"), TEXT("Control Rig supports inspect and apply"));
    const FString Package = Blueprint->GetOutermost()->GetName();
    const FString Filename = AssetFilename(Package);
    const FString Before = Revision(Filename);
    Response->SetStringField(TEXT("revision"), Before);
    const bool Apply = Action == TEXT("apply");
    const bool Preview = Boolean(Request, TEXT("dry_run"), true);
    if (Apply)
    {
        Require(String(Request, TEXT("expected_revision")) == Before, TEXT("Revision conflict"));
        Response->SetBoolField(TEXT("dry_run"), Preview);
    }
    IUAssetAgentRig* Rig = FModuleManager::LoadModulePtr<IUAssetAgentRig>(TEXT("UAssetAgentRig"));
    Require(Rig != nullptr, TEXT("Control Rig editing module could not load; enable the ControlRig plugin"));
    FString Error;
    Require(Rig->Run(Blueprint, *Request, *Response, Error), Error);
    if (!Apply || Preview) { return; }
    IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
    MaintenanceFile(Registry, Package);
    Require(Revision(Filename) == Before, TEXT("Control Rig changed during editing"));
    BackupMaintenance({{Package, Before}}, Response);
    FSavePackageArgs Save;
    Save.TopLevelFlags = RF_Public | RF_Standalone;
    Save.SaveFlags = SAVE_NoError;
    Response->SetBoolField(TEXT("save_attempted"), true);
    Require(UPackage::SavePackage(Blueprint->GetOutermost(), Blueprint, *Filename, Save), TEXT("Could not save Control Rig"));
    Response->SetBoolField(TEXT("saved"), true);
    Response->SetStringField(TEXT("revision"), Revision(Filename));
}
