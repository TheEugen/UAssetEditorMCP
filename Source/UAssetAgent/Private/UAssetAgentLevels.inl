static FString LevelFilename(const FString& Package)
{
    return FPaths::ConvertRelativePathToFull(
        FPackageName::LongPackageNameToFilename(Package, FPackageName::GetMapPackageExtension()));
}

static FString LevelRevision(const FString& MapFile, const FString& ExternalDirectory)
{
    TArray<FString> Files;
    IFileManager::Get().FindFilesRecursive(Files, *ExternalDirectory, TEXT("*.uasset"), true, false);
    Files.Sort();
    FSHA1 Hash;
    const auto Add = [&Hash](const FString& Value)
    {
        const FTCHARToUTF8 Bytes(*Value);
        Hash.Update(reinterpret_cast<const uint8*>(Bytes.Get()), Bytes.Length());
    };
    Add(Revision(MapFile));
    for (const FString& File : Files)
    {
        Add(File);
        Add(Revision(File));
    }
    Hash.Final();
    uint8 Bytes[20];
    Hash.GetHash(Bytes);
    return BytesToHex(Bytes, 20).ToLower();
}

static bool EditableInstanceProperty(const FProperty* Property)
{
    return Property && Property->HasAnyPropertyFlags(CPF_Edit) &&
        !Property->HasAnyPropertyFlags(CPF_Transient | CPF_EditConst | CPF_DisableEditOnInstance) &&
        Property->GetFName() != GET_MEMBER_NAME_CHECKED(AActor, Tags);
}

static TArray<TSharedPtr<FJsonValue>> LevelStrings(const TArray<FString>& Strings)
{
    TArray<TSharedPtr<FJsonValue>> Values;
    for (const FString& Value : Strings) { Values.Add(MakeShared<FJsonValueString>(Value)); }
    return Values;
}

static TArray<TSharedPtr<FJsonValue>> LevelVector(double X, double Y, double Z)
{
    return {MakeShared<FJsonValueNumber>(X), MakeShared<FJsonValueNumber>(Y), MakeShared<FJsonValueNumber>(Z)};
}

static FVector LevelVector(const FJson& Json, const TCHAR* Field, const FVector& Default)
{
    if (!Json->HasField(Field)) { return Default; }
    const auto Values = Array(Json, Field, true);
    double Components[3];
    Require(Values.Num() == 3, FString(Field) + TEXT(" must contain three numbers"));
    for (int32 Index = 0; Index < 3; ++Index)
    {
        Require(Values[Index]->TryGetNumber(Components[Index]) && FMath::IsFinite(Components[Index]),
            FString(Field) + TEXT(" must contain three finite numbers"));
    }
    return FVector(Components[0], Components[1], Components[2]);
}

static FJson DescribeLevelTransform(const AActor* Actor)
{
    const FVector Location = Actor->GetActorLocation();
    const FRotator Rotation = Actor->GetActorRotation();
    const FVector Scale = Actor->GetActorScale3D();
    FJson Transform = MakeShared<FJsonObject>();
    Transform->SetArrayField(TEXT("location"), LevelVector(Location.X, Location.Y, Location.Z));
    Transform->SetArrayField(TEXT("rotation"), LevelVector(Rotation.Pitch, Rotation.Yaw, Rotation.Roll));
    Transform->SetArrayField(TEXT("scale"), LevelVector(Scale.X, Scale.Y, Scale.Z));
    return Transform;
}

#include "UAssetAgentVolumes.inl"

static FJson DescribeLevelActor(AActor* Actor)
{
    FJson Item = MakeShared<FJsonObject>();
    Item->SetStringField(TEXT("guid"), Guid(Actor->GetActorGuid()));
    Item->SetStringField(TEXT("name"), Actor->GetName());
    Item->SetStringField(TEXT("label"), Actor->GetActorLabel());
    Item->SetStringField(TEXT("class"), Actor->GetClass()->GetPathName());
    Item->SetStringField(TEXT("package"), Actor->GetPackage()->GetName());
    Item->SetObjectField(TEXT("transform"), DescribeLevelTransform(Actor));
    DescribeVolume(Actor, Item);
    TArray<FString> Tags;
    for (FName Tag : Actor->Tags) { Tags.Add(Tag.ToString()); }
    Item->SetArrayField(TEXT("tags"), LevelStrings(Tags));
    FJson Overrides = MakeShared<FJsonObject>();
    UObject* Defaults = Actor->GetClass()->GetDefaultObject();
    TSet<FString> References;
    for (TFieldIterator<FProperty> It(Actor->GetClass()); It; ++It)
    {
        if (!EditableInstanceProperty(*It)) { continue; }
        if (!It->Identical_InContainer(Actor, Defaults))
        {
            FString Value;
            It->ExportText_InContainer(0, Value, Actor, Actor, Actor, PPF_None);
            Overrides->SetStringField(It->GetName(), Value);
        }
        if (const FSoftObjectProperty* Soft = CastField<FSoftObjectProperty>(*It))
        {
            const FSoftObjectPtr* Value = Soft->ContainerPtrToValuePtr<FSoftObjectPtr>(Actor);
            if (!Value->IsNull()) { References.Add(Value->ToSoftObjectPath().ToString()); }
        }
    }
    TArray<UObject*> Objects;
    FReferenceFinder Finder(Objects, nullptr, false, true, false, true);
    Finder.FindReferences(Actor);
    for (UActorComponent* Component : Actor->GetComponents())
    {
        if (IsValid(Component)) { Finder.FindReferences(Component); }
    }
    for (const UObject* Object : Objects)
    {
        if (const UClass* Class = Cast<UClass>(Object))
        {
            if (Class->ClassGeneratedBy) { References.Add(Class->ClassGeneratedBy->GetPathName()); }
        }
        else if (Object->IsAsset()) { References.Add(Object->GetPathName()); }
    }
    TArray<FString> SortedReferences = References.Array();
    SortedReferences.Sort();
    Item->SetObjectField(TEXT("instance_properties"), Overrides);
    Item->SetArrayField(TEXT("referenced_assets"), LevelStrings(SortedReferences));
    return Item;
}

// Large batches select thousands of actors, so look them up by name, label and GUID.
class FLevelActorIndex
{
    TMap<FString, TArray<AActor*>> Entries;
    TMap<AActor*, TArray<FString>> Keys;

public:
    void Add(AActor* Actor)
    {
        TArray<FString>& Own = Keys.Add(Actor);
        Own.Add(Actor->GetName());
        Own.AddUnique(Actor->GetActorLabel());
        Own.Add(Actor->GetActorGuid().ToString(EGuidFormats::Digits));
        for (const FString& Key : Own) { Entries.FindOrAdd(Key).AddUnique(Actor); }
    }

    void Remove(AActor* Actor)
    {
        TArray<FString> Own;
        Keys.RemoveAndCopyValue(Actor, Own);
        for (const FString& Key : Own) { Entries.FindChecked(Key).Remove(Actor); }
    }

    AActor* Select(const FString& Selector) const
    {
        // Look up names first. A 22-letter name such as GD_Landmark_PirateKing also parses as a short GUID.
        const TArray<AActor*>* Actors = Entries.Find(Selector);
        FGuid ActorGuid;
        if (!Actors && FGuid::Parse(Selector, ActorGuid)) { Actors = Entries.Find(ActorGuid.ToString(EGuidFormats::Digits)); }
        AActor* Found = nullptr;
        if (Actors)
        {
            for (AActor* Actor : *Actors)
            {
                if (!IsValid(Actor)) { continue; }
                Require(Found == nullptr, TEXT("Actor selector is ambiguous; use its GUID: ") + Selector);
                Found = Actor;
            }
        }
        Require(Found != nullptr, TEXT("Actor not found: ") + Selector);
        return Found;
    }
};

struct FLevelScope
{
    FScopedEditorWorld Scope;
    UWorld* World = nullptr;
    ULevel* Level = nullptr;
    UWorldPartition* Partition = nullptr;
    FWorldPartitionHelpers::FForEachActorWithLoadingResult LoadedActors;

    FLevelScope(const FString& Package, const UWorld::InitializationValues& Init) : Scope{FStringView(Package), Init}
    {
        World = Scope.GetWorld();
        Require(World && World->PersistentLevel, TEXT("Could not open level: ") + Package);
        Level = World->PersistentLevel;
        Partition = World->GetWorldPartition();
        if (!Partition) { return; }
        FWorldPartitionHelpers::FForEachActorWithLoadingParams Params;
        Params.bKeepReferences = true;
        FWorldPartitionHelpers::ForEachActorWithLoading(Partition, [](const FWorldPartitionActorDescInstance* Desc)
        {
            Require(IsValid(Desc->GetActor()), TEXT("Could not load external actor: ") + Desc->GetActorPackage().ToString());
            return true;
        }, Params, LoadedActors);
    }
};

// Every index refers to the array before the operation. The actor is notified once, so construction reruns once.
static void EditActorArray(AActor* Actor, const FJson& Op, const FJson& Result)
{
    const FString Name = String(Op, TEXT("property"));
    auto* Field = FindFProperty<FArrayProperty>(Actor->GetClass(), FName(*Name));
    Require(Field && EditableInstanceProperty(Field) &&
        !Field->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference),
        TEXT("Editable instance array not found: ") + Name);
    FScriptArrayHelper Before(Field, Field->ContainerPtrToValuePtr<void>(Actor));
    const int32 Count = Before.Num();
    void* Memory = FMemory::Malloc(Field->GetSize(), Field->GetMinAlignment());
    Field->InitializeValue(Memory);
    ON_SCOPE_EXIT { Field->DestroyValue(Memory); FMemory::Free(Memory); };
    Field->CopyCompleteValue(Memory, Field->ContainerPtrToValuePtr<void>(Actor));
    FScriptArrayHelper Items(Field, Memory);
    TSet<int32> Changed;
    for (const auto& Value : Array(Op, TEXT("set")))
    {
        const FJson Edit = AsObject(Value);
        const int32 Index = Integer(Edit, TEXT("index"), INDEX_NONE);
        Require(Items.IsValidIndex(Index), FString::Printf(TEXT("%s has %d elements, no index %d"), *Name, Count, Index));
        FProperty* Target = Field->Inner;
        void* Address = Items.GetRawPtr(Index);
        TArray<FString> Parts;
        String(Edit, TEXT("field"), FString(), false).ParseIntoArray(Parts, TEXT("."), false);
        for (const FString& Part : Parts)
        {
            const auto* Struct = CastField<FStructProperty>(Target);
            Target = Struct ? FindFProperty<FProperty>(Struct->Struct, FName(*Part)) : nullptr;
            Require(Target && Target->HasAnyPropertyFlags(CPF_Edit) && Target->ArrayDim == 1, TEXT("Editable element field not found: ") + Part);
            Address = Target->ContainerPtrToValuePtr<void>(Address);
        }
        const FString Text = ValueString(Edit, TEXT("value"));
        const TCHAR* End = Target->ImportText_Direct(*Text, Address, Actor, PPF_None);
        Require(End && FString(End).TrimStartAndEnd().IsEmpty(), TEXT("Invalid Unreal property text: ") + Text.Left(200));
        Changed.Add(Index);
    }
    TSet<int32> Removed;
    for (const auto& Value : Array(Op, TEXT("remove")))
    {
        int32 Index = INDEX_NONE;
        Require(Value->TryGetNumber(Index) && Items.IsValidIndex(Index) && !Changed.Contains(Index) && !Removed.Contains(Index),
            FString::Printf(TEXT("Invalid, repeated or edited index in remove: %d"), Index));
        Removed.Add(Index);
    }
    Require(!Changed.IsEmpty() || !Removed.IsEmpty(), TEXT("edit_actor_array requires set or remove"));
    TArray<int32> Sorted = Removed.Array();
    Sorted.Sort([](int32 A, int32 B) { return A > B; });
    for (const int32 Index : Sorted) { Items.RemoveValues(Index); }
    Actor->Modify();
    Actor->PreEditChange(Field);
    Field->CopyCompleteValue(Field->ContainerPtrToValuePtr<void>(Actor), Memory);
    FPropertyChangedEvent Event(Field, EPropertyChangeType::ValueSet);
    Actor->PostEditChangeProperty(Event);
    Result->SetNumberField(TEXT("elements_changed"), Changed.Num());
    Result->SetNumberField(TEXT("elements_removed"), Removed.Num());
    Result->SetNumberField(TEXT("elements"), Count - Removed.Num());
}

static void MoveLevelActor(AActor* Actor, const FLevelActorIndex& Index, const FJson& Op, const FJson& Result,
    TMap<UPackage*, UObject*>& Changes)
{
    Require(Op->HasField(TEXT("location")) || Op->HasField(TEXT("rotation")) || Op->HasField(TEXT("scale")),
        TEXT("set_actor_transform requires location, rotation or scale"));
    USceneComponent* Root = Actor->GetRootComponent();
    Require(Root != nullptr, TEXT("Actor has no root component: ") + Actor->GetName());
    const FTransform Current = Actor->GetActorTransform();
    FTransform Transform = Current;
    Transform.SetLocation(LevelVector(Op, TEXT("location"), Current.GetLocation()));
    Transform.SetScale3D(LevelVector(Op, TEXT("scale"), Current.GetScale3D()));
    if (Op->HasField(TEXT("rotation")))
    {
        const FVector Rotation = LevelVector(Op, TEXT("rotation"), FVector::ZeroVector);
        Transform.SetRotation(FRotator(Rotation.X, Rotation.Y, Rotation.Z).Quaternion());
    }
    TArray<AActor*> Dependencies;
    for (const auto& Value : Array(Op, TEXT("rerun_construction")))
    {
        FString Selector;
        Require(Value->TryGetString(Selector) && !Selector.IsEmpty(), TEXT("rerun_construction requires actor selectors"));
        AActor* Dependency = Index.Select(Selector);
        if (Dependency != Actor) { Dependencies.AddUnique(Dependency); }
    }
    Actor->Modify();
    Root->Modify();
    Actor->SetActorTransform(Transform, false, nullptr, ETeleportType::TeleportPhysics);
    Require(Actor->GetActorTransform().Equals(Transform), TEXT("Could not set the actor's world transform: ") + Actor->GetName());
    // Unreal's completed editor move reruns construction and restores component instance data.
    Actor->PostEditMove(true);
    TArray<TSharedPtr<FJsonValue>> Rerun;
    for (AActor* Dependency : Dependencies)
    {
        Require(IsValid(Dependency), TEXT("Construction invalidated a dependent actor"));
        Dependency->Modify();
        Dependency->RerunConstructionScripts();
        Require(IsValid(Dependency), TEXT("Dependent actor is no longer valid after construction"));
        Changes.Add(Dependency->GetPackage(), Dependency);
        FJson Item = MakeShared<FJsonObject>();
        Item->SetStringField(TEXT("guid"), Guid(Dependency->GetActorGuid()));
        Item->SetObjectField(TEXT("transform"), DescribeLevelTransform(Dependency));
        Rerun.Add(JsonValue(Item));
    }
    Require(IsValid(Actor) && Actor->GetActorTransform().Equals(Transform),
        TEXT("Construction changed the requested world transform"));
    Result->SetObjectField(TEXT("transform"), DescribeLevelTransform(Actor));
    Result->SetArrayField(TEXT("rerun_construction"), Rerun);
}

static UClass* LevelActorClass(const FJson& Op, const FJson& Result)
{
    const FString Path = String(Op, TEXT("class"));
    UClass* Class = LoadObject<UClass>(nullptr, *Path);
    Require(Class && Class->IsChildOf(AActor::StaticClass()) &&
        !Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists),
        TEXT("Expected a concrete actor class: ") + Path);
    if (UBlueprint* Blueprint = Cast<UBlueprint>(Class->ClassGeneratedBy))
    {
        Require(Compile(Blueprint, Result), TEXT("Actor Blueprint failed to compile: ") + Path);
        return Blueprint->GeneratedClass;
    }
    return Class;
}

static void CopyLevelActorOverrides(AActor* Old, AActor* New, const FJson& Result)
{
    UObject* Defaults = Old->GetClass()->GetDefaultObject();
    TArray<FString> Copied;
    TArray<FString> Skipped;
    for (TFieldIterator<FProperty> It(Old->GetClass()); It; ++It)
    {
        if (!EditableInstanceProperty(*It) ||
            It->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference) ||
            It->Identical_InContainer(Old, Defaults)) { continue; }
        FProperty* Target = FindFProperty<FProperty>(New->GetClass(), It->GetFName());
        if (EditableInstanceProperty(Target) && Target->SameType(*It) && Target->ArrayDim == It->ArrayDim)
        {
            Target->CopyCompleteValue_InContainer(New, Old);
            Copied.Add(It->GetName());
        }
        else { Skipped.Add(It->GetName()); }
    }
    Result->SetArrayField(TEXT("copied_properties"), LevelStrings(Copied));
    Result->SetArrayField(TEXT("skipped_properties"), LevelStrings(Skipped));
}

static void ReplaceLevelActorReferences(ULevel* Level, const TArray<AActor*>& Actors,
    const TMap<AActor*, AActor*>& Replacements, TMap<UPackage*, UObject*>& Changes)
{
    const auto IsReplaced = [&](UObject* Object)
    {
        AActor* Actor = Cast<AActor>(Object);
        if (!Actor) { Actor = Object->GetTypedOuter<AActor>(); }
        return Actor && Replacements.Contains(Actor);
    };
    const auto ReplaceIn = [&](UObject* Root)
    {
        FArchiveReplaceObjectRef<AActor> Archive(Root, Replacements, EArchiveReplaceObjectFlags::IgnoreOuterRef |
            EArchiveReplaceObjectFlags::IgnoreArchetypeRef | EArchiveReplaceObjectFlags::TrackReplacedReferences);
        for (const auto& Entry : Archive.GetReplacedReferences())
        {
            UObject* Object = Entry.Key;
            if (IsReplaced(Object) || Object->HasAnyFlags(RF_Transient)) { continue; }
            for (const FProperty* Property : Entry.Value)
            {
                if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
                {
                    for (const auto& Pair : Replacements)
                    {
                        Require(!Pair.Value || Pair.Value->IsA(ObjectProperty->PropertyClass),
                            TEXT("Incompatible actor reference: ") + Object->GetPathName() + TEXT(".") + Property->GetName());
                    }
                }
            }
            AActor* Owner = Cast<AActor>(Object);
            if (!Owner) { Owner = Object->GetTypedOuter<AActor>(); }
            Changes.FindOrAdd(Object->GetPackage(), Owner);
        }
    };
    ReplaceIn(Level);
    for (const auto& Pair : Replacements) { if (Pair.Value) { ReplaceIn(Pair.Value); } }
    for (AActor* Actor : Actors)
    {
        if (IsValid(Actor) && !Replacements.Contains(Actor) && Actor->GetExternalPackage()) { ReplaceIn(Actor); }
    }
}

struct FLevelWrite
{
    UPackage* Package = nullptr;
    UObject* Top = nullptr;
    FString Filename;
    FString Backup;
    bool Delete = false;
};

static void SaveLevelChanges(const FString& MapFile, const FString& ExternalDirectory, const FString& Before,
    const TMap<UPackage*, UObject*>& Changes, const TSet<UPackage*>& Deletions, UWorld* World, const FJson& Response)
{
    IFileManager& Files = IFileManager::Get();
    const FString BackupRoot = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectSavedDir(),
        TEXT("UAssetAgent/Backups"), FGuid::NewGuid().ToString(EGuidFormats::Digits)));
    TArray<FLevelWrite> Writes;
    FJson Backups = MakeShared<FJsonObject>();
    for (const auto& Change : Changes)
    {
        const FString Package = Change.Key->GetName();
        const bool IsMap = Change.Key == World->GetPackage();
        const FString Filename = IsMap ? MapFile : AssetFilename(Package);
        Require(IsMap || FPaths::IsUnderDirectory(Filename, ExternalDirectory), TEXT("Unexpected changed package: ") + Package);
        Require(!Files.IsReadOnly(*Filename) &&
            !Files.FileExists(*FPaths::ChangeExtension(Filename, TEXT("uexp"))) &&
            !Files.FileExists(*FPaths::ChangeExtension(Filename, TEXT("ubulk"))),
            TEXT("Package is read-only or split: ") + Package);
        const FString Backup = Files.FileExists(*Filename) ?
            FPaths::Combine(BackupRoot, Package.Mid(1) + FPaths::GetExtension(Filename, true)) : FString();
        if (!Backup.IsEmpty())
        {
            Require(Files.MakeDirectory(*FPaths::GetPath(Backup), true) &&
                Files.Copy(*Backup, *Filename, false) == COPY_OK, TEXT("Cannot back up package: ") + Package);
            Backups->SetStringField(Package, Backup);
        }
        Writes.Add({Change.Key, IsMap ? World : Change.Value, Filename, Backup, Deletions.Contains(Change.Key)});
    }
    Response->SetObjectField(TEXT("backups"), Backups);
    Require(LevelRevision(MapFile, ExternalDirectory) == Before, TEXT("Level or external actors changed during the request"));
    Writes.Sort([](const FLevelWrite& A, const FLevelWrite& B) { return A.Filename < B.Filename; });
    if (!WorkerStage.IsEmpty())
    {
        for (const auto& Write : Writes)
        {
            const FString Old = Write.Backup.IsEmpty() ? FString() : Revision(Write.Backup);
            if (Write.Delete && Old.IsEmpty()) { continue; }
            StageWrite(Response, Write.Package->GetName(), Write.Filename, Old, FString(),
                Write.Delete ? nullptr : Write.Package, Write.Top, Write.Package == World->GetPackage() ? RF_Standalone : RF_NoFlags);
        }
        return;
    }
    TArray<FString> Changed;
    for (int32 Index = 0; Index < Writes.Num(); ++Index)
    {
        const FLevelWrite& Write = Writes[Index];
        if (Write.Delete) { ResetLoaders(Write.Package); }
        FSavePackageArgs Save;
        Save.TopLevelFlags = Write.Package == World->GetPackage() ? RF_Standalone : RF_NoFlags;
        Save.SaveFlags = SAVE_NoError;
        const bool Success = Write.Delete ? !Files.FileExists(*Write.Filename) || Files.Delete(*Write.Filename, true) :
            UPackage::SavePackage(Write.Package, Write.Top, *Write.Filename, Save);
        if (!Success)
        {
            TArray<FString> Unrestored;
            for (int32 Restore = Index; Restore >= 0; --Restore)
            {
                const FLevelWrite& Previous = Writes[Restore];
                const bool Restored = Previous.Backup.IsEmpty() ?
                    !Files.FileExists(*Previous.Filename) || Files.Delete(*Previous.Filename, true) :
                    Files.Copy(*Previous.Filename, *Previous.Backup, true) == COPY_OK;
                if (!Restored) { Unrestored.Add(Previous.Package->GetName()); }
            }
            Response->SetArrayField(TEXT("rollback_failures"), LevelStrings(Unrestored));
            Require(false, TEXT("Cannot write level package: ") + Write.Package->GetName());
        }
        Changed.Add(Write.Package->GetName());
    }
    Response->SetArrayField(TEXT("changed_packages"), LevelStrings(Changed));
    Response->SetBoolField(TEXT("saved"), !Writes.IsEmpty());
    Response->SetStringField(TEXT("revision"), LevelRevision(MapFile, ExternalDirectory));
}

static void LevelAction(const FJson& Request, const FJson& Response, bool Apply)
{
    const FString Package = PackagePath(Request);
    const FString MapFile = LevelFilename(Package);
    const FString ExternalDirectory = FPaths::ConvertRelativePathToFull(
        FPackageName::LongPackageNameToFilename(ULevel::GetExternalActorsPath(Package)));
    const FString Before = LevelRevision(MapFile, ExternalDirectory);
    Response->SetStringField(TEXT("asset"), Package);
    Response->SetStringField(TEXT("revision"), Before);
    const bool DryRun = Boolean(Request, TEXT("dry_run"), true);
    TArray<TSharedPtr<FJsonValue>> Operations;
    if (Apply)
    {
        Require(String(Request, TEXT("expected_revision")) == Before, TEXT("Revision conflict"));
        Operations = Array(Request, TEXT("operations"), true);
        CheckOperationCount(Request, Operations.Num());
        Response->SetBoolField(TEXT("dry_run"), DryRun);
    }
    const UWorld::InitializationValues Init = UWorld::InitializationValues().RequiresHitProxies(false)
        .ShouldSimulatePhysics(false).EnableTraceCollision(false).CreateNavigation(false).CreateAISystem(false)
        .AllowAudioPlayback(false);
    FLevelScope Scope(Package, Init);
    UWorld* World = Scope.World;
    ULevel* Level = Scope.Level;
    Response->SetBoolField(TEXT("world_partition"), Scope.Partition != nullptr);
    TArray<AActor*> Actors;
    for (AActor* Actor : Level->Actors)
    {
        if (IsValid(Actor) && Actor->IsUserManaged() && !Actor->HasAnyFlags(RF_Transient)) { Actors.Add(Actor); }
    }
    if (!Apply)
    {
        Actors.Sort([](const AActor& A, const AActor& B) { return A.GetName() < B.GetName(); });
        const FString Search = String(Request, TEXT("search"), FString(), false);
        TArray<TSharedPtr<FJsonValue>> Items;
        for (AActor* Actor : Actors)
        {
            if (Search.IsEmpty() || Actor->GetName().Contains(Search) || Actor->GetActorLabel().Contains(Search) ||
                Actor->GetClass()->GetPathName().Contains(Search) || Guid(Actor->GetActorGuid()) == Search)
            { Items.Add(JsonValue(DescribeLevelActor(Actor))); }
        }
        Response->SetArrayField(TEXT("actors"), Items);
        return;
    }
    TMap<UPackage*, UObject*> Changes;
    TSet<UPackage*> Deletions;
    TArray<TSharedPtr<FJsonValue>> Results;
    FLevelActorIndex Index;
    for (AActor* Actor : Actors) { Index.Add(Actor); }
    TMap<AActor*, AActor*> Deleted;
    TArray<FString> Warnings;
    for (const auto& Value : Operations)
    {
        Response->SetNumberField(TEXT("operation_index"), Results.Num());
        const FJson Op = AsObject(Value);
        const FString Kind = String(Op, TEXT("op"));
        FJson Result = MakeShared<FJsonObject>();
        Result->SetStringField(TEXT("op"), Kind);
        AActor* Actor = Kind == TEXT("spawn_actor") ? nullptr : Index.Select(String(Op, TEXT("actor")));
        if (Kind == TEXT("spawn_actor") || Kind == TEXT("replace_actor_class"))
        {
            UClass* Class = LevelActorClass(Op, Result);
            FActorSpawnParameters Spawn;
            Spawn.OverrideLevel = Level;
            Spawn.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
            FTransform Transform;
            if (Actor)
            {
                FText Reason;
                Require(Actor != Level->GetWorldSettings() && Actor->CanDeleteSelectedActor(Reason),
                    TEXT("Actor cannot be replaced: ") + Actor->GetName() + TEXT(" ") + Reason.ToString());
                Transform = Actor->GetActorTransform();
                Spawn.Name = Actor->GetFName();
                Spawn.OverrideActorGuid = Actor->GetActorGuid();
                Spawn.OverridePackage = Actor->GetExternalPackage();
                Spawn.bCreateActorPackage = false;
                Require(!Spawn.OverridePackage || Class->GetDefaultObject<AActor>()->SupportsExternalPackaging(),
                    TEXT("Replacement class does not support external actor packaging"));
                Index.Remove(Actor);
                Actor->UnregisterAllComponents();
                const FName RetiredName = MakeUniqueObjectName(Level, Actor->GetClass(), TEXT("UAssetAgentReplacedActor"));
                Require(Actor->UObject::Rename(*RetiredName.ToString(), Level,
                    REN_DoNotDirty | REN_DontCreateRedirectors | REN_ForceNoResetLoaders), TEXT("Cannot reserve the actor name"));
            }
            else
            {
                const FString Name = String(Op, TEXT("name"), FString(), false);
                if (!Name.IsEmpty()) { ValidName(Name); Spawn.Name = FName(*Name); }
                const FJson Input = Op->HasField(TEXT("transform")) ? Object(Op, TEXT("transform")) : MakeShared<FJsonObject>();
                const FVector Location = LevelVector(Input, TEXT("location"), FVector::ZeroVector);
                const FVector Rotation = LevelVector(Input, TEXT("rotation"), FVector::ZeroVector);
                const FVector Scale = LevelVector(Input, TEXT("scale"), FVector::OneVector);
                Transform = FTransform(FRotator(Rotation.X, Rotation.Y, Rotation.Z), Location, Scale);
            }
            Spawn.NameMode = FActorSpawnParameters::ESpawnActorNameMode::Required_ErrorAndReturnNull;
            AActor* New = World->SpawnActor<AActor>(Class, Transform, Spawn);
            Require(New != nullptr, TEXT("Could not spawn the actor"));
            New->SpawnCollisionHandlingMethod = Class->GetDefaultObject<AActor>()->SpawnCollisionHandlingMethod;
            if (Actor)
            {
                New->Tags = Actor->Tags;
                New->Layers = Actor->Layers;
                New->SetActorLabel(Actor->GetActorLabel());
                for (const UDataLayerInstance* Layer : Actor->GetDataLayerInstances())
                {
                    Require(New->GetDataLayerInstances().Contains(Layer) || New->AddDataLayer(Layer),
                        TEXT("Could not preserve actor data layers"));
                }
                CopyLevelActorOverrides(Actor, New, Result);
                New->EditorReplacedActor(Actor);
                if (USceneComponent* Parent = Actor->GetAttachParentActor() && Actor->GetRootComponent() ?
                    Actor->GetRootComponent()->GetAttachParent() : nullptr)
                {
                    Require(New->AttachToComponent(Parent, FAttachmentTransformRules::KeepWorldTransform,
                        Actor->GetAttachParentSocketName()), TEXT("Could not preserve parent attachment"));
                }
                TArray<AActor*> Children;
                Actor->GetAttachedActors(Children);
                for (AActor* Child : Children)
                {
                    Require(Child->AttachToActor(New, FAttachmentTransformRules::KeepWorldTransform,
                        Child->GetAttachParentSocketName()), TEXT("Could not preserve child attachment: ") + Child->GetName());
                    Changes.FindOrAdd(Child->GetPackage(), Child);
                }
                if (ULevelScriptBlueprint* Script = Level->GetLevelScriptBlueprint(true))
                {
                    FBlueprintEditorUtils::ReplaceAllActorRefrences(Script, Actor, New);
                    Require(Compile(Script, Result), TEXT("Level script failed to compile after actor replacement"));
                    Changes.Add(World->GetPackage(), World);
                }
                Require(World->EditorDestroyActor(Actor, true), TEXT("Could not remove the old actor"));
                Actors.Remove(Actor);
                ReplaceLevelActorReferences(Level, Actors, {{Actor, New}}, Changes);
            }
            else if (Op->HasField(TEXT("label"))) { New->SetActorLabel(String(Op, TEXT("label"))); }
            Actor = New;
            Actor->SetActorTransform(Transform, false, nullptr, ETeleportType::TeleportPhysics);
            if (Op->HasField(TEXT("shape")))
            {
                Require(Transform.GetScale3D().Equals(FVector::OneVector), TEXT("Use the shape size instead of scale"));
                ShapeVolume(Actor, Object(Op, TEXT("shape")), Result);
            }
            Actor->PostEditMove(true);
            Actors.Add(Actor);
            Index.Add(Actor);
        }
        else if (Kind == TEXT("set_actor_transform"))
        { MoveLevelActor(Actor, Index, Op, Result, Changes); }
        else if (Kind == TEXT("set_actor_property"))
        {
            const FString Name = String(Op, TEXT("property"));
            FString Top = Name;
            Name.Split(TEXT("."), &Top, nullptr);
            Require(EditableInstanceProperty(FindFProperty<FProperty>(Actor->GetClass(), FName(*Top))),
                TEXT("Editable instance property not found: ") + Name);
            Index.Remove(Actor);
            SetNestedDefault(Actor, Name, ValueString(Op, TEXT("value")), true);
            Index.Add(Actor);
        }
        else if (Kind == TEXT("edit_actor_array")) { EditActorArray(Actor, Op, Result); }
        else if (Kind == TEXT("set_volume_shape")) { ShapeVolume(Actor, Object(Op, TEXT("shape")), Result); }
        else if (Kind == TEXT("set_tags"))
        {
            TArray<FName> Tags;
            for (const auto& Tag : Array(Op, TEXT("tags"), true))
            {
                FString Name;
                Require(Tag->TryGetString(Name) && !Name.IsEmpty() && !FName(*Name).IsNone(),
                    TEXT("Actor tags must be nonempty names"));
                Tags.AddUnique(FName(*Name));
            }
            Actor->Tags = MoveTemp(Tags);
        }
        else
        {
            Require(Kind == TEXT("delete_actor"), TEXT("Unknown level operation: ") + Kind);
            FText Reason;
            Require(Actor != Level->GetWorldSettings() && Actor->CanDeleteSelectedActor(Reason),
                TEXT("Actor cannot be deleted: ") + Actor->GetName() + TEXT(" ") + Reason.ToString());
            TArray<AActor*> Children;
            Actor->GetAttachedActors(Children);
            for (AActor* Child : Children) { Changes.FindOrAdd(Child->GetPackage(), Child); }
            UPackage* External = Actor->GetExternalPackage();
            Index.Remove(Actor);
            Require(World->EditorDestroyActor(Actor, true), TEXT("Could not delete the actor"));
            Actors.Remove(Actor);
            Deleted.Add(Actor, nullptr);
            if (External) { Changes.Add(External, nullptr); Deletions.Add(External); }
            else { Changes.Add(World->GetPackage(), World); }
        }
        if (Kind != TEXT("delete_actor"))
        {
            Changes.Add(Actor->GetPackage(), Actor);
            const AVolume* Volume = Cast<AVolume>(Actor);
            if (Volume && !HasVolumeShape(Volume)) { Warnings.AddUnique(MissingShape(Volume)); }
        }
        Result->SetStringField(TEXT("guid"), Guid(Actor->GetActorGuid()));
        Result->SetStringField(TEXT("name"), Actor->GetName());
        Results.Add(JsonValue(Result));
    }
    Response->RemoveField(TEXT("operation_index"));
    // Clear references once for all deletions. Each pass visits every object in the level.
    if (!Deleted.IsEmpty())
    {
        ReplaceLevelActorReferences(Level, Actors, Deleted, Changes);
        if (ULevelScriptBlueprint* Script = Level->GetLevelScriptBlueprint(true))
        {
            Require(Compile(Script, Response), TEXT("Level script failed to compile after actor deletion"));
            Changes.Add(World->GetPackage(), World);
        }
    }
    Response->SetArrayField(TEXT("operations"), Results);
    Response->SetArrayField(TEXT("warnings"), LevelStrings(Warnings));
    FJson Plan = MakeShared<FJsonObject>();
    TArray<FString> Changed;
    for (const auto& Pair : Changes)
    {
        const FString Name = Pair.Key->GetName();
        const FString File = Pair.Key == World->GetPackage() ? MapFile : AssetFilename(Name);
        Plan->SetStringField(Name, IFileManager::Get().FileExists(*File) ? Revision(File) : FString());
        Changed.Add(Name);
    }
    Response->SetObjectField(TEXT("revisions"), Plan);
    Response->SetArrayField(TEXT("changed_packages"), LevelStrings(Changed));
    if (!DryRun) { SaveLevelChanges(MapFile, ExternalDirectory, Before, Changes, Deletions, World, Response); }
}
