struct FLandscapeHeights
{
    int32 X1 = 0, Y1 = 0, X2 = 0, Y2 = 0;
    TArray64<uint16> Values;

    int32 Width() const { return X2 - X1 + 1; }
    int32 Height() const { return Y2 - Y1 + 1; }

    // An empty layer reads the merged terrain.
    static FLandscapeHeights Read(ULandscapeInfo* Info, const FGuid& Layer = FGuid())
    {
        FLandscapeHeights Out;
        Require(Info->GetLandscapeExtent(Out.X1, Out.Y1, Out.X2, Out.Y2), TEXT("Landscape has no components"));
        Out.Values.Init(LandscapeDataAccess::MidValue, static_cast<int64>(Out.Width()) * Out.Height());
        FLandscapeEditDataInterface Edit(Info, Layer);
        Edit.GetHeightDataFast(Out.X1, Out.Y1, Out.X2, Out.Y2, Out.Values.GetData(), Out.Width());
        return Out;
    }
};

static double LandscapeZ(const ALandscape* Landscape, uint16 Value)
{ return Landscape->GetActorLocation().Z + LandscapeDataAccess::GetLocalHeight(Value) * Landscape->GetActorScale3D().Z; }

static void DescribeHeights(const ALandscape* Landscape, const TArray64<uint16>& Values, const FJson& Out)
{
    uint16 Low = MAX_uint16, High = 0;
    for (const uint16 Value : Values) { Low = FMath::Min(Low, Value); High = FMath::Max(High, Value); }
    Out->SetNumberField(TEXT("lowest_z"), LandscapeZ(Landscape, Low));
    Out->SetNumberField(TEXT("highest_z"), LandscapeZ(Landscape, High));
}

static void DescribeLandscape(ALandscape* Landscape, const FJson& Out)
{
    Out->SetStringField(TEXT("name"), Landscape->GetName());
    Out->SetStringField(TEXT("label"), Landscape->GetActorLabel());
    Out->SetStringField(TEXT("guid"), Guid(Landscape->GetActorGuid()));
    Out->SetObjectField(TEXT("transform"), DescribeLevelTransform(Landscape));
    Out->SetStringField(TEXT("material"), Landscape->GetLandscapeMaterial() ? Landscape->GetLandscapeMaterial()->GetPathName() : FString());
    Out->SetNumberField(TEXT("component_size_quads"), Landscape->ComponentSizeQuads);
    Out->SetNumberField(TEXT("sections_per_component"), Landscape->NumSubsections);
    ULandscapeInfo* Info = Landscape->GetLandscapeInfo();
    Require(Info != nullptr, TEXT("Landscape has no registered components: ") + Landscape->GetName());
    int32 Components = 0, Proxies = 0;
    Info->ForEachLandscapeProxy([&](ALandscapeProxy* Proxy) { ++Proxies; Components += Proxy->LandscapeComponents.Num(); return true; });
    Out->SetNumberField(TEXT("components"), Components);
    Out->SetNumberField(TEXT("proxies"), Proxies);
    const FLandscapeHeights Heights = FLandscapeHeights::Read(Info);
    Out->SetArrayField(TEXT("resolution"), {MakeShared<FJsonValueNumber>(Heights.Width()), MakeShared<FJsonValueNumber>(Heights.Height())});
    DescribeHeights(Landscape, Heights.Values, Out);
    TArray<TSharedPtr<FJsonValue>> Layers;
    const FLandscapeLayer* Splines = Landscape->GetLandscapeSplinesReservedLayer();
    for (int32 I = 0; Landscape->HasLayersContent() && I < Landscape->GetLayerCount(); ++I)
    {
        const FLandscapeLayer* Layer = Landscape->GetLayer(I);
        FJson Item = MakeShared<FJsonObject>();
        Item->SetStringField(TEXT("name"), Layer->Name.ToString());
        Item->SetBoolField(TEXT("locked"), Layer->bLocked);
        Item->SetBoolField(TEXT("visible"), Layer->bVisible);
        Item->SetNumberField(TEXT("height_alpha"), Layer->HeightmapAlpha);
        Item->SetNumberField(TEXT("weight_alpha"), Layer->WeightmapAlpha);
        Item->SetNumberField(TEXT("brushes"), Layer->Brushes.Num());
        Item->SetBoolField(TEXT("splines"), Splines && Splines->Guid == Layer->Guid);
        Layers.Add(JsonValue(Item));
    }
    Out->SetBoolField(TEXT("has_edit_layers"), Landscape->HasLayersContent());
    Out->SetArrayField(TEXT("edit_layers"), Layers);
    TArray<TSharedPtr<FJsonValue>> Paint;
    for (const FLandscapeInfoLayerSettings& Layer : Info->Layers)
    {
        FJson Item = MakeShared<FJsonObject>();
        Item->SetStringField(TEXT("name"), Layer.GetLayerName().ToString());
        Item->SetStringField(TEXT("layer_info"), Layer.LayerInfoObj ? Layer.LayerInfoObj->GetPathName() : FString());
        Paint.Add(JsonValue(Item));
    }
    Out->SetArrayField(TEXT("paint_layers"), Paint);
}

static TArray64<uint16> DecodeHeightmap(const TArray<uint8>& Bytes, int32 Width, int32 Height)
{
    auto& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
    Require(Module.DetectImageFormat(Bytes.GetData(), Bytes.Num()) == EImageFormat::PNG, TEXT("The heightmap must be a PNG"));
    const TSharedPtr<IImageWrapper> Image = Module.CreateImageWrapper(EImageFormat::PNG);
    Require(Image && Image->SetCompressed(Bytes.GetData(), Bytes.Num()), TEXT("Cannot read the PNG"));
    Require(Image->GetFormat() == ERGBFormat::Gray && Image->GetBitDepth() == 16,
        FString::Printf(TEXT("The heightmap must be 16-bit grayscale, not %d-bit"), Image->GetBitDepth()));
    Require(Image->GetWidth() == Width && Image->GetHeight() == Height, FString::Printf(
        TEXT("Heightmap resolution %lld x %lld does not match the landscape, which needs %d x %d"),
        static_cast<int64>(Image->GetWidth()), static_cast<int64>(Image->GetHeight()), Width, Height));
    TArray64<uint8> Raw;
    Require(Image->GetRaw(ERGBFormat::Gray, 16, Raw) && Raw.Num() == static_cast<int64>(Width) * Height * 2, TEXT("Cannot decode the PNG"));
    TArray64<uint16> Values;
    Values.SetNumUninitialized(static_cast<int64>(Width) * Height);
    FMemory::Memcpy(Values.GetData(), Raw.GetData(), Raw.Num());
    return Values;
}

static void LandscapeAction(const FJson& Request, const FJson& Response, bool Import)
{
    const FMapFiles Map(Request, Response, Import);
    TArray<uint8> Bytes;
    if (Import) { ReadImportSource(String(Request, TEXT("source")), Request, Response, Bytes); }
    FLevelScope Scope(Map.Package, CollisionWorld());
    TArray<ALandscape*> Found;
    const FString Selector = String(Request, TEXT("landscape"), FString(), false);
    for (TActorIterator<ALandscape> It(Scope.World); It; ++It)
    {
        if (Selector.IsEmpty() || It->GetName() == Selector || It->GetActorLabel() == Selector || Guid(It->GetActorGuid()) == Selector)
        { Found.Add(*It); }
    }
    if (!Import)
    {
        TArray<TSharedPtr<FJsonValue>> Items;
        for (ALandscape* Landscape : Found)
        {
            FJson Item = MakeShared<FJsonObject>();
            DescribeLandscape(Landscape, Item);
            Items.Add(JsonValue(Item));
        }
        Response->SetArrayField(TEXT("landscapes"), Items);
        return;
    }
    Require(Found.Num() == 1, FString::Printf(TEXT("%d landscapes match. Name one with landscape"), Found.Num()));
    ALandscape* Landscape = Found[0];
    ULandscapeInfo* Info = Landscape->GetLandscapeInfo();
    Require(Info != nullptr, TEXT("Landscape has no registered components"));
    const bool Layered = Landscape->HasLayersContent();
    const FString LayerName = String(Request, TEXT("layer"), FString(), Layered);
    FGuid LayerGuid;
    float Alpha = 1;
    if (Layered)
    {
        const FLandscapeLayer* Layer = Landscape->GetLayer(FName(*LayerName));
        TArray<FString> Names;
        for (int32 I = 0; I < Landscape->GetLayerCount(); ++I) { Names.Add(Landscape->GetLayer(I)->Name.ToString()); }
        Require(Layer != nullptr, TEXT("Unknown edit layer. Expected one of ") + FString::Join(Names, TEXT(", ")));
        Require(!Layer->bLocked, TEXT("The edit layer is locked: ") + LayerName);
        const FLandscapeLayer* Splines = Landscape->GetLandscapeSplinesReservedLayer();
        Require(!Splines || Splines->Guid != Layer->Guid, TEXT("The spline layer cannot hold a heightmap"));
        LayerGuid = Layer->Guid;
        Alpha = Layer->HeightmapAlpha;
    }
    else { Require(LayerName.IsEmpty(), TEXT("This landscape has no edit layers. Omit layer")); }
    const FLandscapeHeights Old = FLandscapeHeights::Read(Info, LayerGuid);
    const TArray64<uint16> New = DecodeHeightmap(Bytes, Old.Width(), Old.Height());
    Response->SetStringField(TEXT("landscape"), Landscape->GetName());
    Response->SetStringField(TEXT("layer"), LayerName);
    Response->SetArrayField(TEXT("resolution"), {MakeShared<FJsonValueNumber>(Old.Width()), MakeShared<FJsonValueNumber>(Old.Height())});
    int64 Changed = 0;
    int32 Largest = 0;
    for (int64 I = 0; I < New.Num(); ++I)
    {
        const int32 Delta = FMath::Abs(static_cast<int32>(New[I]) - Old.Values[I]);
        Changed += Delta != 0;
        Largest = FMath::Max(Largest, Delta);
    }
    DescribeHeights(Landscape, New, Response);
    Response->SetNumberField(TEXT("changed_vertices"), Changed);
    Response->SetNumberField(TEXT("changed_percent"), 100.0 * Changed / New.Num());
    Response->SetNumberField(TEXT("largest_change_cm"), Largest * LANDSCAPE_ZSCALE * Landscape->GetActorScale3D().Z);
    if (Boolean(Request, TEXT("dry_run"), true) || !Changed) { return; }

    Require(!Layered || FApp::CanEverRender(), TEXT("Merging edit layers needs a process with rendering"));
    const FLandscapeHeights Before = FLandscapeHeights::Read(Info);
    FAssetCompilingManager::Get().FinishAllCompilation();
    {
        FScopedSetLandscapeEditingLayer Editing(Landscape, LayerGuid, [&] { Landscape->RequestLayersContentUpdate(ELandscapeLayerUpdateMode::Update_Heightmap_All); });
        FHeightmapAccessor<false> Accessor(Info);
        Accessor.SetData(Old.X1, Old.Y1, Old.X2, Old.Y2, New.GetData());
    }
    if (Layered) { Landscape->ForceUpdateLayersContent(); }
    const FLandscapeHeights After = FLandscapeHeights::Read(Info);
    // Additive merging moves the terrain by the layer's change. Spline and brush layers may override it locally.
    int64 Different = 0, Moved = 0;
    for (int64 I = 0; I < New.Num(); ++I)
    {
        const double Expected = FMath::Clamp(Before.Values[I] + Alpha * (static_cast<double>(New[I]) - Old.Values[I]), 0.0, 65535.0);
        Different += FMath::Abs(Expected - After.Values[I]) > 2;
        Moved += Before.Values[I] != After.Values[I];
    }
    Require(Moved > 0 || Alpha == 0, TEXT("The edit layers did not merge. Nothing saved"));
    Response->SetNumberField(TEXT("vertices_overridden_by_other_layers"), Different);
    FJson Terrain = MakeShared<FJsonObject>();
    DescribeHeights(Landscape, After.Values, Terrain);
    Response->SetObjectField(TEXT("merged_terrain"), Terrain);
    TMap<UPackage*, UObject*> Changes;
    Info->ForEachLandscapeProxy([&](ALandscapeProxy* Proxy)
    {
        UPackage* Package = Proxy->GetPackage();
        Changes.Add(Package, Package == Scope.World->GetPackage() ? static_cast<UObject*>(Scope.World) : Proxy);
        return true;
    });
    SaveLevelChanges(Map.MapFile, Map.ExternalDirectory, Map.Before, Changes, {}, Scope.World, Response);
}
