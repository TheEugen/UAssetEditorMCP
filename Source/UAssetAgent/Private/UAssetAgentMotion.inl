// Only the installed adapter is executable. Request values travel as JSON,
// never as Python expressions or extra command-line arguments.
static void MotionAction(const FJson& Request, const FJson& Response, const FString& Directory)
{
    const FString Action = String(Request, TEXT("action"));
    const bool Create = Action == TEXT("animation_create_sequence") || Action == TEXT("animation_bake_control_rig") ||
        Action == TEXT("animation_derive_sequence") || Action == TEXT("animation_ik_create") || Action == TEXT("sequence_create");
    const bool Draft = Action == TEXT("animation_draft_worker");
    const bool Edit = Draft || Action == TEXT("animation_ik_apply") || Action == TEXT("animation_set_bone_keys") || Action == TEXT("sequence_apply");
    const FString Package = (Create || Edit) ? PackagePath(Request) : FString();
    const FString File = Package.IsEmpty() ? FString() : AssetFilename(Package);
    IFileManager& Files = IFileManager::Get();
    FString Before;
    if (Create)
    {
        Require(!FPackageName::DoesPackageExist(Package) && !Files.FileExists(*File) &&
            !Files.FileExists(*FPaths::ChangeExtension(File, TEXT("umap"))), TEXT("Target already exists"));
    }
    if (Edit)
    {
        Before = Revision(File);
        Require(Before == String(Request, TEXT("expected_revision")), TEXT("Revision conflict"));
        Response->SetStringField(TEXT("revision"), Before);
        if (Draft)
        {
            // A long-lived worker must not block other editors from replacing the source file on Win64.
            UObject* Source = LoadExactAsset(Package);
            Require(Source && Source->IsA<UAnimSequence>(), TEXT("Draft requires a saved animation sequence"));
            Source->GetOutermost()->FullyLoad();
            ResetLoaders(Source->GetOutermost());
            Require(Revision(File) == Before, TEXT("Revision conflict during draft load"));
        }
    }
    IPythonScriptPlugin* Python = IPythonScriptPlugin::Get();
    Require(Python && Python->IsPythonAvailable(), TEXT("Enable the Unreal PythonScriptPlugin for animation tools"));
    const FString Script = FPaths::ConvertRelativePathToFull(IPluginManager::Get().FindPlugin(TEXT("UAssetAgent"))->GetBaseDir()
        / TEXT("Resources/motion.py"));
    Require(Files.FileExists(*Script), TEXT("Missing UAssetAgent/Resources/motion.py"));
    FPythonCommandEx Command;
    Command.Command = FString::Printf(TEXT("\"%s\" \"%s\""), *Script, *Directory);
    const bool Ran = Python->ExecPythonCommandEx(Command);
    Require(Ran, TEXT("Motion adapter failed: ") + Command.CommandResult);
    FJson Result;
    FString Text;
    Require(FFileHelper::LoadFileToString(Text, *(Directory / TEXT("motion.json"))) &&
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Result) && Result, TEXT("No motion result"));
    if (Result->HasField(TEXT("error"))) { throw FFailure{String(Result, TEXT("error"))}; }
    if (Action == TEXT("animation_capture_frames") && Result->HasField(TEXT("mesh")))
    { CaptureMotionMesh(Result, Directory, Cast<UAnimSequence>(LoadExactAsset(String(Request, TEXT("asset"))))); }
    Response->SetObjectField(TEXT("result"), Result);
    if (!Create && !Edit)
    {
        if (IsProjectContentPath(String(Request, TEXT("asset"))))
        { Response->SetStringField(TEXT("revision"), Revision(AssetFilename(String(Request, TEXT("asset"))))); }
        return;
    }
    const bool Preview = Draft || Boolean(Request, TEXT("dry_run"), true);
    Response->SetBoolField(TEXT("dry_run"), Preview);
    if (Preview) { return; }
    UPackage* Target = FindPackage(nullptr, *Package);
    UObject* Asset = Target ? FindPackageAsset(Target) : nullptr;
    Require(Asset && Asset->GetOutermost() == Target && Asset->GetName() == FPackageName::GetLongPackageAssetName(Package),
        TEXT("Motion output missing"));
    Require(Create ? !Files.FileExists(*File) : Revision(File) == Before && !Files.IsReadOnly(*File), TEXT("Target changed"));
    if (!WorkerStage.IsEmpty())
    { Response->SetStringField(TEXT("revision"), StageWrite(Response, Package, File, Before, FString(), Target, Asset)); return; }
    if (Edit) { BackupMaintenance({{Package, Before}}, Response); }
    const FString Temp = Directory / FPaths::GetCleanFilename(File);
    FSavePackageArgs Save;
    Save.TopLevelFlags = RF_Public | RF_Standalone;
    Save.SaveFlags = SAVE_NoError;
    Require(UPackage::SavePackage(Target, Asset, *Temp, Save), TEXT("Could not serialize motion asset"));
    TArray<FString> Parts;
    Files.FindFiles(Parts, *FPaths::ChangeExtension(Temp, TEXT("*")), true, false);
    Require(Parts.Num() == 1 && Files.MakeDirectory(*FPaths::GetPath(File), true), TEXT("Unsupported motion package"));
    ResetLoaders(Target);
    Require(Create ? !Files.FileExists(*File) : Revision(File) == Before, TEXT("Target changed during serialization"));
    Response->SetBoolField(TEXT("save_attempted"), true);
#if PLATFORM_WINDOWS
    Require(MoveFileExW(*Temp, *File, Create ? 0 : MOVEFILE_REPLACE_EXISTING) != 0, TEXT("Cannot publish motion asset"));
#else
    Require(Files.Move(*File, *Temp, Edit), TEXT("Cannot publish motion asset"));
#endif
    Response->SetBoolField(TEXT("saved"), true);
    Response->SetStringField(TEXT("revision"), Revision(File));
}
