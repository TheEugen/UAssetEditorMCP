static UObject* CreateReflectedAsset(const FString& Package, const FJson& Request)
{
    const FString ClassPath = String(Request, TEXT("class"));
    UClass* Class = LoadObject<UClass>(nullptr, *ClassPath);
    Require(Class && !Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists) &&
        !Class->IsChildOf(UBlueprint::StaticClass()) && !Class->IsChildOf(UWorld::StaticClass()),
        TEXT("Expected a concrete non-Blueprint asset class"));
    UPackage* Outer = CreatePackage(*Package);
    const FName Name(*FPackageName::GetLongPackageAssetName(Package));
    const EObjectFlags Flags = RF_Public | RF_Standalone | RF_Transactional;
    if (Class->IsChildOf(UBlendSpace::StaticClass()))
    {
        Require(BlendDimensions(Class) > 0, TEXT("Unsupported Blend Space class"));
        const auto Operations = Array(Request, TEXT("operations"), true);
        Require(!Operations.IsEmpty() && String(AsObject(Operations[0]), TEXT("op")) == TEXT("set_blend_space"),
            TEXT("Start with set_blend_space including skeleton, axes and samples"));
        return NewObject<UBlendSpace>(Outer, Class, Name, Flags);
    }
    if (Class == UAnimMontage::StaticClass())
    {
        const FJson Options = Object(Request, TEXT("montage"));
        UAnimSequence* Source = Cast<UAnimSequence>(LoadExactAsset(String(Options, TEXT("sequence"))));
        Require(Source && Source->GetSkeleton() && Source->GetPlayLength() > 0, TEXT("Expected a nonempty sequence with a skeleton"));
        if (Options->HasField(TEXT("skeleton")))
        { Require(LoadExactAsset(String(Options, TEXT("skeleton"))) == Source->GetSkeleton(), TEXT("Montage and source skeletons must match")); }
        const FName Slot(*String(Options, TEXT("slot"), TEXT("DefaultSlot"), false));
        Require(Source->GetSkeleton()->ContainsSlotName(Slot), TEXT("Slot is not registered on the source skeleton"));
        UAnimMontageFactory* Factory = NewObject<UAnimMontageFactory>();
        Factory->SourceAnimation = Source;
        UFactory* BaseFactory = Factory;
        auto* Montage = Cast<UAnimMontage>(BaseFactory->FactoryCreateNew(Class, Outer, Name, Flags, nullptr, GWarn));
        Require(Montage && Montage->SlotAnimTracks.Num() == 1, TEXT("Montage factory failed"));
        Montage->SlotAnimTracks[0].SlotName = Slot;
        return Montage;
    }
    Require(!Request->HasField(TEXT("montage")), TEXT("montage options require the AnimMontage class"));
    if (Class == UFont::StaticClass())
    {
        UFont* Font = NewObject<UFont>(Outer, Class, Name, Flags);
        Font->FontCacheType = EFontCacheType::Runtime;
        return Font;
    }
    if (Class->IsChildOf(UDataAsset::StaticClass()))
    { return NewObject<UDataAsset>(Outer, Class, Name, Flags); }
    IAssetTools& Tools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
    for (UFactory* Factory : Tools.GetNewAssetFactories())
    {
        if (Factory && Factory->CanCreateNew() && Factory->GetSupportedClass() == Class)
        { return Factory->FactoryCreateNew(Class, Outer, Name, Flags, nullptr, GWarn); }
    }
    throw FFailure{TEXT("No headless asset factory for class: ") + ClassPath};
}

static void SaveStandaloneAsset(UObject* Asset, const FString& Package, const FString& Filename,
    const FString& Before, const FJson& Response);

static void DescribeSlotGroups(const USkeleton* Skeleton, const FJson& Response)
{
    TArray<TSharedPtr<FJsonValue>> Groups;
    for (const FAnimSlotGroup& Group : Skeleton->GetSlotGroups())
    {
        FJson Item = MakeShared<FJsonObject>();
        Item->SetStringField(TEXT("group"), Group.GroupName.ToString());
        TArray<TSharedPtr<FJsonValue>> Slots;
        for (const FName Slot : Group.SlotNames) { Slots.Add(MakeShared<FJsonValueString>(Slot.ToString())); }
        Item->SetArrayField(TEXT("slots"), Slots);
        Groups.Add(JsonValue(Item));
    }
    Response->SetArrayField(TEXT("slot_groups"), Groups);
}

static bool EditSlotGroups(UObject* Asset, const FJson& Op)
{
    const FString Kind = String(Op, TEXT("op"));
    if (Kind != TEXT("add_slot_group") && Kind != TEXT("add_slot")) { return false; }
    USkeleton* Skeleton = Cast<USkeleton>(Asset);
    Require(Skeleton != nullptr, Kind + TEXT(" requires a Skeleton"));
    const bool AddGroup = Kind == TEXT("add_slot_group");
    const FString Group = String(Op, TEXT("group"), AddGroup ? FString() : FAnimSlotGroup::DefaultGroupName.ToString(), AddGroup);
    ValidName(Group);
    if (AddGroup) { Require(Skeleton->AddSlotGroupName(FName(*Group)), TEXT("Slot group already exists: ") + Group); return true; }
    const FString Slot = String(Op, TEXT("slot"));
    ValidName(Slot);
    Require(!Skeleton->ContainsSlotName(FName(*Slot)), TEXT("Slot already exists in group ") + Skeleton->GetSlotGroupName(FName(*Slot)).ToString());
    Require(FName(*Group) == FAnimSlotGroup::DefaultGroupName || Skeleton->GetSlotGroups().ContainsByPredicate([&](const FAnimSlotGroup& Entry) { return Entry.GroupName == FName(*Group); }),
        TEXT("Slot group not found, add it first: ") + Group);
    Skeleton->SetSlotGroupName(FName(*Slot), FName(*Group));
    return true;
}

static void ReflectedAssetAction(const FString& Action, const FJson& Request, const FJson& Response)
{
    const FString Package = PackagePath(Request);
    const FString Filename = AssetFilename(Package);
    const bool Create = Action == TEXT("asset_create");
    const bool Inspect = Action == TEXT("asset_inspect");
    FString Before;
    UObject* Asset;
    if (Create)
    {
        Require(!FPackageName::DoesPackageExist(Package), TEXT("Asset already exists"));
        Asset = CreateReflectedAsset(Package, Request);
    }
    else
    {
        Before = Revision(Filename);
        Response->SetStringField(TEXT("revision"), Before);
        if (!Inspect) { Require(String(Request, TEXT("expected_revision")) == Before, TEXT("Revision conflict")); }
        Asset = LoadExactAsset(Package);
    }
    Require(Asset && Asset->IsAsset() && Asset->GetOutermost()->GetName() == Package &&
        !Asset->IsA<UBlueprint>() && !Asset->IsA<UObjectRedirector>() && !Asset->IsA<UWorld>(),
        TEXT("Expected a standalone non-Blueprint asset"));
    if (!Inspect && !Create && Array(Request, TEXT("operations")).ContainsByPredicate([](const TSharedPtr<FJsonValue>& Value)
        { return IsTypeDefinitionOperation(String(AsObject(Value), TEXT("op"))); }))
    { EditTypeDefinitionAction(Asset, Request, Response); return; }
    IUAssetAgentNiagara* Niagara = nullptr;
    if (const UClass* System = FindObject<UClass>(nullptr, TEXT("/Script/Niagara.NiagaraSystem")); System && Asset->IsA(System))
    {
        Niagara = FModuleManager::LoadModulePtr<IUAssetAgentNiagara>(TEXT("UAssetAgentNiagara"));
        Require(Niagara != nullptr, TEXT("Could not load the Niagara editing module"));
    }
    const auto Describe = [&]
    {
        Response->SetStringField(TEXT("class"), Asset->GetClass()->GetPathName());
        if (Niagara) { Niagara->Describe(Asset, *Response); }
        if (UStaticMesh* Mesh = Cast<UStaticMesh>(Asset)) { DescribeStaticMesh(Mesh, Response); }
        if (USkeletalMesh* Mesh = Cast<USkeletalMesh>(Asset)) { DescribeSkeletalMesh(Mesh, Response); }
        if (UTexture2D* Texture = Cast<UTexture2D>(Asset)) { DescribeTexture(Texture, Response); }
        if (UFontFace* Face = Cast<UFontFace>(Asset)) { DescribeFontFace(Face, Response); }
        if (UFont* Font = Cast<UFont>(Asset)) { DescribeFont(Font, Response); }
        if (USkeleton* Skeleton = Cast<USkeleton>(Asset)) { DescribeSlotGroups(Skeleton, Response); }
        if (UAnimSequence* Sequence = Cast<UAnimSequence>(Asset)) { DescribeSequence(Sequence, Response); }
        if (UBlendSpace* Space = Cast<UBlendSpace>(Asset)) { DescribeBlendSpace(Space, Request, Response); }
        if (UAnimSequenceBase* Clip = Cast<UAnimSequenceBase>(Asset)) { DescribeNotifies(Clip, Response); }
        if (UAnimMontage* Montage = Cast<UAnimMontage>(Asset))
        {
            FJson Description = MakeShared<FJsonObject>();
            Description->SetStringField(TEXT("skeleton"), GetPathNameSafe(Montage->GetSkeleton()));
            Description->SetBoolField(TEXT("root_motion"), Montage->HasRootMotion());
            Description->SetNumberField(TEXT("length"), Montage->GetPlayLength());
            TArray<TSharedPtr<FJsonValue>> Sections;
            for (const FCompositeSection& Section : Montage->CompositeSections)
            {
                FJson Entry = MakeShared<FJsonObject>();
                Entry->SetStringField(TEXT("name"), Section.SectionName.ToString());
                Entry->SetNumberField(TEXT("time"), Section.GetTime());
                Entry->SetStringField(TEXT("next"), Section.NextSectionName.ToString());
                Sections.Add(JsonValue(Entry));
            }
            Description->SetArrayField(TEXT("sections"), Sections);
            Description->SetNumberField(TEXT("blend_in"), Montage->BlendIn.GetBlendTime());
            Description->SetNumberField(TEXT("blend_out"), Montage->BlendOut.GetBlendTime());
            TArray<TSharedPtr<FJsonValue>> Tracks;
            for (const FSlotAnimationTrack& Track : Montage->SlotAnimTracks)
            {
                FJson Slot = MakeShared<FJsonObject>();
                Slot->SetStringField(TEXT("slot"), Track.SlotName.ToString());
                TArray<TSharedPtr<FJsonValue>> Segments, Details;
                for (const FAnimSegment& Segment : Track.AnimTrack.AnimSegments)
                {
                    Segments.Add(MakeShared<FJsonValueString>(GetPathNameSafe(Segment.GetAnimReference())));
                    FJson Entry = MakeShared<FJsonObject>();
                    Entry->SetStringField(TEXT("clip"), Segment.GetAnimReference() ?
                        Segment.GetAnimReference()->GetOutermost()->GetName() : FString());
                    Entry->SetNumberField(TEXT("position"), Segment.StartPos);
                    Entry->SetNumberField(TEXT("start"), Segment.AnimStartTime);
                    Entry->SetNumberField(TEXT("end"), Segment.AnimEndTime);
                    Entry->SetNumberField(TEXT("rate"), Segment.AnimPlayRate);
                    Entry->SetNumberField(TEXT("loops"), Segment.LoopingCount);
                    Details.Add(JsonValue(Entry));
                }
                Slot->SetArrayField(TEXT("segments"), Details);
                Slot->SetArrayField(TEXT("sequences"), Segments);
                Tracks.Add(JsonValue(Slot));
            }
            Description->SetArrayField(TEXT("tracks"), Tracks);
            Response->SetObjectField(TEXT("montage"), Description);
        }
        if (IsInputMappingContext(Asset)) { FContextBindings(Asset).Describe(Response); }
        Response->SetObjectField(TEXT("properties"), DescribeEditableProperties(Asset));
        DescribeTypeDefinition(Asset, Response);
        FJson Slots = DescribeOwnedSlots(Asset);
        if (!Slots->Values.IsEmpty()) { Response->SetObjectField(TEXT("subobjects"), Slots); }
    };
    if (Inspect) { Describe(); return; }

    const bool DryRun = Boolean(Request, TEXT("dry_run"), true);
    Response->SetBoolField(TEXT("dry_run"), DryRun);
    Asset->Modify();
    if (Create && Request->HasField(TEXT("properties")))
    {
        FJson Initial = Object(Request, TEXT("properties"));
        for (const auto& Pair : Initial->Values)
        {
            FJson Op = MakeShared<FJsonObject>();
            Op->SetStringField(TEXT("op"), TEXT("set_property"));
            Op->SetStringField(TEXT("property"), Pair.Key);
            Op->SetField(TEXT("value"), Pair.Value);
            EditAssetProperty(Asset, Op);
        }
    }
    const auto Operations = Array(Request, TEXT("operations"), !Create);
    Require(Operations.Num() <= 1000, TEXT("At most 1000 asset operations per batch"));
    bool EditedOwnedObjects = false;
    bool CompileNiagara = false;
    for (int32 I = 0; I < Operations.Num(); ++I)
    {
        Response->SetNumberField(TEXT("operation_index"), I);
        FJson Op = AsObject(Operations[I]);
        const FString Kind = String(Op, TEXT("op"));
        if (Kind == TEXT("repair_niagara_interface") || Kind == TEXT("recompile_niagara_system"))
        {
            Require(Niagara != nullptr, TEXT("Expected a Niagara system"));
            if (Kind == TEXT("repair_niagara_interface"))
            {
                FString Error;
                UObject* Interface = Niagara->RepairInterface(Asset, FName(*String(Op, TEXT("parameter"))), Error);
                Require(Interface != nullptr, Error);
                if (Op->HasField(TEXT("properties")))
                {
                    for (const auto& Field : Object(Op, TEXT("properties"))->Values)
                    {
                        FJson Edit = MakeShared<FJsonObject>();
                        Edit->SetStringField(TEXT("op"), TEXT("set_property"));
                        Edit->SetStringField(TEXT("property"), Field.Key);
                        Edit->SetField(TEXT("value"), Field.Value);
                        EditAssetProperty(Interface, Edit, false);
                    }
                }
            }
            CompileNiagara = true;
        }
        else if (Kind == TEXT("set_material_slot")) { SetMaterialSlot(Asset, Op); }
        else if (Kind == TEXT("set_socket") || Kind == TEXT("remove_socket")) { EditMeshSocket(Asset, Op); }
        else if (Kind == TEXT("regenerate_lods"))
        {
            Require(!Create, TEXT("regenerate_lods requires an existing mesh"));
            RegenerateMeshLods(Asset, Op);
        }
        else if (Kind == TEXT("add_input_binding") || Kind == TEXT("edit_input_binding") || Kind == TEXT("remove_input_binding"))
        { FContextBindings(Asset).Edit(Op); }
        else if (Kind == TEXT("add_table_row") || Kind == TEXT("patch_table_row"))
        { EditTableRow(Asset, Op, Response); }
        else if (IsOwnedObjectOperation(Kind))
        {
            EditOwnedObject(Asset, Op);
            EditedOwnedObjects = true;
        }
        else if (Kind == TEXT("set_blend_space")) { SetBlendSpace(Cast<UBlendSpace>(Asset), Op); }
        else if (!EditFont(Asset, Op) && !EditSlotGroups(Asset, Op) && !EditAnimation(Asset, Op, Response)) { EditAssetProperty(Asset, Op); }
    }
    Response->RemoveField(TEXT("operation_index"));
    if (EditedOwnedObjects) { ValidateOwnedObjectEdits(Asset, Response); }
    if (CompileNiagara)
    {
        const bool Valid = Niagara->CompileSystem(Asset);
        Response->SetBoolField(TEXT("niagara_compiled"), Valid);
        Require(Valid, TEXT("Niagara failed system compilation or validation"));
    }
    Describe();
    if (DryRun) { return; }
    SaveStandaloneAsset(Asset, Package, Filename, Before, Response);
}

static void SaveStandaloneAsset(UObject* Asset, const FString& Package, const FString& Filename,
    const FString& Before, const FJson& Response)
{
    if (Before.IsEmpty())
    {
        Require(!FPackageName::DoesPackageExist(Package), TEXT("Target appeared during request"));
        Require(IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true), TEXT("Cannot create asset directory"));
    }
    else
    {
        IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
        Registry.ScanFilesSynchronous({Filename}, true);
        MaintenanceFile(Registry, Package);
        BackupMaintenance({{Package, Before}}, Response);
        Require(Revision(Filename) == Before, TEXT("Asset changed during request"));
    }
    FSavePackageArgs Save;
    Save.TopLevelFlags = RF_Public | RF_Standalone;
    if (!WorkerStage.IsEmpty())
    {
        Response->SetStringField(TEXT("revision"), StageWrite(Response, Package, Filename, Before, FString(),
            Asset->GetOutermost(), Asset));
        return;
    }
    Response->SetBoolField(TEXT("save_attempted"), true);
    Require(UPackage::SavePackage(Asset->GetOutermost(), Asset, *Filename, Save), TEXT("Could not save asset"));
    Response->SetBoolField(TEXT("saved"), true);
    Response->SetStringField(TEXT("revision"), Revision(Filename));
}
