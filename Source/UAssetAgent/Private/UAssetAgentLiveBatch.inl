// Called only by the live ticker. All staged output must belong to one
// completed worker response. Never accept destination filenames from the client.
static FJson ReadRunJson(const FString& Path)
{
    FString Text;
    FJson Value;
    Require(FFileHelper::LoadFileToString(Text, *Path) &&
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Value) && Value, TEXT("Invalid live worker output"));
    return Value;
}

static void PublishLiveBatch(const FJson& Request, const FJson& Response)
{
    FGuid Stage;
    Require(FGuid::ParseExact(String(Request, TEXT("stage")), EGuidFormats::Digits, Stage), TEXT("Invalid live stage"));
    const FString Run = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Runs") /
        Stage.ToString(EGuidFormats::Digits).ToLower());
    const FJson Input = ReadRunJson(Run / TEXT("request.json"));
    const FJson Result = ReadRunJson(Run / TEXT("response.json"));
    const FString Action = String(Input, TEXT("action"));
    Require(Action.StartsWith(TEXT("stage_")) && !Boolean(Input, TEXT("dry_run"), true) &&
        Boolean(Result, TEXT("ok")) && !Boolean(Result, TEXT("saved")) && !Boolean(Result, TEXT("dry_run")) &&
        Result->GetNumberField(TEXT("protocol_version")) == ProtocolVersion, TEXT("Worker did not finish staging"));
    const FJson Plan = Object(Result, TEXT("staged"));
    Require(!Plan->Values.IsEmpty(), TEXT("Empty publication plan"));
    IFileManager& Files = IFileManager::Get();
    IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
    struct FChange
    {
        FString Name, File, Source, Before, After, Backup;
    };
    TArray<FChange> Changes;
    TArray<FString> Refresh;
    TArray<UPackage*> Reload;
    TArray<FString> Removed;
    TSet<FName> Names;
    const FString Root = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Backups") /
        FGuid::NewGuid().ToString(EGuidFormats::Digits));
    FJson Backups = MakeShared<FJsonObject>();
    Response->SetObjectField(TEXT("backups"), Backups);
    auto CheckClean = [](const FString& Name)
    {
        UPackage* P = FindPackage(nullptr, *Name);
        Require(!P || !P->IsDirty(), TEXT("Unsaved editor changes in ") + Name);
        return P;
    };
    UWorld* World = GEditor->GetEditorWorldContext().World();
    const FString Active = World ? World->GetPackage()->GetName() : FString();
    const FString External = Active.IsEmpty() ? FString() : ULevel::GetExternalActorsPath(Active) + TEXT("/");
    bool Reopen = false;
    FString Map, Actors;
    if (Action == TEXT("stage_level_apply") || Action == TEXT("stage_navigation_build") || Action == TEXT("stage_landscape_import"))
    {
        Map = PackagePath(Input);
        Actors = FPaths::ConvertRelativePathToFull(FPackageName::LongPackageNameToFilename(ULevel::GetExternalActorsPath(Map)));
        Reopen = Active == Map;
        if (UPackage* Loaded = CheckClean(Map)) { if (!Reopen) { Reload.AddUnique(Loaded); } }
        for (TObjectIterator<UPackage> It; It; ++It)
        {
            if (It->IsDirty() && It->GetName().StartsWith(ULevel::GetExternalActorsPath(Map) + TEXT("/")))
            { throw FFailure{TEXT("Unsaved external actors in ") + Map}; }
        }
    }
    for (const auto& Pair : Plan->Values)
    {
        const FString Name = Pair.Key;
        Require(IsProjectContentPath(Name) && !Names.Contains(FName(*Name)), TEXT("Invalid or duplicate live target"));
        Names.Add(FName(*Name));
        const FJson Item = Object(Plan, *Name);
        const bool IsMap = Boolean(Item, TEXT("map"));
        const FString File = IsMap ? LevelFilename(Name) : AssetFilename(Name);
        const FString Relative = Name.Mid(1) + FPaths::GetExtension(File, true);
        const FString Before = String(Item, TEXT("before"), FString(), false);
        const FString After = String(Item, TEXT("after"), FString(), false);
        const FString Source = Run / TEXT("Staged") / Relative;
        const bool InWorld = World && (Name == Active || Name.StartsWith(External));
        Reopen |= InWorld;
        UPackage* Loaded = CheckClean(Name);
        Require(!Files.FileExists(*FPaths::ChangeExtension(File, IsMap ? TEXT("uasset") : TEXT("umap"))) &&
            !Files.FileExists(*FPaths::ChangeExtension(File, TEXT("uexp"))) &&
            !Files.FileExists(*FPaths::ChangeExtension(File, TEXT("ubulk"))), TEXT("Conflicting or split target: ") + Name);
        if (Before.IsEmpty())
        { Require(!Loaded && !Files.FileExists(*File) && !After.IsEmpty(), TEXT("Target already exists: ") + Name); }
        else { Require(!Files.IsReadOnly(*File) && Revision(File) == Before, TEXT("Revision conflict or read-only: ") + Name); }
        if (!After.IsEmpty())
        {
            Require(Revision(Source) == After, TEXT("Staged content changed"));
            Refresh.Add(File);
            if (Loaded && !InWorld && (Actors.IsEmpty() || !FPaths::IsUnderDirectory(File, Actors))) { Reload.AddUnique(Loaded); }
        }
        else { Removed.Add(Name); }
        for (FName Ref : Referencers(Registry, FName(*Name)))
        {
            CheckClean(Ref.ToString());
            Require(!After.IsEmpty() || Plan->HasField(Ref.ToString()), TEXT("Unplanned referencer: ") + Ref.ToString());
        }
        Changes.Add({Name, File, Source, Before, After, Root / Relative});
    }
    if (Reopen)
    {
        CheckClean(Active);
        for (ULevel* Level : World->GetLevels())
        { if (Level) { CheckClean(Level->GetPackage()->GetName()); } }
        for (TObjectIterator<UPackage> It; It; ++It)
        { Require(!It->IsDirty() || !It->GetName().StartsWith(External), TEXT("Unsaved external actors in active level")); }
    }
    if (Input->HasField(TEXT("from")))
    {
        const FString From = String(Input, TEXT("from"));
        CheckClean(From);
        if (Action == TEXT("stage_duplicate_asset"))
        { Require(Revision(AssetFilename(From)) == String(Input, TEXT("expected_revision")), TEXT("Duplicate source changed")); }
    }
    if (Input->HasField(TEXT("expected_revisions")))
    {
        const FJson Expected = Object(Input, TEXT("expected_revisions"));
        for (const auto& Pair : Expected->Values)
        {
            Require(IsProjectContentPath(Pair.Key), TEXT("Invalid revision path"));
            CheckClean(Pair.Key);
            const FString File = AssetFilename(Pair.Key);
            Require(Revision(Files.FileExists(*File) ? File : LevelFilename(Pair.Key)) == String(Expected, *Pair.Key),
                TEXT("Revision conflict: ") + Pair.Key);
        }
    }
    if (!Map.IsEmpty())
    { Require(LevelRevision(LevelFilename(Map), Actors) == String(Input, TEXT("expected_revision")), TEXT("Level changed")); }
    for (const FChange& C : Changes)
    {
        Require(Files.MakeDirectory(*FPaths::GetPath(C.File), true), TEXT("Cannot create asset folder"));
        if (!C.Before.IsEmpty())
        {
            Require(Files.MakeDirectory(*FPaths::GetPath(C.Backup), true) && Files.Copy(*C.Backup, *C.File, false) == COPY_OK &&
                Revision(C.Backup) == C.Before, TEXT("Cannot verify backup: ") + C.Name);
            Backups->SetStringField(C.Name, C.Backup);
        }
    }
    RequireEditorIdle();
    for (const FChange& C : Changes)
    { if (UPackage* Loaded = CheckClean(C.Name)) { Loaded->FullyLoad(); ResetLoaders(Loaded); } }
    int32 Written = 0;
    try
    {
        for (const FChange& C : Changes)
        {
            CheckClean(C.Name);
            Require(C.Before.IsEmpty() ? !Files.FileExists(*C.File) : Revision(C.File) == C.Before,
                TEXT("Target changed during publication: ") + C.Name);
            Response->SetBoolField(TEXT("save_attempted"), true);
            Require(C.After.IsEmpty() ? Files.Delete(*C.File, true) :
                MoveFileExW(*C.Source, *C.File, C.Before.IsEmpty() ? 0 : MOVEFILE_REPLACE_EXISTING) != 0,
                TEXT("Cannot publish ") + C.Name);
            ++Written;
            Require(C.After.IsEmpty() || Revision(C.File) == C.After, TEXT("Publication verification failed"));
        }
    }
    catch (const FFailure&)
    {
        TArray<FString> Failed;
        while (Written)
        {
            const FChange& C = Changes[--Written];
            if (C.Before.IsEmpty() ? !Files.Delete(*C.File, true) : Files.Copy(*C.File, *C.Backup, true) != COPY_OK)
            { Failed.Add(C.Name); }
        }
        Response->SetArrayField(TEXT("rollback_failures"), LevelStrings(Failed));
        throw;
    }
    Response->SetBoolField(TEXT("saved"), true);
    Response->SetBoolField(TEXT("editor_reloaded"), false);
    if (!Map.IsEmpty()) { Response->SetStringField(TEXT("revision"), LevelRevision(LevelFilename(Map), Actors)); }
    if (Action == TEXT("stage_delete_asset")) { Response->SetBoolField(TEXT("deleted"), true); }
    Registry.ScanFilesSynchronous(Refresh, true);
    FText Error;
    if (Reload.Num())
    {
        const bool Ok = UPackageTools::ReloadPackages(Reload, Error, EReloadPackagesInteractionMode::AssumeNegative);
        Require(Ok && Error.IsEmpty(), TEXT("Saved. Editor reload incomplete, do not repeat. ") + Error.ToString());
        Response->SetBoolField(TEXT("editor_reloaded"), true);
        // Slate caches letters by font. Reloading an asset does not clear them.
        for (TObjectIterator<UFont> It; It; ++It) { It->CompositeFont.MakeDirty(); }
        if (FSlateApplication::IsInitialized()) { FSlateApplication::Get().GetRenderer()->FlushFontCache(TEXT("UAssetAgent publication")); }
    }
    if (Reopen)
    {
        // Newly saved maps may still carry PKG_InMemoryOnly. PackageTools
        // skips these, so explicitly reopen the clean active world from disk.
        Require(FEditorFileUtils::LoadMap(LevelFilename(Active), false, false),
            TEXT("Saved. Reopen the level manually before continuing: ") + Active);
        Response->SetBoolField(TEXT("editor_reloaded"), true);
    }
    for (const FString& Name : Removed)
    {
        if (UPackage* P = FindPackage(nullptr, *Name))
        {
            const bool Ok = UPackageTools::UnloadPackages({P}, Error, false);
            Require(Ok && Error.IsEmpty(), TEXT("Saved. Reopen editor to unload ") + Name + TEXT(" ") + Error.ToString());
        }
        Registry.ScanModifiedAssetFiles({AssetFilename(Name)});
    }
}
