static bool IsControlRigBlueprint(const UBlueprint* Blueprint)
{
    return Blueprint->GetClass()->GetPathName() == TEXT("/Script/ControlRigDeveloper.ControlRigBlueprint");
}

static void RunControlRig(UBlueprint* Blueprint, const FJson& Request, const FJson& Response)
{
    IUAssetAgentRig* Rig = FModuleManager::LoadModulePtr<IUAssetAgentRig>(TEXT("UAssetAgentRig"));
    Require(Rig != nullptr, TEXT("Control Rig editing module could not load; enable the ControlRig plugin"));
    FString Error;
    Require(Rig->Run(Blueprint, *Request, *Response, Error), Error);
}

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
    RunControlRig(Blueprint, Request, Response);
    if (!Apply || Preview) { return; }
    IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
    MaintenanceFile(Registry, Package);
    Require(Revision(Filename) == Before, TEXT("Control Rig changed during editing"));
    IFileManager& Files = IFileManager::Get();
    const FString Scratch = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Staging") / Guid(FGuid::NewGuid()));
    Require(Files.MakeDirectory(*Scratch, true), TEXT("Could not create rig staging folder"));
    ON_SCOPE_EXIT { Files.DeleteDirectory(*Scratch, false, true); };
    const FString Staged = Scratch / FPaths::GetCleanFilename(Filename);
    FSavePackageArgs Save;
    Save.TopLevelFlags = RF_Public | RF_Standalone;
    Save.SaveFlags = SAVE_NoError;
    Require(UPackage::SavePackage(Blueprint->GetOutermost(), Blueprint, *Staged, Save), TEXT("Could not stage Control Rig"));
    TArray<FString> Parts;
    Files.FindFiles(Parts, *(Scratch / TEXT("*")), true, false);
    Require(Parts.Num() == 1, TEXT("Control Rig requires multiple backing files"));
    if (!WorkerStage.IsEmpty())
    {
        Require(Files.MakeDirectory(*WorkerStage, true) &&
            Files.Copy(*(WorkerStage / FPaths::GetCleanFilename(Filename)), *Staged, false) == COPY_OK, TEXT("Cannot stage rig"));
        Response->SetStringField(TEXT("staged_revision"), Revision(Staged));
        return;
    }
    BackupMaintenance({{Package, Before}}, Response);
    Require(Revision(Filename) == Before, TEXT("Control Rig changed before publication"));
    ResetLoaders(Blueprint->GetOutermost());
    Response->SetBoolField(TEXT("save_attempted"), true);
    if (!Files.Move(*Filename, *Staged, true))
    {
        const FString Backup = String(Object(Response, TEXT("backups")), *Package);
        Response->SetBoolField(TEXT("rollback_failed"), Files.Copy(*Filename, *Backup, true) != COPY_OK);
        Require(false, TEXT("Could not publish Control Rig; inspect backup and rollback status"));
    }
    Response->SetBoolField(TEXT("saved"), true);
    Response->SetStringField(TEXT("revision"), Revision(Filename));
}
