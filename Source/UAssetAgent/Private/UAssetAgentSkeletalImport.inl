// The FBX factory always builds a private skeleton. Reuse an existing one only
// when every imported bone is present with the same immediate parent.
static void CheckSkeleton(const FReferenceSkeleton& Bones, const FReferenceSkeleton& Target)
{
    for (int32 I = 0; I < Bones.GetRawBoneNum(); ++I)
    {
        const FName Name = Bones.GetBoneName(I);
        const int32 Index = Target.FindRawBoneIndex(Name);
        const int32 Parent = Bones.GetRawParentIndex(I);
        Require(Index != INDEX_NONE && (Parent == INDEX_NONE ? Target.GetRawParentIndex(Index) == INDEX_NONE :
            Target.GetRawParentIndex(Index) != INDEX_NONE &&
            Target.GetBoneName(Target.GetRawParentIndex(Index)) == Bones.GetBoneName(Parent)),
            TEXT("Incompatible skeleton at bone: ") + Name.ToString());
    }
}

static void PrepareSkeletalImport(TArray<FImportOutput>& Outputs, const FJson& Request, const FJson& Response,
    const FString& Source, const FString& Temp, const FJson& Materials, TSet<FString>& UsedSlots)
{
    auto* Mesh = CastChecked<USkeletalMesh>(Outputs[0].Asset);
    auto* Old = Cast<USkeletalMesh>(Outputs[0].Previous);
    const FString Package = Outputs[0].Package;
    FSkinnedAssetCompilingManager::Get().FinishCompilation({Mesh});
    if (Old) { FSkinnedAssetCompilingManager::Get().FinishCompilation({Old}); }
    Require(Mesh->GetSkeleton() && Mesh->GetRefSkeleton().GetRawBoneNum() && Mesh->GetImportedModel() &&
        Mesh->GetImportedModel()->LODModels.Num() && Mesh->GetImportedModel()->LODModels[0].IndexBuffer.Num(),
        TEXT("Expected skinned FBX geometry and a skeleton"));
    if (Mesh->GetAssetImportData()) { Mesh->GetAssetImportData()->UpdateFilenameOnly(Source); }
    USkeleton* Skeleton = Old ? Old->GetSkeleton() : nullptr;
    if (Request->HasField(TEXT("skeleton")))
    {
        const FString Path = String(Request, TEXT("skeleton"));
        Require(IsProjectContentPath(Path), TEXT("Expected a project skeleton package"));
        Skeleton = Cast<USkeleton>(LoadExactAsset(Path));
        Require(Skeleton != nullptr, TEXT("Expected an existing skeleton"));
    }
    if (Skeleton)
    {
        CheckSkeleton(Mesh->GetRefSkeleton(), Skeleton->GetReferenceSkeleton());
        Mesh->SetSkeleton(Skeleton);
    }
    const bool Physics = Boolean(Request, TEXT("create_physics_asset"));
    if (Physics)
    {
        Require(Mesh->GetPhysicsAsset() && Mesh->GetPhysicsAsset()->SkeletalBodySetups.Num(),
            TEXT("Physics asset generation failed, see warnings"));
    }
    else if (Old && Old->GetPhysicsAsset())
    {
        CheckSkeleton(Old->GetRefSkeleton(), Mesh->GetRefSkeleton());
        Mesh->SetPhysicsAsset(Old->GetPhysicsAsset());
    }
    for (FSkeletalMaterial& Entry : Mesh->GetMaterials())
    {
        const FString Slot = Entry.MaterialSlotName.ToString();
        const FSkeletalMaterial* Previous = Old ? Old->GetMaterials().FindByPredicate(
            [&](const FSkeletalMaterial& Other) { return Other.MaterialSlotName == Entry.MaterialSlotName; }) : nullptr;
        Entry.MaterialInterface = Previous ? Previous->MaterialInterface.Get() : nullptr;
        if (Materials->HasField(Slot))
        {
            Require(!UsedSlots.Contains(Slot), TEXT("Ambiguous material slot: ") + Slot);
            Entry.MaterialInterface = SlotMaterial(String(Materials, *Slot));
            UsedSlots.Add(Slot);
        }
    }
    DescribeSkeletalMesh(Mesh, Response);
    auto AddDependency = [&](UObject* Asset, const TCHAR* Key, const TCHAR* Suffix)
    {
        Require(Asset->GetOutermost()->GetName().StartsWith(Temp + TEXT("/")), TEXT("Unexpected FBX dependency"));
        FImportOutput& Item = Outputs.AddDefaulted_GetRef();
        Item.Asset = Asset;
        Item.Package = Package + Suffix;
        Require(IsProjectContentPath(Item.Package), TEXT("Invalid dependency path"));
        Item.Filename = AssetFilename(Item.Package);
        Require(!FPackageName::DoesPackageExist(Item.Package) && !IFileManager::Get().FileExists(*Item.Filename),
            TEXT("Generated asset already exists: ") + Item.Package);
        Response->SetStringField(Key, Item.Package);
    };
    if (!Skeleton) { AddDependency(Mesh->GetSkeleton(), TEXT("skeleton"), TEXT("_Skeleton")); }
    if (Physics) { AddDependency(Mesh->GetPhysicsAsset(), TEXT("physics_asset"), TEXT("_PhysicsAsset")); }
}
