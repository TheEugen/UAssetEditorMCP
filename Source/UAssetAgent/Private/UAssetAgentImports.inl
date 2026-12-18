// Imports use an isolated factory package. Nothing is published until the whole file passes preflight.
static void DescribeStaticMesh(UStaticMesh* Mesh, const FJson& Out)
{
    FStaticMeshCompilingManager::Get().FinishCompilation({Mesh});
    const int32 Lods = Mesh->GetNumLODs();
    Out->SetNumberField(TEXT("lods"), Lods);
    Out->SetNumberField(TEXT("triangles"), Lods ? Mesh->GetNumTriangles(0) : 0);
    Out->SetNumberField(TEXT("vertices"), Lods ? Mesh->GetNumVertices(0) : 0);
    Out->SetNumberField(TEXT("uv_channels"), Lods ? Mesh->GetNumUVChannels(0) : 0);
    FJson Bounds = MakeShared<FJsonObject>();
    const FBox Box = Mesh->GetBoundingBox();
    auto AddVector = [&](const TCHAR* Key, FVector V)
    {
        Bounds->SetArrayField(Key, {MakeShared<FJsonValueNumber>(V.X), MakeShared<FJsonValueNumber>(V.Y), MakeShared<FJsonValueNumber>(V.Z)});
    };
    AddVector(TEXT("min"), Box.Min);
    AddVector(TEXT("max"), Box.Max);
    AddVector(TEXT("size"), Box.GetSize());
    Out->SetObjectField(TEXT("bounds_cm"), Bounds);
    const UBodySetup* Body = Mesh->GetBodySetup();
    FJson Collision = MakeShared<FJsonObject>();
    Collision->SetNumberField(TEXT("convex_hulls"), Body ? Body->AggGeom.ConvexElems.Num() : 0);
    Collision->SetNumberField(TEXT("simple_shapes"), Body ? Body->AggGeom.GetElementCount() : 0);
    Collision->SetBoolField(TEXT("complex_as_simple"), Body && Body->CollisionTraceFlag == CTF_UseComplexAsSimple);
    Out->SetObjectField(TEXT("collision"), Collision);
    TArray<TSharedPtr<FJsonValue>> Slots;
    for (const FStaticMaterial& Entry : Mesh->GetStaticMaterials())
    {
        FJson Slot = MakeShared<FJsonObject>();
        Slot->SetNumberField(TEXT("index"), Slots.Num());
        Slot->SetStringField(TEXT("name"), Entry.MaterialSlotName.ToString());
        if (Entry.MaterialInterface) { Slot->SetStringField(TEXT("material"), Entry.MaterialInterface->GetOutermost()->GetName()); }
        else { Slot->SetField(TEXT("material"), MakeShared<FJsonValueNull>()); }
        Slots.Add(JsonValue(Slot));
    }
    Out->SetArrayField(TEXT("material_slots"), Slots);
}

// GPU format alone is unreliable under NullRHI, and fully opaque RGBA files
// otherwise lose their alpha channel when Unreal chooses BC1.
static bool PngHasAlpha(const TArray<uint8>& Bytes)
{
    const uint8 Signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
    Require(Bytes.Num() >= 33 && !FMemory::Memcmp(Bytes.GetData(), Signature, sizeof(Signature)) &&
        !FMemory::Memcmp(Bytes.GetData() + 12, "IHDR", 4), TEXT("Expected a PNG image"));
    if (Bytes[25] == 4 || Bytes[25] == 6) { return true; }
    // Grayscale, RGB and indexed files may have a transparency chunk before IDAT.
    for (int64 Pos = 33; Pos + 12 <= Bytes.Num();)
    {
        const uint8* Chunk = Bytes.GetData() + Pos;
        if (!FMemory::Memcmp(Chunk + 4, "IDAT", 4)) { break; }
        if (!FMemory::Memcmp(Chunk + 4, "tRNS", 4)) { return true; }
        Pos += 12LL + (uint32(Chunk[0]) << 24) + (Chunk[1] << 16) + (Chunk[2] << 8) + Chunk[3];
    }
    return false;
}

static void DescribeTexture(UTexture2D* Texture, const FJson& Out)
{
    Out->SetArrayField(TEXT("resolution"), {MakeShared<FJsonValueNumber>(Texture->Source.GetSizeX()),
        MakeShared<FJsonValueNumber>(Texture->Source.GetSizeY())});
    Out->SetBoolField(TEXT("srgb"), Texture->SRGB);
    Out->SetBoolField(TEXT("flip_green"), Texture->bFlipGreenChannel);
    Out->SetBoolField(TEXT("has_alpha"), Texture->CompressionForceAlpha || Texture->HasAlphaChannel());
    Out->SetStringField(TEXT("compression"), StaticEnum<TextureCompressionSettings>()->GetNameStringByValue(Texture->CompressionSettings).RightChop(3));
}

static UMaterialInterface* SlotMaterial(const FString& Path)
{
    Require(IsProjectContentPath(Path) || (Path.StartsWith(TEXT("/Engine/")) && FPackageName::IsValidLongPackageName(Path)),
        TEXT("Expected a material package path"));
    UMaterialInterface* Material = Cast<UMaterialInterface>(LoadExactAsset(Path));
    Require(Material != nullptr, TEXT("Not a material: ") + Path);
    return Material;
}

static void SetMaterialSlot(UObject* Asset, const FJson& Op)
{
    UStaticMesh* Mesh = Cast<UStaticMesh>(Asset);
    Require(Mesh != nullptr, TEXT("set_material_slot requires a static mesh"));
    int32 Index = INDEX_NONE;
    if (Op->HasTypedField<EJson::String>(TEXT("slot")))
    {
        const FString Name = String(Op, TEXT("slot"));
        const auto& Slots = Mesh->GetStaticMaterials();
        for (int32 I = 0; I < Slots.Num(); ++I)
        {
            if (Slots[I].MaterialSlotName.ToString() == Name)
            {
                Require(Index == INDEX_NONE, TEXT("Ambiguous slot name, use its index"));
                Index = I;
            }
        }
    }
    else if (Op->HasTypedField<EJson::Number>(TEXT("slot"))) { Index = Integer(Op, TEXT("slot")); }
    Require(Mesh->GetStaticMaterials().IsValidIndex(Index), TEXT("Expected an existing slot name or zero-based index"));
    Mesh->SetMaterial(Index, SlotMaterial(String(Op, TEXT("material"))));
}

#if PLATFORM_WINDOWS
// Check the opened handle, including all junctions and symlinks. Import the verified bytes
// from a private copy so neither path races nor FBX extraction can modify the delivery.
static FString FinalImportPath(HANDLE Handle)
{
    TArray<WCHAR> Buffer;
    Buffer.SetNumUninitialized(32768);
    const DWORD Length = GetFinalPathNameByHandleW(Handle, Buffer.GetData(), Buffer.Num(), FILE_NAME_NORMALIZED);
    Require(Length && Length < static_cast<DWORD>(Buffer.Num()), TEXT("Cannot resolve import path"));
    return FString(Buffer.GetData());
}

static void ReadImportSource(const FString& Path, const FJson& Request, const FJson& Response, TArray<uint8>& Bytes)
{
    FString Local = Path;
    Local.ReplaceInline(TEXT("/"), TEXT("\\"));
    Require(Local.Len() > 3 && FChar::IsAlpha(Local[0]) && Local.Mid(1, 2) == TEXT(":\\") &&
        !Local.Mid(2).Contains(TEXT(":")) && !Local.Contains(TEXT("\\..\\")), TEXT("Expected an absolute local import path"));
    HANDLE File = CreateFileW(*Local, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(File != INVALID_HANDLE_VALUE, TEXT("Cannot open import source"));
    ON_SCOPE_EXIT { CloseHandle(File); };
    const FString Actual = FinalImportPath(File);
    TArray<FString> Roots;
    if (!GConfig->GetArray(TEXT("UAssetAgent"), TEXT("ImportRoots"), Roots, GEngineIni))
    { Roots.Add(TEXT("F:/pp-blender-agentic")); }
    bool Allowed = false;
    for (FString Root : Roots)
    {
        Root.ReplaceInline(TEXT("/"), TEXT("\\"));
        HANDLE Folder = CreateFileW(*Root, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (Folder == INVALID_HANDLE_VALUE) { continue; }
        ON_SCOPE_EXIT { CloseHandle(Folder); };
        if (Actual.StartsWith(FinalImportPath(Folder) + TEXT("\\"), ESearchCase::CaseSensitive)) { Allowed = true; break; }
    }
    Require(Allowed && FPaths::GetExtension(Actual).Equals(FPaths::GetExtension(Local), ESearchCase::IgnoreCase),
        TEXT("Source outside configured import folders or mismatched extension"));
    LARGE_INTEGER Size;
    Require(GetFileSizeEx(File, &Size) && Size.QuadPart > 0 && Size.QuadPart < MAX_int32, TEXT("Invalid import file size"));
    Bytes.SetNumUninitialized(static_cast<int32>(Size.QuadPart));
    DWORD Count = 0;
    Require(ReadFile(File, Bytes.GetData(), Bytes.Num(), &Count, nullptr) && Count == static_cast<DWORD>(Bytes.Num()),
        TEXT("Failed to read import file"));
    BCRYPT_ALG_HANDLE Algorithm = nullptr;
    Require(BCryptOpenAlgorithmProvider(&Algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0, TEXT("Cannot initialize SHA-256"));
    ON_SCOPE_EXIT { BCryptCloseAlgorithmProvider(Algorithm, 0); };
    uint8 Hash[32];
    BCRYPT_HASH_HANDLE State = nullptr;
    Require(BCryptCreateHash(Algorithm, &State, nullptr, 0, nullptr, 0, 0) == 0, TEXT("Cannot start SHA-256"));
    ON_SCOPE_EXIT { BCryptDestroyHash(State); };
    Require(BCryptHashData(State, Bytes.GetData(), Count, 0) == 0 &&
        BCryptFinishHash(State, Hash, sizeof(Hash), 0) == 0, TEXT("SHA-256 failed"));
    const FString Digest = BytesToHex(Hash, sizeof(Hash)).ToLower();
    Response->SetStringField(TEXT("source_sha256"), Digest);
    Require(!Request->HasField(TEXT("source_sha256")) || Digest.Equals(String(Request, TEXT("source_sha256")), ESearchCase::IgnoreCase),
        TEXT("Source SHA-256 mismatch"));
}

static UFbxFactory* StaticMeshFactory(const FJson& Request, bool Combine)
{
    const FJson Options = Request->HasField(TEXT("options")) ? Object(Request, TEXT("options")) : MakeShared<FJsonObject>();
    const TSet<FString> Keys = {TEXT("uniform_scale"), TEXT("convert_scene"), TEXT("force_front_x"), TEXT("normals"),
        TEXT("auto_collision"), TEXT("nanite"), TEXT("lightmap_uvs")};
    for (const auto& Pair : Options->Values) { Require(Keys.Contains(Pair.Key), TEXT("Unknown mesh option: ") + Pair.Key); }
    double Scale = 1;
    Require(!Options->HasField(TEXT("uniform_scale")) || (Options->HasTypedField<EJson::Number>(TEXT("uniform_scale")) &&
        Options->TryGetNumberField(TEXT("uniform_scale"), Scale) && FMath::IsFinite(Scale) &&
        Scale >= FLT_MIN && Scale <= MAX_flt), TEXT("Expected positive uniform_scale"));
    const FString Normals = String(Options, TEXT("normals"), TEXT("import"), false);
    Require(Normals == TEXT("import") || Normals == TEXT("compute") || Normals == TEXT("import_tangents"), TEXT("Invalid normals option"));
    UFbxFactory* Factory = NewObject<UFbxFactory>();
    Factory->SetDetectImportTypeOnImport(false);
    UFbxImportUI* UI = Factory->ImportUI;
    UI->bAutomatedImportShouldDetectType = false;
    UI->MeshTypeToImport = FBXIT_StaticMesh;
    UI->OriginalImportType = FBXIT_StaticMesh;
    UI->bImportMesh = true;
    UI->bImportAsSkeletal = false;
    UI->bImportAnimations = false;
    UI->bImportMaterials = false;
    UI->bImportTextures = false;
    UI->bOverrideFullName = Combine;
    UFbxStaticMeshImportData* Data = UI->StaticMeshImportData;
    Data->ImportUniformScale = static_cast<float>(Scale);
    Data->ImportRotation = FRotator::ZeroRotator;
    Data->ImportTranslation = FVector::ZeroVector;
    Data->bConvertScene = Boolean(Options, TEXT("convert_scene"), true);
    Data->bForceFrontXAxis = Boolean(Options, TEXT("force_front_x"));
    Data->bConvertSceneUnit = false;
    Data->bTransformVertexToAbsolute = true;
    Data->bBakePivotInVertex = false;
    Data->bImportMeshLODs = false;
    Data->bCombineMeshes = Combine;
    Data->bOneConvexHullPerUCX = true;
    Data->bAutoGenerateCollision = Boolean(Options, TEXT("auto_collision"));
    Data->bBuildNanite = Boolean(Options, TEXT("nanite"));
    Data->bGenerateLightmapUVs = Boolean(Options, TEXT("lightmap_uvs"));
    Data->NormalImportMethod = Normals == TEXT("compute") ? FBXNIM_ComputeNormals :
        Normals == TEXT("import_tangents") ? FBXNIM_ImportNormalsAndTangents : FBXNIM_ImportNormals;
    return Factory;
}

struct FImportOutput
{
    UObject* Asset = nullptr;
    UObject* Previous = nullptr;
    FString Package, Filename, Before, Staged, After;
    FJson Result = MakeShared<FJsonObject>();
};

static void PublishImports(TArray<FImportOutput>& Outputs, const FString& Scratch, const FJson& Response)
{
    IFileManager& Files = IFileManager::Get();
    Require(Files.MakeDirectory(*Scratch, true), TEXT("Cannot create package staging directory"));
    const int32 Errors = GWarn->GetNumErrors();
    TMap<FString, FString> Originals;
    for (FImportOutput& Item : Outputs)
    {
        const FString Name = FPackageName::GetLongPackageAssetName(Item.Package);
        UPackage* Target = CreatePackage(*Item.Package);
        const ERenameFlags Flags = REN_DontCreateRedirectors | REN_NonTransactional;
        if (Item.Previous)
        {
            Originals.Add(Item.Package, Item.Before);
            Require(Item.Previous->Rename(nullptr, GetTransientPackage(), Flags), TEXT("Cannot detach old asset"));
        }
        Require(Item.Asset->Rename(*Name, Target, Flags), TEXT("Cannot assign imported package"));
        Item.Staged = Scratch / (Name + TEXT(".uasset"));
        FSavePackageArgs Save;
        Save.TopLevelFlags = RF_Public | RF_Standalone;
        Save.SaveFlags = SAVE_NoError;
        Require(UPackage::SavePackage(Target, Item.Asset, *Item.Staged, Save) && GWarn->GetNumErrors() == Errors,
            TEXT("Cannot stage imported package: ") + Item.Package);
        TArray<FString> Parts;
        Files.FindFiles(Parts, *FPaths::ChangeExtension(Item.Staged, TEXT("*")), true, false);
        Require(Parts.Num() == 1, TEXT("Split imports are not supported"));
        Item.After = Revision(Item.Staged);
        Require(Files.MakeDirectory(*FPaths::GetPath(Item.Filename), true), TEXT("Cannot create destination folder"));
    }
    BackupMaintenance(Originals, Response);
    const FJson Backups = Object(Response, TEXT("backups"));
    for (const auto& Pair : Originals)
    { Require(Revision(String(Backups, *Pair.Key)) == Pair.Value, TEXT("Backup verification failed")); }

    int32 Published = 0;
    try
    {
        for (const FImportOutput& Item : Outputs)
        {
            ResetLoaders(Item.Asset->GetOutermost());
            if (Item.Previous) { Require(Revision(Item.Filename) == Item.Before, TEXT("Revision conflict: ") + Item.Package); }
            else
            {
                Require(!Files.FileExists(*Item.Filename) && !Files.FileExists(*FPaths::ChangeExtension(Item.Filename, TEXT("umap"))),
                    TEXT("Target appeared during import: ") + Item.Package);
            }
            Response->SetBoolField(TEXT("save_attempted"), true);
            // Same-volume rename, with no delete-before-move window for replacements.
            Require(MoveFileExW(*Item.Staged, *Item.Filename, Item.Previous ? MOVEFILE_REPLACE_EXISTING : 0) != 0,
                TEXT("Cannot publish import: ") + Item.Package);
            ++Published;
            Require(Revision(Item.Filename) == Item.After, TEXT("Published package verification failed"));
        }
    }
    catch (const FFailure&)
    {
        TArray<TSharedPtr<FJsonValue>> Failures;
        while (Published)
        {
            const FImportOutput& Item = Outputs[--Published];
            if (Item.Previous ? Files.Copy(*Item.Filename, *String(Backups, *Item.Package), true) != COPY_OK :
                !Files.Delete(*Item.Filename, true))
            { Failures.Add(MakeShared<FJsonValueString>(Item.Package)); }
        }
        Response->SetArrayField(TEXT("rollback_failures"), Failures);
        throw;
    }
    for (const FImportOutput& Item : Outputs) { Item.Result->SetStringField(TEXT("revision"), Item.After); }
    Response->SetBoolField(TEXT("saved"), true);
}

static void ImportAction(const FString& Action, const FJson& Request, const FJson& Response)
{
    const bool MeshImport = Action == TEXT("import_static_mesh");
    const bool Dry = Boolean(Request, TEXT("dry_run"), true);
    const bool Replace = Boolean(Request, TEXT("replace"));
    const bool Combine = Boolean(Request, TEXT("combine_meshes"), true);
    FString Source = String(Request, TEXT("source"));
    Source.ReplaceInline(TEXT("\\"), TEXT("/"));
    const FString Destination = MeshImport ? String(Request, TEXT("destination")) : PackagePath(Request);
    const FString Name = MeshImport ? FPaths::GetBaseFilename(Source) : FPackageName::GetLongPackageAssetName(Destination);
    const FString Kind = MeshImport ? FString() : String(Request, TEXT("kind"));
    const bool Flip = Boolean(Request, TEXT("flip_green"));
    Require(MeshImport || Kind == TEXT("color") || Kind == TEXT("normal") || Kind == TEXT("masks"), TEXT("Invalid texture kind"));
    Require(!Flip || Kind == TEXT("normal"), TEXT("flip_green requires a normal map"));
    Require(IsProjectContentPath(Destination, MeshImport), TEXT("Invalid project destination"));
    Require(Source.EndsWith(MeshImport ? TEXT(".fbx") : TEXT(".png")), TEXT("Expected an FBX mesh or PNG texture"));
    if (MeshImport && Combine) { ValidName(Name); }
    const FJson Materials = Request->HasField(TEXT("materials")) ? Object(Request, TEXT("materials")) : MakeShared<FJsonObject>();
    const FJson Expected = Request->HasField(TEXT("expected_revisions")) ? Object(Request, TEXT("expected_revisions")) : MakeShared<FJsonObject>();
    Require(!(Request->HasField(TEXT("expected_revision")) && Request->HasField(TEXT("expected_revisions"))),
        TEXT("Choose expected_revision or expected_revisions"));
    Response->SetBoolField(TEXT("dry_run"), Dry);
    TArray<uint8> Bytes;
    ReadImportSource(Source, Request, Response, Bytes);
    const bool Alpha = !MeshImport && PngHasAlpha(Bytes);
    const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
    const FString Scratch = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent") / Id);
    IFileManager& Files = IFileManager::Get();
    Require(Files.MakeDirectory(*Scratch, true), TEXT("Cannot create import workspace"));
    ON_SCOPE_EXIT { Files.DeleteDirectory(*Scratch, false, true); };
    const FString Copy = Scratch / (MeshImport ? TEXT("source.fbx") : TEXT("source.png"));
    Require(FFileHelper::SaveArrayToFile(Bytes, *Copy), TEXT("Cannot stage import source"));
    Bytes.Empty();
    const FString Temp = TEXT("/Game/__UAssetAgent_") + Id;
    UPackage* Outer = CreatePackage(*(Temp / TEXT("Import")));
    UAssetImportTask* Task = NewObject<UAssetImportTask>();
    Task->bAutomated = true;
    Task->Filename = Copy;
    UFactory* Factory;
    if (MeshImport) { Factory = StaticMeshFactory(Request, Combine); }
    else
    {
        UTextureFactory* TextureFactory = NewObject<UTextureFactory>();
        TextureFactory->bCreateMaterial = false;
        TextureFactory->NoAlpha = false;
        Factory = TextureFactory;
    }
    Factory->SetAssetImportTask(Task);
    UClass* Type = MeshImport ? UStaticMesh::StaticClass() : UTexture2D::StaticClass();
    const int32 Warnings = GWarn->GetNumWarnings(), Errors = GWarn->GetNumErrors();
    ON_SCOPE_EXIT
    {
        TArray<FString> Messages;
        auto Report = [&](const TCHAR* Key, int32 First)
        {
            TArray<TSharedPtr<FJsonValue>> Values;
            for (int32 I = First; I < Messages.Num(); ++I) { Values.Add(MakeShared<FJsonValueString>(Messages[I])); }
            Response->SetArrayField(Key, Values);
        };
        GWarn->GetWarnings(Messages);
        Report(TEXT("warnings"), Warnings);
        GWarn->GetErrors(Messages);
        Report(TEXT("errors"), Errors);
    };
    bool Cancelled = false;
    UObject* Primary = Factory->ImportObject(Type, Outer, MeshImport && !Combine ? NAME_None : FName(*Name),
        RF_Public | RF_Standalone | RF_Transactional, Copy, TEXT(""), Cancelled);
    Require(Primary && !Cancelled && GWarn->GetNumErrors() == Errors, TEXT("Import failed, see errors and warnings"));
    TArray<UObject*> Imported = Factory->GetAdditionalImportedObjects();
    Imported.Insert(Primary, 0);
    Require(Imported.Num() == 1 || (MeshImport && !Combine && !Request->HasField(TEXT("expected_revision"))),
        TEXT("Multiple meshes require per-package expected_revisions"));
    TArray<FImportOutput> Outputs;
    TArray<TSharedPtr<FJsonValue>> Results;
    TSet<FName> Packages;
    TSet<FString> UsedSlots;
    int32 Replaced = 0;
    for (UObject* Asset : Imported)
    {
        Require(Asset && Asset->GetClass() == Type && Asset->GetOutermost()->GetName().StartsWith(Temp + TEXT("/")),
            TEXT("Unexpected factory output"));
        FImportOutput& Item = Outputs.AddDefaulted_GetRef();
        Item.Asset = Asset;
        Item.Package = MeshImport ? Destination / (Combine ? Name : Asset->GetName()) : Destination;
        Require(IsProjectContentPath(Item.Package) && !Packages.Contains(FName(*Item.Package)), TEXT("Invalid or duplicate output: ") + Item.Package);
        Packages.Add(FName(*Item.Package));
        Item.Filename = AssetFilename(Item.Package);
        if (!MeshImport) { Item.Result = Response; }
        Item.Result->SetStringField(TEXT("package"), Item.Package);
        Item.Result->SetField(TEXT("revision"), MakeShared<FJsonValueNull>());
        if (MeshImport) { Results.Add(JsonValue(Item.Result)); Response->SetArrayField(TEXT("meshes"), Results); }
        if (Files.FileExists(*Item.Filename) || FPackageName::DoesPackageExist(Item.Package))
        {
            Item.Before = Revision(Item.Filename);
            Item.Result->SetStringField(TEXT("revision"), Item.Before);
            Require(Replace, TEXT("Asset already exists: ") + Item.Package);
            const FString RevisionKey = Request->HasField(TEXT("expected_revision")) ?
                String(Request, TEXT("expected_revision")) : String(Expected, *Item.Package);
            Require(RevisionKey == Item.Before, TEXT("Revision conflict: ") + Item.Package);
            MaintenanceFile(FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get(), Item.Package);
            Item.Previous = LoadExactAsset(Item.Package);
            Require(Item.Previous->GetClass() == Type, TEXT("Replacement class mismatch"));
            ++Replaced;
        }
        if (UStaticMesh* Mesh = Cast<UStaticMesh>(Asset))
        {
            FStaticMeshCompilingManager::Get().FinishCompilation({Mesh});
            if (Mesh->GetAssetImportData()) { Mesh->GetAssetImportData()->UpdateFilenameOnly(Source); }
            UStaticMesh* Previous = Cast<UStaticMesh>(Item.Previous);
            if (Previous) { FStaticMeshCompilingManager::Get().FinishCompilation({Previous}); }
            for (FStaticMaterial& Entry : Mesh->GetStaticMaterials())
            {
                const FString Slot = Entry.MaterialSlotName.ToString();
                const FStaticMaterial* Old = Previous ? Previous->GetStaticMaterials().FindByPredicate(
                    [&](const FStaticMaterial& Other) { return Other.MaterialSlotName == Entry.MaterialSlotName; }) : nullptr;
                Entry.MaterialInterface = Old ? Old->MaterialInterface.Get() : nullptr;
                if (Materials->HasField(Slot))
                {
                    Entry.MaterialInterface = SlotMaterial(String(Materials, *Slot));
                    UsedSlots.Add(Slot);
                }
            }
            DescribeStaticMesh(Mesh, Item.Result);
            Require(Mesh->GetNumLODs() && Mesh->GetNumTriangles(0) > 0, TEXT("Imported mesh is empty"));
        }
        else
        {
            UTexture2D* Texture = CastChecked<UTexture2D>(Asset);
            if (Texture->AssetImportData) { Texture->AssetImportData->UpdateFilenameOnly(Source); }
            Texture->PreEditChange(nullptr);
            Texture->SRGB = Kind == TEXT("color");
            Texture->CompressionSettings = Texture->SRGB ? TC_Default : Kind == TEXT("normal") ? TC_Normalmap : TC_Masks;
            Texture->bFlipGreenChannel = Flip;
            Texture->CompressionNoAlpha = false;
            Texture->CompressionForceAlpha = Alpha;
            Texture->PostEditChange();
            DescribeTexture(Texture, Response);
            Response->SetBoolField(TEXT("has_alpha"), Alpha);
        }
    }
    Require(UsedSlots.Num() == Materials->Values.Num(), TEXT("Unknown material slot in materials"));
    Require((Replace == (Replaced > 0)) && (Request->HasField(TEXT("expected_revision")) ? Replaced == 1 : Replaced == Expected->Values.Num()),
        TEXT("replace and expected revisions must match existing outputs"));
    Require(GWarn->GetNumErrors() == Errors, TEXT("Errors during import, nothing saved"));
    if (!Dry) { PublishImports(Outputs, Scratch / TEXT("packages"), Response); }
}
#else
static void ImportAction(const FString&, const FJson&, const FJson&)
{
    throw FFailure{TEXT("File imports require Win64")};
}
#endif
