static void DuplicateAssetAction(const FJson& Request, const FJson& Response)
{
    const FString From = ScopedReferencePath(Request, TEXT("from"), false);
    const FString To = ScopedReferencePath(Request, TEXT("to"), false);
    const bool Preview = Boolean(Request, TEXT("dry_run"), true);
    Require(!From.Equals(To, ESearchCase::IgnoreCase), TEXT("Choose a new destination package"));
    const FString SourceFile = AssetFilename(From);
    const FString Destination = AssetFilename(To);
    IFileManager& Files = IFileManager::Get();
    auto CheckDestination = [&]()
    {
        TArray<FString> Existing;
        Files.FindFiles(Existing, *FPaths::ChangeExtension(Destination, TEXT("*")), true, false);
        Require(Existing.IsEmpty(), TEXT("Destination already exists: ") + To);
    };
    CheckDestination();
    Require(!FPackageName::DoesPackageExist(To), TEXT("Destination package already exists"));
    const FString Before = Revision(SourceFile);
    Response->SetStringField(TEXT("source_revision"), Before);
    Response->SetBoolField(TEXT("dry_run"), Preview);
    if (!Preview || Request->HasField(TEXT("expected_revision")))
    { Require(String(Request, TEXT("expected_revision")) == Before, TEXT("Source revision conflict")); }
    TArray<FString> Parts;
    Files.FindFiles(Parts, *FPaths::ChangeExtension(SourceFile, TEXT("*")), true, false);
    Require(Parts.Num() == 1, TEXT("Split source packages are unsupported"));
    UObject* Source = LoadExactAsset(From);
    Require(Source->IsAsset() && !Source->IsA<UWorld>() && !Source->IsA<UObjectRedirector>(), TEXT("Expected a standalone source asset"));
    ObjectTools::FPackageGroupName Target;
    Target.PackageName = To;
    Target.ObjectName = FPackageName::GetLongPackageAssetName(To);
    TSet<UPackage*> Refused;
    UObject* Copy = ObjectTools::DuplicateSingleObject(Source, Target, Refused, false);
    Require(Copy && Copy->GetOutermost()->GetName() == To, TEXT("Unreal could not duplicate this asset"));
    if (UBlueprint* BP = Cast<UBlueprint>(Copy))
    { Require(Compile(BP, Response), TEXT("Duplicate Blueprint failed to compile")); }

    const FString Scratch = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent") / Guid(FGuid::NewGuid()));
    const FString Staged = Scratch / FPaths::GetCleanFilename(Destination);
    Require(Files.MakeDirectory(*Scratch, true), TEXT("Could not create scratch directory"));
    ON_SCOPE_EXIT { Files.DeleteDirectory(*Scratch, false, true); };
    FSavePackageArgs Save;
    Save.TopLevelFlags = RF_Public | RF_Standalone;
    Save.SaveFlags = SAVE_NoError;
    Require(UPackage::SavePackage(Copy->GetOutermost(), Copy, *Staged, Save), TEXT("Failed to serialize duplicate"));
    Parts.Reset();
    Files.FindFiles(Parts, *(Scratch / TEXT("*")), true, false);
    Require(Parts.Num() == 1, TEXT("Duplicate requires more than one file"));
    IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
    IAssetRegistry::FLoadPackageRegistryData Data(true);
    {
        TUniquePtr<FArchive> Reader(Files.CreateFileReader(*Staged));
        Require(Reader.IsValid(), TEXT("Could not read staged duplicate"));
        FMovePackageReader Named(*Reader, Destination);
        Registry.LoadPackageRegistryData(Named, Data);
    }
    Require(!Data.Data.IsEmpty() && !Data.DataDependencies.Contains(FName(*From)), TEXT("Duplicate retains a reference to the source package or failed verification"));
    TSet<FName> Shared;
    for (FName Name : Data.DataDependencies)
    {
        const FString Dependency = Name.ToString();
        if (Dependency != To && !Dependency.StartsWith(TEXT("/Script/"))) { Shared.Add(Name); }
    }
    Response->SetArrayField(TEXT("shared_dependencies"), SortedPackageNames(Shared));
    Response->SetStringField(TEXT("asset"), To);
    Require(Revision(SourceFile) == Before, TEXT("Source changed during duplication"));
    if (Preview) { return; }
    CheckDestination();
    Require(Files.MakeDirectory(*FPaths::GetPath(Destination), true), TEXT("Could not create destination folder"));
    if (!WorkerStage.IsEmpty())
    {
        Response->SetStringField(TEXT("revision"), StageWrite(Response, To, Destination, FString(), Staged));
        return;
    }
    Response->SetBoolField(TEXT("save_attempted"), true);
    Require(Files.Move(*Destination, *Staged, false), TEXT("Could not publish duplicate"));
    Response->SetBoolField(TEXT("saved"), true);
    Response->SetStringField(TEXT("revision"), Revision(Destination));
}
