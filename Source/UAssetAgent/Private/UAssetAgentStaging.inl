// A commandlet handles exactly one request. A live worker may only serialize
// into its own run directory. The editor derives destinations from package names.
static FString WorkerStage;

static FString StageWrite(const FJson& Response, const FString& Name, const FString& File,
    const FString& Before, const FString& Source = FString(), UPackage* Package = nullptr,
    UObject* Asset = nullptr, EObjectFlags Flags = RF_Public | RF_Standalone)
{
    Require(!WorkerStage.IsEmpty() && IsProjectContentPath(Name, false), TEXT("Invalid live stage"));
    const bool Map = File.EndsWith(TEXT(".umap"));
    const FString Output = WorkerStage / (Name.Mid(1) + (Map ? TEXT(".umap") : TEXT(".uasset")));
    IFileManager& Files = IFileManager::Get();
    FString After;
    if (Package || !Source.IsEmpty())
    {
        Require(Files.MakeDirectory(*FPaths::GetPath(Output), true), TEXT("Cannot create live staging directory"));
        if (Package)
        {
            FSavePackageArgs Save;
            Save.TopLevelFlags = Flags;
            Save.SaveFlags = SAVE_NoError;
            Require(UPackage::SavePackage(Package, Asset, *Output, Save), TEXT("Failed to stage ") + Name);
        }
        else { Require(Files.Copy(*Output, *Source, false) == COPY_OK, TEXT("Cannot stage ") + Name); }
        TArray<FString> Parts;
        Files.FindFiles(Parts, *FPaths::ChangeExtension(Output, TEXT("*")), true, false);
        Require(Parts.Num() == 1, TEXT("Split packages cannot be published live"));
        After = Revision(Output);
    }
    else { Require(!Before.IsEmpty(), TEXT("Cannot remove missing package")); }
    FJson Item = MakeShared<FJsonObject>();
    Item->SetBoolField(TEXT("map"), Map);
    Item->SetStringField(TEXT("before"), Before);
    Item->SetStringField(TEXT("after"), After);
    if (!Response->HasField(TEXT("staged"))) { Response->SetObjectField(TEXT("staged"), MakeShared<FJsonObject>()); }
    Object(Response, TEXT("staged"))->SetObjectField(Name, Item);
    return After;
}
