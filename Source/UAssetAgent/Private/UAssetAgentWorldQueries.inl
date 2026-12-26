struct FMapFiles
{
    FString Package, MapFile, ExternalDirectory, Before;

    FMapFiles(const FJson& Request, const FJson& Response, bool Write)
    {
        Package = PackagePath(Request);
        MapFile = LevelFilename(Package);
        Require(IFileManager::Get().FileExists(*MapFile), TEXT("Map not found: ") + Package);
        ExternalDirectory = FPaths::ConvertRelativePathToFull(
            FPackageName::LongPackageNameToFilename(ULevel::GetExternalActorsPath(Package)));
        Before = LevelRevision(MapFile, ExternalDirectory);
        Response->SetStringField(TEXT("asset"), Package);
        Response->SetStringField(TEXT("revision"), Before);
        if (Write)
        {
            Require(String(Request, TEXT("expected_revision")) == Before, TEXT("Revision conflict"));
            Response->SetBoolField(TEXT("dry_run"), Boolean(Request, TEXT("dry_run"), true));
        }
    }
};

static UWorld::InitializationValues CollisionWorld()
{
    return UWorld::InitializationValues().RequiresHitProxies(false).ShouldSimulatePhysics(false).EnableTraceCollision(true)
        .CreateNavigation(false).CreateAISystem(false).AllowAudioPlayback(false);
}

static TArray<FVector> WorldPoints(const FJson& Request, const TCHAR* Key, int32 Size, int32 Limit)
{
    TArray<FVector> Points;
    for (const auto& Value : Array(Request, Key))
    {
        const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
        Require(Value->TryGetArray(Items) && Items->Num() == Size, FString::Printf(TEXT("%s requires lists of %d numbers"), Key, Size));
        FVector& Point = Points.Add_GetRef(FVector::ZeroVector);
        for (int32 I = 0; I < Size; ++I)
        { Require((*Items)[I]->TryGetNumber(Point[I]) && FMath::IsFinite(Point[I]), FString(Key) + TEXT(" requires finite numbers")); }
    }
    Require(Points.Num() <= Limit, FString::Printf(TEXT("At most %d %s are allowed"), Limit, Key));
    return Points;
}

static FJson DescribeHit(const FHitResult& Hit)
{
    FJson Item = MakeShared<FJsonObject>();
    Item->SetNumberField(TEXT("z"), Hit.ImpactPoint.Z);
    Item->SetArrayField(TEXT("normal"), LevelVector(Hit.ImpactNormal.X, Hit.ImpactNormal.Y, Hit.ImpactNormal.Z));
    if (const AActor* Actor = Hit.GetActor())
    {
        Item->SetStringField(TEXT("actor"), Actor->GetName());
        Item->SetStringField(TEXT("label"), Actor->GetActorLabel());
        Item->SetStringField(TEXT("class"), Actor->GetClass()->GetPathName());
    }
    if (const UPrimitiveComponent* Component = Hit.GetComponent()) { Item->SetStringField(TEXT("component"), Component->GetName()); }
    return Item;
}

static void GroundAction(const FJson& Request, const FJson& Response)
{
    const FMapFiles Map(Request, Response, false);
    const TArray<FVector> Points = WorldPoints(Request, TEXT("points"), 2, 10000);
    Require(!Points.IsEmpty(), TEXT("Supply 1 to 10000 points as [x, y]"));
    const bool LandscapeOnly = Boolean(Request, TEXT("landscape_only"));
    double Top = 500000, Bottom = -500000;
    Request->TryGetNumberField(TEXT("top"), Top);
    Request->TryGetNumberField(TEXT("bottom"), Bottom);
    Require(FMath::IsFinite(Top) && FMath::IsFinite(Bottom) && Top > Bottom, TEXT("top must be above bottom"));
    FLevelScope Scope(Map.Package, CollisionWorld());
    FStaticMeshCompilingManager::Get().FinishAllCompilation();
    TArray<TSharedPtr<FJsonValue>> Items;
    int32 Found = 0;
    for (const FVector& Point : Points)
    {
        const FVector Start(Point.X, Point.Y, Top), End(Point.X, Point.Y, Bottom);
        FJson Item = MakeShared<FJsonObject>();
        Item->SetNumberField(TEXT("x"), Point.X);
        Item->SetNumberField(TEXT("y"), Point.Y);
        const FCollisionQueryParams Query(SCENE_QUERY_STAT(UAssetAgentGround), true);
        FHitResult Hit;
        bool Any = false;
        if (!LandscapeOnly)
        {
            Any = Scope.World->LineTraceSingleByChannel(Hit, Start, End, ECC_Visibility, Query);
            Item->SetField(TEXT("hit"), Any ? JsonValue(DescribeHit(Hit)) : MakeShared<FJsonValueNull>());
        }
        // Report the landscape separately, so props above the ground never hide it.
        TArray<FHitResult> Hits;
        Scope.World->LineTraceMultiByObjectType(Hits, Start, End, FCollisionObjectQueryParams(FCollisionObjectQueryParams::AllStaticObjects), Query);
        const FHitResult* Ground = Hits.FindByPredicate([](const FHitResult& Entry) { return Cast<ALandscapeProxy>(Entry.GetActor()) != nullptr; });
        Item->SetField(TEXT("landscape"), Ground ? JsonValue(DescribeHit(*Ground)) : MakeShared<FJsonValueNull>());
        Found += Any || Ground;
        Items.Add(JsonValue(Item));
    }
    Response->SetArrayField(TEXT("points"), Items);
    Response->SetNumberField(TEXT("points_with_ground"), Found);
}

static void StartNavigation(FLevelScope& Scope)
{
    // Collision needs finished meshes. Textures and shaders do not matter here.
    FStaticMeshCompilingManager::Get().FinishAllCompilation();
    // Create the system after every component is registered. It then gathers all volumes without editor ticks.
    FNavigationSystem::AddNavigationSystemToWorld(*Scope.World, FNavigationSystemRunMode::EditorMode);
    Require(FNavigationSystem::GetCurrent<UNavigationSystemV1>(Scope.World) != nullptr, TEXT("This map has no navigation system"));
}

static void DescribeNavigation(const FLevelScope& Scope, const FJson& Response)
{
    TArray<TSharedPtr<FJsonValue>> Data, Volumes;
    TArray<FString> Warnings;
    for (TActorIterator<ANavigationData> It(Scope.World); It; ++It)
    {
        if (!IsValid(*It)) { continue; }
        FJson Item = MakeShared<FJsonObject>();
        Item->SetStringField(TEXT("name"), It->GetName());
        Item->SetStringField(TEXT("class"), It->GetClass()->GetPathName());
        Item->SetStringField(TEXT("agent"), It->GetConfig().Name.ToString());
        Item->SetNumberField(TEXT("agent_radius"), It->GetConfig().AgentRadius);
        Item->SetNumberField(TEXT("agent_height"), It->GetConfig().AgentHeight);
        if (const auto* Mesh = Cast<ARecastNavMesh>(*It)) { Item->SetNumberField(TEXT("tiles"), Mesh->GetNavMeshTilesCount()); }
        Data.Add(JsonValue(Item));
    }
    for (TActorIterator<ANavMeshBoundsVolume> It(Scope.World); It; ++It)
    {
        FJson Item = MakeShared<FJsonObject>();
        Item->SetStringField(TEXT("name"), It->GetName());
        DescribeVolume(*It, Item);
        if (!HasVolumeShape(*It)) { Warnings.Add(MissingShape(*It)); }
        Volumes.Add(JsonValue(Item));
    }
    if (Volumes.IsEmpty()) { Warnings.Add(TEXT("The map has no NavMeshBoundsVolume")); }
    Response->SetArrayField(TEXT("navigation_data"), Data);
    Response->SetArrayField(TEXT("volumes"), Volumes);
    Response->SetArrayField(TEXT("warnings"), LevelStrings(Warnings));
}

// Returns false when a tested point or path has no navigation.
static bool TestNavigation(const FLevelScope& Scope, const FJson& Request, const FJson& Response)
{
    auto* System = FNavigationSystem::GetCurrent<UNavigationSystemV1>(Scope.World);
    const TArray<FVector> Points = WorldPoints(Request, TEXT("points"), 3, 10000);
    const auto Paths = Array(Request, TEXT("paths"));
    Require(Paths.Num() <= 1000, TEXT("At most 1000 paths are allowed"));
    const FVector Extent = LevelVector(Request, TEXT("extent"), FVector(150, 150, 300));
    Require(Extent.GetMin() > 0, TEXT("extent must be positive"));
    const FString Agent = String(Request, TEXT("agent"), FString(), false);
    const ANavigationData* Data = nullptr;
    for (TActorIterator<ANavigationData> It(Scope.World); It && !Data; ++It)
    { if (IsValid(*It) && (Agent.IsEmpty() ? *It == System->GetDefaultNavDataInstance() : It->GetConfig().Name == FName(*Agent))) { Data = *It; } }
    Require(Data || Agent.IsEmpty(), TEXT("No navigation data for agent ") + Agent);
    auto Project = [&](const FVector& Point, FVector& Out)
    {
        FNavLocation Location;
        const bool Found = Data && System->ProjectPointToNavigation(Point, Location, Extent, Data);
        Out = Location.Location;
        return Found;
    };
    int32 Missing = 0;
    TArray<TSharedPtr<FJsonValue>> PointItems, PathItems;
    for (const FVector& Point : Points)
    {
        FVector On;
        const bool Found = Project(Point, On);
        FJson Item = MakeShared<FJsonObject>();
        Item->SetArrayField(TEXT("point"), LevelVector(Point.X, Point.Y, Point.Z));
        Item->SetBoolField(TEXT("navigable"), Found);
        if (Found) { Item->SetArrayField(TEXT("location"), LevelVector(On.X, On.Y, On.Z)); }
        Missing += !Found;
        PointItems.Add(JsonValue(Item));
    }
    int32 Unreachable = 0;
    for (const auto& Value : Paths)
    {
        const FJson Path = AsObject(Value);
        Require(Path->HasField(TEXT("start")) && Path->HasField(TEXT("end")), TEXT("Paths require start and end"));
        FVector Start, End;
        const bool HasStart = Project(LevelVector(Path, TEXT("start"), FVector::ZeroVector), Start);
        const bool HasEnd = Project(LevelVector(Path, TEXT("end"), FVector::ZeroVector), End);
        FJson Item = MakeShared<FJsonObject>();
        Item->SetBoolField(TEXT("start_navigable"), HasStart);
        Item->SetBoolField(TEXT("end_navigable"), HasEnd);
        bool Reachable = false;
        if (HasStart && HasEnd)
        {
            const FPathFindingResult Result = System->FindPathSync(FPathFindingQuery(nullptr, *Data, Start, End));
            const bool Found = Result.IsSuccessful() && Result.Path.IsValid();
            Reachable = Found && !Result.Path->IsPartial();
            Item->SetBoolField(TEXT("partial"), Found && Result.Path->IsPartial());
            if (Found)
            {
                Item->SetNumberField(TEXT("length_cm"), Result.Path->GetLength());
                Item->SetNumberField(TEXT("path_points"), Result.Path->GetPathPoints().Num());
            }
        }
        Item->SetBoolField(TEXT("reachable"), Reachable);
        Unreachable += !Reachable;
        PathItems.Add(JsonValue(Item));
    }
    Response->SetArrayField(TEXT("points"), PointItems);
    Response->SetArrayField(TEXT("paths"), PathItems);
    Response->SetNumberField(TEXT("points_without_navigation"), Missing);
    Response->SetNumberField(TEXT("unreachable_paths"), Unreachable);
    return !Missing && !Unreachable;
}

static void NavigationAction(const FJson& Request, const FJson& Response, bool Build)
{
    const FMapFiles Map(Request, Response, Build);
    FLevelScope Scope(Map.Package, CollisionWorld());
    Require(!Build || !Scope.Partition, TEXT("World Partition maps need Unreal's navigation data builder"));
    StartNavigation(Scope);
    if (!Build)
    {
        TestNavigation(Scope, Request, Response);
        DescribeNavigation(Scope, Response);
        return;
    }
    TMap<UPackage*, UObject*> Changes;
    TSet<UPackage*> Deletions;
    TSet<UPackage*> Old;
    for (TActorIterator<ANavigationData> It(Scope.World); It; ++It) { if (It->GetExternalPackage()) { Old.Add(It->GetExternalPackage()); } }
    const double Started = FPlatformTime::Seconds();
    FNavigationSystem::Build(*Scope.World);
    auto* System = FNavigationSystem::GetCurrent<UNavigationSystemV1>(Scope.World);
    Require(!System->IsNavigationBuildInProgress() && System->GetNumRemainingBuildTasks() == 0, TEXT("The navigation build did not finish"));
    Response->SetNumberField(TEXT("build_seconds"), FPlatformTime::Seconds() - Started);
    DescribeNavigation(Scope, Response);
    int32 Tiles = 0;
    Changes.Add(Scope.World->GetPackage(), Scope.World);
    for (TActorIterator<ANavigationData> It(Scope.World); It; ++It)
    {
        if (!IsValid(*It)) { continue; }
        if (const auto* Mesh = Cast<ARecastNavMesh>(*It)) { Tiles += Mesh->GetNavMeshTilesCount(); }
        if (UPackage* External = It->GetExternalPackage()) { Changes.Add(External, *It); Old.Remove(External); }
    }
    for (UPackage* Package : Old) { Changes.Add(Package, nullptr); Deletions.Add(Package); }
    Require(Tiles > 0, TEXT("The build produced no navigation. Check the volume warnings"));
    const bool Passed = TestNavigation(Scope, Request, Response);
    Require(Passed || !Boolean(Request, TEXT("require_navigation")), TEXT("Some tested places have no navigation. Nothing saved"));
    if (!Boolean(Request, TEXT("dry_run"), true))
    { SaveLevelChanges(Map.MapFile, Map.ExternalDirectory, Map.Before, Changes, Deletions, Scope.World, Response); }
}
