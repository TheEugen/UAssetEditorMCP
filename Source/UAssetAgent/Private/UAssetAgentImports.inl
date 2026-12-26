// Imports use an isolated factory package. Nothing is published until the whole file passes preflight.
template<typename T>
static void DescribeMeshSlots(const TArray<T>& Materials, const FJson& Out);

static void DescribeStaticMesh(UStaticMesh* Mesh, const FJson& Out)
{
    FStaticMeshCompilingManager::Get().FinishCompilation({Mesh});
    const int32 Lods = Mesh->GetNumLODs();
    Out->SetNumberField(TEXT("lods"), Lods);
    TArray<TSharedPtr<FJsonValue>> Levels;
    for (int32 Index = 0; Index < Lods; ++Index)
    {
        FJson Level = MakeShared<FJsonObject>();
        Level->SetNumberField(TEXT("index"), Index);
        Level->SetNumberField(TEXT("triangles"), Mesh->GetNumTriangles(Index));
        Level->SetNumberField(TEXT("screen_size"), Mesh->GetRenderData()->ScreenSize[Index].Default);
        if (Mesh->IsSourceModelValid(Index))
        {
            const bool Generated = Index > 0 && !Mesh->IsMeshDescriptionValid(Index);
            Level->SetBoolField(TEXT("generated"), Generated);
            if (Generated)
            {
                const auto& Settings = Mesh->GetSourceModel(Index).ReductionSettings;
                Level->SetNumberField(TEXT("base_lod"), Settings.BaseLODModel);
                Level->SetNumberField(TEXT("triangle_percent"), Settings.PercentTriangles * 100.0);
            }
        }
        Levels.Add(JsonValue(Level));
    }
    Out->SetArrayField(TEXT("lod_details"), Levels);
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
    DescribeMeshSlots(Mesh->GetStaticMaterials(), Out);
}

static void DescribeSkeletalMesh(USkeletalMesh* Mesh, const FJson& Out)
{
    FSkinnedAssetCompilingManager::Get().FinishCompilation({Mesh});
    TArray<TSharedPtr<FJsonValue>> MorphNames;
    for (const UMorphTarget* Target : Mesh->GetMorphTargets())
    { if (Target) { MorphNames.Add(MakeShared<FJsonValueString>(Target->GetName())); } }
    Out->SetArrayField(TEXT("morph_targets"), MorphNames);
    const FSkeletalMeshModel* Model = Mesh->GetImportedModel();
    const FSkeletalMeshLODModel* Base = Model && Model->LODModels.Num() ? &Model->LODModels[0] : nullptr;
    Out->SetNumberField(TEXT("lods"), Model ? Model->LODModels.Num() : 0);
    TArray<TSharedPtr<FJsonValue>> Levels;
    for (int32 Index = 0; Model && Index < Model->LODModels.Num(); ++Index)
    {
        FJson Level = MakeShared<FJsonObject>();
        Level->SetNumberField(TEXT("index"), Index);
        Level->SetNumberField(TEXT("triangles"), Model->LODModels[Index].IndexBuffer.Num() / 3);
        if (const FSkeletalMeshLODInfo* Info = Mesh->GetLODInfo(Index))
        {
            Level->SetNumberField(TEXT("screen_size"), Info->ScreenSize.Default);
            Level->SetBoolField(TEXT("generated"), Info->bHasBeenSimplified);
            if (Info->bHasBeenSimplified)
            {
                Level->SetNumberField(TEXT("base_lod"), Info->ReductionSettings.BaseLOD);
                Level->SetNumberField(TEXT("triangle_percent"), Info->ReductionSettings.NumOfTrianglesPercentage * 100.0);
            }
        }
        Levels.Add(JsonValue(Level));
    }
    Out->SetArrayField(TEXT("lod_details"), Levels);
    Out->SetNumberField(TEXT("vertices"), Base ? Base->NumVertices : 0);
    Out->SetNumberField(TEXT("triangles"), Base ? Base->IndexBuffer.Num() / 3 : 0);
    Out->SetNumberField(TEXT("uv_channels"), Base ? Base->NumTexCoords : 0);
    Out->SetNumberField(TEXT("bones"), Mesh->GetRefSkeleton().GetRawBoneNum());
    Out->SetNumberField(TEXT("physics_bodies"), Mesh->GetPhysicsAsset() ? Mesh->GetPhysicsAsset()->SkeletalBodySetups.Num() : 0);
    auto DescribeDependency = [&](const TCHAR* Key, const UObject* Dependency)
    {
        if (Dependency) { Out->SetStringField(Key, Dependency->GetOutermost()->GetName()); }
        else { Out->SetField(Key, MakeShared<FJsonValueNull>()); }
    };
    DescribeDependency(TEXT("skeleton"), Mesh->GetSkeleton());
    DescribeDependency(TEXT("physics_asset"), Mesh->GetPhysicsAsset());
    DescribeMeshSlots(Mesh->GetMaterials(), Out);
}

template<typename T>
static void DescribeMeshSlots(const TArray<T>& Materials, const FJson& Out)
{
    TArray<TSharedPtr<FJsonValue>> Slots;
    for (const auto& Entry : Materials)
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
    Out->SetBoolField(TEXT("virtual_texture_streaming"), Texture->VirtualTextureStreaming);
    FString Group = StaticEnum<TextureGroup>()->GetNameStringByValue(Texture->LODGroup);
    Group.RemoveFromStart(TEXT("TEXTUREGROUP_"));
    Out->SetStringField(TEXT("texture_group"), Group);
    TextureMipGenSettings MipMode = Texture->MipGenSettings;
    if (MipMode == TMGS_FromTextureGroup)
    {
        const UTextureLODSettings* Settings = UDeviceProfileManager::Get().GetActiveProfile()->GetTextureLODSettings();
        MipMode = Settings->GetTextureMipGenSettings(Texture->LODGroup);
    }
    Out->SetBoolField(TEXT("mipmaps"), MipMode != TMGS_NoMipmaps);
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

template<typename T>
static int32 ResolveMaterialSlot(const TArray<T>& Slots, const FJson& Op)
{
    int32 Index = INDEX_NONE;
    if (Op->HasTypedField<EJson::String>(TEXT("slot")))
    {
        const FString Name = String(Op, TEXT("slot"));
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
    Require(Slots.IsValidIndex(Index), TEXT("Expected an existing slot name or zero-based index"));
    return Index;
}

static void EditMeshSocket(UObject* Asset, const FJson& Op)
{
    auto* Mesh = Cast<UStaticMesh>(Asset);
    Require(Mesh != nullptr, TEXT("Socket operations require a static mesh"));
    const FString Name = String(Op, TEXT("name"));
    ValidName(Name);
    UStaticMeshSocket* Socket = Mesh->FindSocket(FName(*Name));
    Mesh->Modify();
    if (String(Op, TEXT("op")) == TEXT("remove_socket"))
    {
        Require(Socket != nullptr, TEXT("Unknown socket: ") + Name);
        Mesh->RemoveSocket(Socket);
        return;
    }
    if (!Socket)
    {
        Socket = NewObject<UStaticMeshSocket>(Mesh);
        Socket->SocketName = FName(*Name);
        Mesh->AddSocket(Socket);
    }
    auto Read = [&](const TCHAR* Field, const FVector& Default)
    {
        if (!Op->HasField(Field)) { return Default; }
        const auto Values = Array(Op, Field, true);
        double V[3];
        Require(Values.Num() == 3 && Values[0]->TryGetNumber(V[0]) && Values[1]->TryGetNumber(V[1]) && Values[2]->TryGetNumber(V[2]),
            FString(TEXT("Expected three numbers: ")) + Field);
        const FVector Result(V[0], V[1], V[2]);
        Require(!Result.ContainsNaN() && Result.GetAbsMax() <= 1e7, FString(TEXT("Invalid vector: ")) + Field);
        return Result;
    };
    const FRotator Old = Socket->RelativeRotation;
    const FVector Rotation = Read(TEXT("rotation"), FVector(Old.Pitch, Old.Yaw, Old.Roll));
    Socket->RelativeLocation = Read(TEXT("location"), Socket->RelativeLocation);
    Socket->RelativeRotation = FRotator(Rotation.X, Rotation.Y, Rotation.Z);
    Socket->RelativeScale = Read(TEXT("scale"), Socket->RelativeScale);
}

static void SetMaterialSlot(UObject* Asset, const FJson& Op)
{
    if (UStaticMesh* Mesh = Cast<UStaticMesh>(Asset))
    {
        const int32 Index = ResolveMaterialSlot(Mesh->GetStaticMaterials(), Op);
        Mesh->SetMaterial(Index, SlotMaterial(String(Op, TEXT("material"))));
        return;
    }
    auto* Skeletal = Cast<USkeletalMesh>(Asset);
    Require(Skeletal != nullptr, TEXT("set_material_slot requires a static or skeletal mesh"));
    FSkinnedAssetCompilingManager::Get().FinishCompilation({Skeletal});
    const int32 Index = ResolveMaterialSlot(Skeletal->GetMaterials(), Op);
    UMaterialInterface* Material = SlotMaterial(String(Op, TEXT("material")));
    // Keep imported names, UV data and per-LOD section mappings intact.
    Skeletal->GetMaterials()[Index].MaterialInterface = Material;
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

static TArray<FString> SourceRoots(bool Operations)
{
    TArray<FString> Roots;
    if (GConfig->GetArray(TEXT("UAssetAgent"), Operations ? TEXT("OperationRoots") : TEXT("ImportRoots"), Roots, GEngineIni)) { return Roots; }
    if (Operations) { return {FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Operations"))}; }
    return {TEXT("F:/pp-blender-agentic"), TEXT("F:/pp-design-agentic")};
}

static bool IsUnderRoot(const FString& Actual, const TArray<FString>& Roots)
{
    for (FString Root : Roots)
    {
        Root.ReplaceInline(TEXT("/"), TEXT("\\"));
        HANDLE Folder = CreateFileW(*Root, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (Folder == INVALID_HANDLE_VALUE) { continue; }
        ON_SCOPE_EXIT { CloseHandle(Folder); };
        if (Actual.StartsWith(FinalImportPath(Folder) + TEXT("\\"), ESearchCase::CaseSensitive)) { return true; }
    }
    return false;
}

// Operations files come from folders the agent writes to. Imports come from the delivery folders. Neither accepts the other.
static void ReadImportSource(const FString& Path, const FJson& Request, const FJson& Response, TArray<uint8>& Bytes, bool Operations = false)
{
    const TCHAR* DigestField = Operations ? TEXT("operations_sha256") : TEXT("source_sha256");
    const TCHAR* Setting = Operations ? TEXT("OperationRoots") : TEXT("ImportRoots");
    FString Local = Path;
    Local.ReplaceInline(TEXT("/"), TEXT("\\"));
    Require(Local.Len() > 3 && FChar::IsAlpha(Local[0]) && Local.Mid(1, 2) == TEXT(":\\") &&
        !Local.Mid(2).Contains(TEXT(":")) && !Local.Contains(TEXT("\\..\\")), TEXT("Expected an absolute local import path"));
    HANDLE File = CreateFileW(*Local, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(File != INVALID_HANDLE_VALUE, TEXT("Cannot open import source"));
    ON_SCOPE_EXIT { CloseHandle(File); };
    const FString Actual = FinalImportPath(File);
    const TArray<FString> Roots = SourceRoots(Operations);
    Require(IsUnderRoot(Actual, Roots), FString::Printf(TEXT("Source outside configured %s folders. Allowed folders: "),
        Operations ? TEXT("operation") : TEXT("import")) + FString::Join(Roots, TEXT(", ")) +
        FString::Printf(TEXT(". Configure [UAssetAgent] %s in Config/DefaultEngine.ini"), Setting));
    Require(!Operations || !IsUnderRoot(Actual, SourceRoots(false)), TEXT("Operations files cannot come from an import folder"));
    Require(FPaths::GetExtension(Actual).Equals(FPaths::GetExtension(Local), ESearchCase::IgnoreCase),
        TEXT("Resolved source has the wrong file extension. Expected .") + FPaths::GetExtension(Local));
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
    Response->SetStringField(DigestField, Digest);
    Require(!Request->HasField(DigestField) || Digest.Equals(String(Request, DigestField), ESearchCase::IgnoreCase),
        TEXT("Source SHA-256 mismatch"));
}

static void LoadOperationsFile(const FJson& Request, const FJson& Response)
{
    const FString Action = String(Request, TEXT("action"));
    Require(Action == TEXT("level_apply") || Action == TEXT("asset_apply"), TEXT("operations_file requires level_apply or asset_apply"));
    Require(!Request->HasField(TEXT("operations")), TEXT("Supply operations or operations_file, not both"));
    String(Request, TEXT("operations_sha256"));
    TArray<uint8> Bytes;
    const FString Path = String(Request, TEXT("operations_file"));
    Require(FPaths::GetExtension(Path).Equals(TEXT("json"), ESearchCase::IgnoreCase), TEXT("operations_file must be a .json file"));
    ReadImportSource(Path, Request, Response, Bytes, true);
    FString Text;
    FFileHelper::BufferToString(Text, Bytes.GetData(), Bytes.Num());
    TArray<TSharedPtr<FJsonValue>> Operations;
    Require(FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Operations), TEXT("operations_file must contain a JSON array of operations"));
    for (const auto& Value : Operations)
    { Require(String(AsObject(Value), TEXT("op")) != TEXT("regenerate_lods"), TEXT("Send regenerate_lods in operations")); }
    Request->SetArrayField(TEXT("operations"), Operations);
}

struct FImportLodGroup
{
    FString Name;
    int32 Count;
};

// UFbxFactory names a split import after its first mesh. Read the actual parent
// name from the verified copy, keeping the child name intact for UCX matching.
static TMap<FName, FImportLodGroup> ReadLodGroups(const FString& Copy)
{
    FbxManager* Manager = FbxManager::Create();
    Require(Manager != nullptr, TEXT("Cannot initialize FBX reader"));
    ON_SCOPE_EXIT { Manager->Destroy(); };
    FbxIOSettings* Settings = FbxIOSettings::Create(Manager, IOSROOT);
    Settings->SetBoolProp(IMP_FBX_EXTRACT_EMBEDDED_DATA, false);
    Settings->SetBoolProp(IMP_FBX_TEXTURE, false);
    Settings->SetBoolProp(IMP_FBX_MATERIAL, false);
    Settings->SetBoolProp(IMP_FBX_ANIMATION, false);
    FbxImporter* Reader = FbxImporter::Create(Manager, "");
    FbxScene* Scene = FbxScene::Create(Manager, "");
    Require(Reader->Initialize(TCHAR_TO_UTF8(*Copy), -1, Settings) && Reader->IsFBX() && Reader->Import(Scene),
        TEXT("Cannot read FBX LOD hierarchy"));
    TMap<FName, FImportLodGroup> Groups;
    for (int32 I = 0; I < Scene->GetNodeCount(); ++I)
    {
        FbxNode* Node = Scene->GetNode(I);
        if (!Node->GetNodeAttribute() || Node->GetNodeAttribute()->GetAttributeType() != FbxNodeAttribute::eLODGroup) { continue; }
        const FString GroupName = UTF8_TO_TCHAR(Node->GetName());
        ValidName(GroupName);
        const int32 Count = Node->GetChildCount();
        Require(Count > 0 && Count <= MAX_STATIC_MESH_LODS, TEXT("Unsupported LOD count for ") + GroupName);
        for (int32 Level = 0; Level < Count; ++Level)
        {
            Require(Node->GetChild(Level)->GetMesh() != nullptr, TEXT("Expected a mesh at every LOD of ") + GroupName);
        }
        const FName Base(UTF8_TO_TCHAR(Node->GetChild(0)->GetName()));
        Require(!Groups.Contains(Base), TEXT("Duplicate LOD base mesh: ") + Base.ToString());
        Groups.Add(Base, FImportLodGroup{GroupName, Count});
    }
    return Groups;
}

static TArray<FString> ReadTakes(const FString& Copy)
{
    FbxManager* Manager = FbxManager::Create();
    Require(Manager != nullptr, TEXT("Cannot initialize FBX reader"));
    ON_SCOPE_EXIT { Manager->Destroy(); };
    FbxIOSettings* Settings = FbxIOSettings::Create(Manager, IOSROOT);
    FbxImporter* Reader = FbxImporter::Create(Manager, "");
    Require(Reader->Initialize(TCHAR_TO_UTF8(*Copy), -1, Settings) && Reader->IsFBX(), TEXT("Cannot read FBX takes"));
    TArray<FString> Takes;
    for (int32 I = 0; I < Reader->GetAnimStackCount(); ++I)
    {
        const FbxTakeInfo* Info = Reader->GetTakeInfo(I);
        if (Info) { Takes.Add(UTF8_TO_TCHAR(Info->mName.Buffer())); }
    }
    return Takes;
}

// The factory imports every take and returns the last one. Take names are unique within an FBX.
static UObject* SelectTake(UObject* Last, const FString& Temp, const FString& Take)
{
    TArray<UObject*> Clips;
    GetObjectsOfClass(UAnimSequence::StaticClass(), Clips);
    Clips.RemoveAll([&](UObject* Clip) { return !Clip->GetOutermost()->GetName().StartsWith(Temp + TEXT("/")); });
    if (Take.IsEmpty())
    {
        Require(Clips.Num() == 1 && Clips[0] == Last, TEXT("Choose a take, see takes in the response"));
        return Last;
    }
    for (UObject* Clip : Clips)
    {
        const auto* Data = Cast<UFbxAnimSequenceImportData>(CastChecked<UAnimSequence>(Clip)->AssetImportData);
        if (Data && Data->SourceAnimationName == Take) { return Clip; }
    }
    throw FFailure{TEXT("Take has no animation for this skeleton: ") + Take};
}

static void ConfigureLods(UStaticMesh* Mesh, int32 Count, const FJson& Request)
{
    Require(Mesh->GetNumLODs() == Count && Mesh->GetNumSourceModels() == Count, TEXT("Incomplete FBX LOD chain"));
    for (int32 I = 0; I < Count; ++I)
    {
        Require(Mesh->IsMeshDescriptionValid(I) && Mesh->GetNumTriangles(I) > 0, TEXT("Missing authored FBX LOD geometry"));
    }
    if (!Request->HasField(TEXT("lod_screen_sizes"))) { return; }
    const auto Sizes = Array(Request, TEXT("lod_screen_sizes"));
    Require(Sizes.Num() == Count, TEXT("lod_screen_sizes requires one value per LOD"));
    Mesh->bAutoComputeLODScreenSize = false;
    float Previous = 2.0f;
    for (int32 I = 0; I < Count; ++I)
    {
        double Size = 0;
        Require(Sizes[I]->Type == EJson::Number && Sizes[I]->TryGetNumber(Size) &&
            Size >= 0 && Size <= 1 && static_cast<float>(Size) < Previous,
            TEXT("lod_screen_sizes must decrease strictly within [0, 1]"));
        Previous = static_cast<float>(Size);
        Mesh->GetSourceModel(I).ScreenSize = Previous;
    }
    Mesh->PostEditChange();
    FStaticMeshCompilingManager::Get().FinishCompilation({Mesh});
}

static UFbxFactory* MeshFactory(const FJson& Request, bool Combine, bool ImportLods, bool Skeletal)
{
    const FJson Options = Request->HasField(TEXT("options")) ? Object(Request, TEXT("options")) : MakeShared<FJsonObject>();
    TSet<FString> Keys = {TEXT("uniform_scale"), TEXT("convert_scene"), TEXT("force_front_x"), TEXT("normals")};
    if (Skeletal) { Keys.Add(TEXT("morph_targets")); }
    if (!Skeletal) { Keys.Append({TEXT("auto_collision"), TEXT("nanite"), TEXT("lightmap_uvs")}); }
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
    UI->MeshTypeToImport = Skeletal ? FBXIT_SkeletalMesh : FBXIT_StaticMesh;
    UI->OriginalImportType = UI->MeshTypeToImport;
    UI->bImportMesh = true;
    UI->bImportAsSkeletal = Skeletal;
    UI->bImportAnimations = false;
    UI->bImportMaterials = false;
    UI->bImportTextures = false;
    UI->bOverrideFullName = Combine;
    UFbxMeshImportData* Data = UI->StaticMeshImportData;
    if (Skeletal)
    {
        // Never let the importer merge bones or change metadata on a shared skeleton.
        UI->Skeleton = nullptr;
        UI->PhysicsAsset = nullptr;
        UI->bCreatePhysicsAsset = Boolean(Request, TEXT("create_physics_asset"));
        UI->SkeletalMeshImportData->ImportContentType = FBXICT_All;
        UI->SkeletalMeshImportData->bImportMorphTargets = Boolean(Options, TEXT("morph_targets"));
        UI->SkeletalMeshImportData->bUpdateSkeletonReferencePose = false;
        UI->SkeletalMeshImportData->bUseT0AsRefPose = false;
        Data = UI->SkeletalMeshImportData;
    }
    Data->ImportUniformScale = static_cast<float>(Scale);
    Data->ImportRotation = FRotator::ZeroRotator;
    Data->ImportTranslation = FVector::ZeroVector;
    Data->bConvertScene = Boolean(Options, TEXT("convert_scene"), true);
    Data->bForceFrontXAxis = Boolean(Options, TEXT("force_front_x"));
    Data->bConvertSceneUnit = false;
    Data->bTransformVertexToAbsolute = true;
    Data->bBakePivotInVertex = false;
    Data->bImportMeshLODs = ImportLods;
    Data->NormalImportMethod = Normals == TEXT("compute") ? FBXNIM_ComputeNormals :
        Normals == TEXT("import_tangents") ? FBXNIM_ImportNormalsAndTangents : FBXNIM_ImportNormals;
    if (Skeletal) { return Factory; }
    UFbxStaticMeshImportData* StaticData = UI->StaticMeshImportData;
    if (ImportLods)
    {
        UI->bAutoComputeLodDistances = true;
        UI->LodNumber = 0;
        UI->MinimumLodNumber = 0;
        StaticData->StaticMeshLODGroup = NAME_None;
    }
    StaticData->bCombineMeshes = Combine;
    StaticData->bOneConvexHullPerUCX = true;
    StaticData->bAutoGenerateCollision = Boolean(Options, TEXT("auto_collision"));
    StaticData->bBuildNanite = Boolean(Options, TEXT("nanite"));
    StaticData->bGenerateLightmapUVs = Boolean(Options, TEXT("lightmap_uvs"));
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
    }
    // Resolve every cross-package reference, including soft preview meshes, before saving.
    for (FImportOutput& Item : Outputs)
    {
        UPackage* Target = Item.Asset->GetOutermost();
        if (USkeletalMesh* Mesh = Cast<USkeletalMesh>(Item.Asset))
        {
            for (const FImportOutput& Related : Outputs)
            {
                if (Related.Asset == Mesh->GetSkeleton()) { Mesh->GetSkeleton()->SetPreviewMesh(Mesh); }
                if (Related.Asset == Mesh->GetPhysicsAsset()) { Mesh->GetPhysicsAsset()->SetPreviewMesh(Mesh); }
            }
        }
        Item.Staged = Scratch / (Item.Asset->GetName() + TEXT(".uasset"));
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
    if (!WorkerStage.IsEmpty())
    {
        for (const auto& Item : Outputs)
        { Item.Result->SetStringField(TEXT("revision"), StageWrite(Response, Item.Package, Item.Filename, Item.Before, Item.Staged)); }
        return;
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

#include "UAssetAgentSkeletalImport.inl"

static void ImportAction(const FString& Action, const FJson& Request, const FJson& Response)
{
    const bool Skeletal = Action == TEXT("import_skeletal_mesh");
    const bool Animation = Action == TEXT("import_animation");
    const bool MeshImport = Action == TEXT("import_static_mesh");
    const bool Fbx = Animation || MeshImport || Skeletal;
    const bool Dry = Boolean(Request, TEXT("dry_run"), true);
    const bool Replace = Boolean(Request, TEXT("replace"));
    // A batch preview reports the revisions that its import run must match.
    const bool Capture = Dry && Boolean(Request, TEXT("capture_revisions"));
    bool Combine = Boolean(Request, TEXT("combine_meshes"), true);
    const bool FromFile = Request->HasField(TEXT("lods"));
    Require(!FromFile || (MeshImport && String(Request, TEXT("lods")) == TEXT("from_file")), TEXT("Expected lods: from_file on a static mesh"));
    Require(FromFile || !Request->HasField(TEXT("lod_screen_sizes")), TEXT("lod_screen_sizes requires lods: from_file"));
    FString Source = String(Request, TEXT("source"));
    Source.ReplaceInline(TEXT("\\"), TEXT("/"));
    const FString Destination = MeshImport ? String(Request, TEXT("destination")) : PackagePath(Request);
    const FString Name = MeshImport ? FPaths::GetBaseFilename(Source) : FPackageName::GetLongPackageAssetName(Destination);
    const FString Kind = Fbx ? FString() : String(Request, TEXT("kind"));
    const bool Flip = Boolean(Request, TEXT("flip_green"));
    const bool UI = Kind == TEXT("ui");
    Require(Fbx || UI || Kind == TEXT("color") || Kind == TEXT("normal") || Kind == TEXT("masks"), TEXT("Invalid texture kind"));
    Require(!Request->HasField(TEXT("mipmaps")) || (UI && Request->HasTypedField<EJson::Boolean>(TEXT("mipmaps"))),
        TEXT("mipmaps requires a boolean and kind ui"));
    const bool Mipmaps = Boolean(Request, TEXT("mipmaps"));
    Require(!Flip || Kind == TEXT("normal"), TEXT("flip_green requires a normal map"));
    Require(IsProjectContentPath(Destination, MeshImport), TEXT("Invalid project destination"));
    const FString Extension = Fbx ? TEXT(".fbx") : TEXT(".png");
    Require(Source.EndsWith(Extension), TEXT("Wrong file extension. Expected ") + Extension);
    const FJson Materials = Request->HasField(TEXT("materials")) ? Object(Request, TEXT("materials")) : MakeShared<FJsonObject>();
    const FJson Expected = Request->HasField(TEXT("expected_revisions")) ? Object(Request, TEXT("expected_revisions")) : MakeShared<FJsonObject>();
    Require(!(Request->HasField(TEXT("expected_revision")) && Request->HasField(TEXT("expected_revisions"))),
        TEXT("Choose expected_revision or expected_revisions"));
    Response->SetBoolField(TEXT("dry_run"), Dry);
    TArray<uint8> Bytes;
    ReadImportSource(Source, Request, Response, Bytes);
    const bool Alpha = !Fbx && PngHasAlpha(Bytes);
    const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
    const FString Scratch = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent") / Id);
    IFileManager& Files = IFileManager::Get();
    Require(Files.MakeDirectory(*Scratch, true), TEXT("Cannot create import workspace"));
    ON_SCOPE_EXIT { Files.DeleteDirectory(*Scratch, false, true); };
    const FString Copy = Scratch / (Fbx ? TEXT("source.fbx") : TEXT("source.png"));
    Require(FFileHelper::SaveArrayToFile(Bytes, *Copy), TEXT("Cannot stage import source"));
    Bytes.Empty();
    const FString Temp = TEXT("/Game/__UAssetAgent_") + Id;
    UPackage* Outer = CreatePackage(*(Temp / TEXT("Import")));
    UAssetImportTask* Task = NewObject<UAssetImportTask>();
    Task->bAutomated = true;
    Task->Filename = Copy;
    UFactory* Factory;
    TMap<FName, FImportLodGroup> Groups;
    const FString Take = Request->HasField(TEXT("take")) ? String(Request, TEXT("take")) : FString();
    Require(Animation || Take.IsEmpty(), TEXT("take requires an animation import"));
    if (Animation)
    {
        const TArray<FString> Takes = ReadTakes(Copy);
        TArray<TSharedPtr<FJsonValue>> TakeNames;
        for (const FString& Label : Takes) { TakeNames.Add(MakeShared<FJsonValueString>(Label)); }
        Response->SetArrayField(TEXT("takes"), TakeNames);
        Require(Take.IsEmpty() || Takes.Contains(Take), TEXT("Unknown take, see takes in the response: ") + Take);
        USkeleton* Skeleton = Cast<USkeleton>(LoadExactAsset(String(Request, TEXT("skeleton"))));
        Require(Skeleton != nullptr, TEXT("Animation import requires a saved skeleton"));
        auto* Importer = MeshFactory(Request, true, false, true);
        UFbxImportUI* Settings = Importer->ImportUI;
        Settings->MeshTypeToImport = FBXIT_Animation;
        Settings->OriginalImportType = FBXIT_Animation;
        Settings->bImportMesh = false;
        Settings->bImportAnimations = true;
        Settings->bCreatePhysicsAsset = false;
        Settings->Skeleton = Skeleton;
        auto* Data = Settings->AnimSequenceImportData.Get();
        Data->bUseDefaultSampleRate = false;
        Data->CustomSampleRate = Integer(Request, TEXT("sample_rate"), 0);
        Require(Data->CustomSampleRate >= 0 && Data->CustomSampleRate <= 240, TEXT("Invalid sample rate"));
        Data->AnimationLength = FBXALIT_ExportedTime;
        if (Request->HasField(TEXT("start_frame")) || Request->HasField(TEXT("end_frame")))
        {
            const int32 First = Integer(Request, TEXT("start_frame"), -1);
            const int32 Last = Integer(Request, TEXT("end_frame"), -1);
            Require(First >= 0 && Last > First && Last - First <= 36000, TEXT("Invalid take range"));
            Data->AnimationLength = FBXALIT_SetRange;
            Data->FrameImportRange = FInt32Interval(First, Last);
        }
        Factory = Importer;
    }
    else if (MeshImport || Skeletal)
    {
        Require(!Skeletal || (Combine && !Request->HasField(TEXT("combine_meshes")) &&
            !Request->HasField(TEXT("expected_revisions"))), TEXT("Expected a single skeletal mesh"));
        if (FromFile) { Groups = ReadLodGroups(Copy); }
        if (!Groups.IsEmpty()) { Combine = false; }
        if (Combine) { ValidName(Name); }
        Factory = MeshFactory(Request, Combine, !Groups.IsEmpty(), Skeletal);
    }
    else
    {
        UTextureFactory* TextureFactory = NewObject<UTextureFactory>();
        TextureFactory->bCreateMaterial = false;
        TextureFactory->NoAlpha = false;
        Factory = TextureFactory;
    }
    Factory->SetAssetImportTask(Task);
    UClass* Type = Animation ? UAnimSequence::StaticClass() : Skeletal ? USkeletalMesh::StaticClass() :
        MeshImport ? UStaticMesh::StaticClass() : UTexture2D::StaticClass();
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
    if (Animation) { Primary = SelectTake(Primary, Temp, Take); }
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
        FImportLodGroup Group;
        const bool Grouped = Groups.RemoveAndCopyValue(Asset->GetFName(), Group);
        const FString OutputName = Grouped ? Group.Name : (Combine ? Name : Asset->GetName());
        Item.Package = MeshImport ? Destination / OutputName : Destination;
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
            const FString RevisionKey = Capture ? FString() : Request->HasField(TEXT("expected_revision")) ?
                String(Request, TEXT("expected_revision")) : String(Expected, *Item.Package);
            Require(Capture || RevisionKey == Item.Before, TEXT("Revision conflict: ") + Item.Package);
            MaintenanceFile(FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get(), Item.Package);
            Item.Previous = LoadExactAsset(Item.Package);
            Require(Item.Previous->GetClass() == Type, TEXT("Replacement class mismatch"));
            ++Replaced;
        }
        if (Animation)
        {
            auto* Clip = CastChecked<UAnimSequence>(Asset);
            Require(Clip->GetSkeleton() == LoadExactAsset(String(Request, TEXT("skeleton"))) &&
                Clip->GetPlayLength() > 0 && Clip->GetDataModel() && Clip->GetDataModel()->GetNumBoneTracks() > 0,
                TEXT("Empty animation or incompatible skeleton"));
            if (Clip->AssetImportData) { Clip->AssetImportData->UpdateFilenameOnly(Source); }
            DescribeSequence(Clip, Response);
        }
        else if (Skeletal)
        {
            PrepareSkeletalImport(Outputs, Request, Response, Source, Temp, Materials, UsedSlots);
        }
        else if (UStaticMesh* Mesh = Cast<UStaticMesh>(Asset))
        {
            FStaticMeshCompilingManager::Get().FinishCompilation({Mesh});
            if (Grouped) { ConfigureLods(Mesh, Group.Count, Request); }
            else { Require(!Request->HasField(TEXT("lod_screen_sizes")), TEXT("lod_screen_sizes requires an FBX LodGroup")); }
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
            // NullRHI can defer screen-size resolution until the package is
            // reopened. Use the same engine calculation for previews and saves.
            Mesh->GetRenderData()->ResolveSectionInfo(Mesh);
            DescribeStaticMesh(Mesh, Item.Result);
            Require(Mesh->GetNumLODs() && Mesh->GetNumTriangles(0) > 0, TEXT("Imported mesh is empty"));
        }
        else
        {
            UTexture2D* Texture = CastChecked<UTexture2D>(Asset);
            if (Texture->AssetImportData) { Texture->AssetImportData->UpdateFilenameOnly(Source); }
            Texture->PreEditChange(nullptr);
            Texture->SRGB = UI || Kind == TEXT("color");
            if (UI)
            {
                Texture->CompressionSettings = TC_EditorIcon; // UserInterface2D (RGBA)
                Texture->LODGroup = TEXTUREGROUP_UI;
                Texture->VirtualTextureStreaming = false;
                Texture->MipGenSettings = Mipmaps ? TMGS_SimpleAverage : TMGS_NoMipmaps;
            }
            else
            {
                Texture->CompressionSettings = Texture->SRGB ? TC_Default : Kind == TEXT("normal") ? TC_Normalmap : TC_Masks;
            }
            Texture->bFlipGreenChannel = Flip;
            Texture->CompressionNoAlpha = false;
            Texture->CompressionForceAlpha = Alpha;
            Texture->PostEditChange();
            Require(!UI || (!Texture->VirtualTextureStreaming && Texture->SRGB && Texture->LODGroup == TEXTUREGROUP_UI &&
                Texture->MipGenSettings == (Mipmaps ? TMGS_SimpleAverage : TMGS_NoMipmaps)),
                TEXT("Unreal could not retain the requested UI texture settings"));
            DescribeTexture(Texture, Response);
            Response->SetBoolField(TEXT("has_alpha"), Alpha);
        }
    }
    Require(Groups.IsEmpty(), TEXT("FBX LodGroup did not match an imported mesh"));
    Require(UsedSlots.Num() == Materials->Values.Num(), TEXT("Unknown material slot in materials"));
    Require((Replace == (Replaced > 0)) && (Capture || (Request->HasField(TEXT("expected_revision")) ? Replaced == 1 : Replaced == Expected->Values.Num())),
        TEXT("replace and expected revisions must match existing outputs"));
    Require(GWarn->GetNumErrors() == Errors, TEXT("Errors during import, nothing saved"));
    if (!Dry) { PublishImports(Outputs, Scratch / TEXT("packages"), Response); }
}
#else
static void ReadImportSource(const FString&, const FJson&, const FJson&, TArray<uint8>&, bool = false)
{ throw FFailure{TEXT("File imports require Win64")}; }

static void LoadOperationsFile(const FJson&, const FJson&)
{ throw FFailure{TEXT("operations_file requires Win64")}; }

static void ImportAction(const FString&, const FJson&, const FJson&)
{
    throw FFailure{TEXT("File imports require Win64")};
}
#endif
