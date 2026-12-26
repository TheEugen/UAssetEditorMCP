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
