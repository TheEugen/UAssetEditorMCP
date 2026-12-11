static FJson DescribeDiffBlueprint(UBlueprint* BP)
{
    FJson Request = MakeShared<FJsonObject>();
    FJson Snapshot = DescribeBlueprint(BP, Request);
    if (IsControlRigBlueprint(BP))
    {
        // Read the loaded model directly, including backups on temporary mounts.
        Request->SetStringField(TEXT("action"), TEXT("inspect"));
        FJson Response = MakeShared<FJsonObject>();
        RunControlRig(BP, Request, Response);
        const FJson Rig = Object(Response, TEXT("blueprint"));
        Snapshot->SetStringField(TEXT("kind"), String(Rig, TEXT("kind")));
        Snapshot->SetArrayField(TEXT("rig_graphs"), Array(Rig, TEXT("rig_graphs"), true));
        Snapshot->SetArrayField(TEXT("hierarchy"), Array(Rig, TEXT("hierarchy"), true));
    }
    return Snapshot;
}

static FJson DiffSnapshot(const FString& Source, FString& Package)
{
    UBlueprint* BP = nullptr;
    if (!Source.EndsWith(TEXT(".uasset"), ESearchCase::IgnoreCase))
    {
        FJson Path = MakeShared<FJsonObject>();
        Path->SetStringField(TEXT("asset"), Source);
        Package = PackagePath(Path);
        BP = Cast<UBlueprint>(LoadExactAsset(Package));
    }
    else
    {
        FString Filename = FPaths::ConvertRelativePathToFull(Source);
        FPaths::NormalizeFilename(Filename);
        FPaths::CollapseRelativeDirectories(Filename);
        const FString Backups = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Backups"));
        Require(FPaths::IsUnderDirectory(Filename, Backups) && FPaths::GetExtension(Filename) == TEXT("uasset"),
            TEXT("Expected a project content package or a .uasset in this project's MCP backup directory"));
        TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*Filename));
        Require(Reader.IsValid(), TEXT("Cannot read backup"));
        FPackageFileSummary Summary;
        *Reader << Summary;
        Require(!Reader->IsError() && FPackageName::IsValidLongPackageName(Summary.PackageName),
            TEXT("Invalid Blueprint backup header"));
        Reader.Reset();
        const FString Mount = TEXT("/Temp/UAssetAgentDiff_") + Guid(FGuid::NewGuid()) + TEXT("/");
        const FString Directory = FPaths::GetPath(Filename) + TEXT("/");
        FPackageName::RegisterMountPoint(Mount, Directory);
        ON_SCOPE_EXIT { FPackageName::UnRegisterMountPoint(Mount, Directory); };
        const FString TempName = Mount + FPaths::GetBaseFilename(Filename);
        UPackage* Loaded = DiffUtils::LoadPackageForDiff(FPackagePath::FromPackageNameChecked(TempName),
            FPackagePath::FromPackageNameChecked(Summary.PackageName));
        Require(Loaded != nullptr, TEXT("Cannot load Blueprint backup"));
        BP = FindObject<UBlueprint>(Loaded, *FPackageName::GetLongPackageAssetName(Summary.PackageName));
        Package = TempName;
        Require(BP && BP->GetOutermost() == Loaded, TEXT("Backup does not contain its Blueprint"));
        return DescribeDiffBlueprint(BP);
    }
    Require(BP && BP->GetOutermost()->GetName() == Package, TEXT("Expected a Blueprint package"));
    return DescribeDiffBlueprint(BP);
}

static void DiffInputAction(const FJson& Request, const FJson& Response)
{
    for (const TCHAR* Key : {TEXT("a"), TEXT("b")})
    {
        FString Package;
        FJson Snapshot = DiffSnapshot(String(Request, Key), Package);
        Response->SetObjectField(Key, Snapshot);
    }
}
