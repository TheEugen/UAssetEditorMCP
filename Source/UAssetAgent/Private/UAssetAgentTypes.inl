static bool IsTypeDefinitionOperation(const FString& Kind)
{
    return Kind == TEXT("add_enum_entry") || Kind == TEXT("rename_enum_entry") ||
        Kind == TEXT("remove_enum_entry") || Kind == TEXT("move_enum_entry") ||
        Kind == TEXT("add_struct_field") || Kind == TEXT("rename_struct_field") ||
        Kind == TEXT("remove_struct_field") || Kind == TEXT("move_struct_field") ||
        Kind == TEXT("set_struct_field_type") || Kind == TEXT("set_struct_field_default");
}

static void DescribeTypeDefinition(UObject* Asset, const FJson& Response)
{
    if (auto* Enum = Cast<UUserDefinedEnum>(Asset))
    {
        TArray<TSharedPtr<FJsonValue>> Entries;
        // Unreal maintains a final sentinel enumerator.
        for (int32 Index = 0; Index + 1 < Enum->NumEnums(); ++Index)
        {
            FJson Entry = MakeShared<FJsonObject>();
            Entry->SetStringField(TEXT("name"), Enum->GetNameByIndex(Index).ToString());
            Entry->SetStringField(TEXT("display_name"), Enum->GetDisplayNameTextByIndex(Index).ToString());
            Entry->SetNumberField(TEXT("index"), Index);
            Entry->SetNumberField(TEXT("value"), Enum->GetValueByIndex(Index));
            Entries.Add(JsonValue(Entry));
        }
        Response->SetArrayField(TEXT("enum_entries"), Entries);
    }
    if (auto* Struct = Cast<UUserDefinedStruct>(Asset))
    {
        TArray<TSharedPtr<FJsonValue>> Fields;
        for (const FStructVariableDescription& Variable : FStructureEditorUtils::GetVarDesc(Struct))
        {
            FJson Field = MakeShared<FJsonObject>();
            Field->SetStringField(TEXT("guid"), Guid(Variable.VarGuid));
            Field->SetStringField(TEXT("name"), Variable.FriendlyName);
            Field->SetStringField(TEXT("property"), Variable.VarName.ToString());
            Field->SetStringField(TEXT("default"), Variable.DefaultValue);
            Field->SetObjectField(TEXT("type"), DescribeType(Variable.ToPinType()));
            Fields.Add(JsonValue(Field));
        }
        Response->SetArrayField(TEXT("struct_fields"), Fields);
    }
}

static FGuid StructField(UUserDefinedStruct* Struct, const FString& Selector)
{
    FGuid Match;
    for (const auto& Variable : FStructureEditorUtils::GetVarDesc(Struct))
    {
        if (Variable.FriendlyName == Selector || Guid(Variable.VarGuid) == Selector)
        {
            Require(!Match.IsValid(), TEXT("Ambiguous struct field; use its GUID"));
            Match = Variable.VarGuid;
        }
    }
    Require(Match.IsValid(), TEXT("Struct field not found: ") + Selector);
    return Match;
}

static bool SetStructFieldDefault(UUserDefinedStruct* Struct, FGuid Field, const FString& Value)
{
    const auto* Description = FStructureEditorUtils::GetVarDescByGuid(Struct, Field);
    return Description && (Description->DefaultValue == Value ||
        FStructureEditorUtils::ChangeVariableDefaultValue(Struct, Field, Value));
}

static void EditTypeDefinition(UObject* Asset, const FJson& Op)
{
    const FString Kind = String(Op, TEXT("op"));
    if (!IsTypeDefinitionOperation(Kind)) { EditAssetProperty(Asset, Op); return; }
    if (Kind.Contains(TEXT("_enum_")))
    {
        auto* Enum = Cast<UUserDefinedEnum>(Asset);
        Require(Enum != nullptr, TEXT("Expected a user-defined enum"));
        int32 Index = INDEX_NONE;
        if (Kind != TEXT("add_enum_entry"))
        {
            const FName Name(*String(Op, TEXT("entry")));
            Index = Enum->GetIndexByName(Name);
            Require(Index >= 0 && Index + 1 < Enum->NumEnums(), TEXT("Enum entry not found; use the name from inspection"));
        }
        if (Kind == TEXT("add_enum_entry"))
        {
            const int32 Count = Enum->NumEnums();
            Require(Count < 256, TEXT("A Blueprint enum must fit its entries and sentinel in a byte"));
            FEnumEditorUtils::AddNewEnumeratorForUserDefinedEnum(Enum);
            Require(Enum->NumEnums() == Count + 1, TEXT("Unreal could not add an enum entry"));
            Index = Enum->NumEnums() - 2;
        }
        if (Kind == TEXT("add_enum_entry") || Kind == TEXT("rename_enum_entry"))
        {
            Require(FEnumEditorUtils::SetEnumeratorDisplayName(Enum, Index, FText::FromString(String(Op, TEXT("display_name")))),
                TEXT("Enum display name is invalid or already used"));
        }
        else if (Kind == TEXT("remove_enum_entry"))
        {
            Require(Enum->NumEnums() > 2, TEXT("An enum must retain at least one entry"));
            FEnumEditorUtils::RemoveEnumeratorFromUserDefinedEnum(Enum, Index);
        }
        else
        {
            const int32 Target = Integer(Op, TEXT("index"), INDEX_NONE);
            Require(Target >= 0 && Target + 1 < Enum->NumEnums(), TEXT("Enum target index out of bounds"));
            FEnumEditorUtils::MoveEnumeratorInUserDefinedEnum(Enum, Index, Target);
        }
        return;
    }
    auto* Struct = Cast<UUserDefinedStruct>(Asset);
    Require(Struct != nullptr, TEXT("Expected a user-defined struct"));
    FGuid Field;
    bool Success = false;
    if (Kind == TEXT("add_struct_field"))
    {
        Require(FStructureEditorUtils::AddVariable(Struct, PinType(Object(Op, TEXT("type")))), TEXT("Invalid struct field type"));
        Field = FStructureEditorUtils::GetVarDesc(Struct).Last().VarGuid;
        Success = FStructureEditorUtils::RenameVariable(Struct, Field, String(Op, TEXT("name")));
        if (Success && Op->HasField(TEXT("default")))
        { Success = SetStructFieldDefault(Struct, Field, ValueString(Op, TEXT("default"))); }
    }
    else
    {
        Field = StructField(Struct, String(Op, TEXT("field")));
        if (Kind == TEXT("rename_struct_field"))
        {
            const FString Name = String(Op, TEXT("name"));
            Success = FStructureEditorUtils::GetVariableFriendlyName(Struct, Field) == Name ||
                FStructureEditorUtils::RenameVariable(Struct, Field, Name);
        }
        else if (Kind == TEXT("remove_struct_field"))
        {
            Require(FStructureEditorUtils::GetVarDesc(Struct).Num() > 1, TEXT("A struct must retain at least one field"));
            Success = FStructureEditorUtils::RemoveVariable(Struct, Field);
        }
        else if (Kind == TEXT("set_struct_field_type"))
        {
            const FEdGraphPinType Type = PinType(Object(Op, TEXT("type")));
            Success = FStructureEditorUtils::GetVarDescByGuid(Struct, Field)->ToPinType() == Type ||
                FStructureEditorUtils::ChangeVariableType(Struct, Field, Type);
        }
        else if (Kind == TEXT("set_struct_field_default"))
        { Success = SetStructFieldDefault(Struct, Field, ValueString(Op, TEXT("value"))); }
        else if (Kind == TEXT("move_struct_field"))
        {
            const FString Position = String(Op, TEXT("position"));
            Require(Position == TEXT("before") || Position == TEXT("after"), TEXT("position must be before or after"));
            const FGuid Relative = StructField(Struct, String(Op, TEXT("relative_to")));
            Success = FStructureEditorUtils::MoveVariable(Struct, Field, Relative,
                Position == TEXT("before") ? FStructureEditorUtils::PositionAbove : FStructureEditorUtils::PositionBelow);
        }
    }
    Require(Success && Struct->Status == UDSS_UpToDate, TEXT("Unreal rejected the struct edit or compilation failed"));
}

// Load the transitive referencers before the editor utilities broadcast changes,
// so enum value remapping and struct reinstancing also reach saved consumers.
static void EditTypeDefinitionAction(UObject* Asset, const FJson& Request, const FJson& Response)
{
    Require(Asset->IsA<UUserDefinedEnum>() || Asset->IsA<UUserDefinedStruct>(), TEXT("Expected a user-defined enum or struct"));
    IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
    IFileManager& Files = IFileManager::Get();
    Registry.SearchAllAssets(true);
    const FString Root = Asset->GetOutermost()->GetName();
    TArray<FName> Names{FName(*Root)};
    TSet<FName> Seen{FName(*Root)};
    for (int32 Index = 0; Index < Names.Num(); ++Index)
    {
        for (FName Name : PackageReferences(Registry, Names[Index], true, false))
        {
            if (!Seen.Contains(Name)) { Seen.Add(Name); Names.Add(Name); }
        }
    }
    struct FTypeFile
    {
        FString Name, Filename, Before, Staged;
        UPackage* Package;
        UObject* Asset;
    };
    TArray<FTypeFile> Targets;
    FJson Revisions = MakeShared<FJsonObject>();
    const FReferenceScan Scan(Response);
    for (FName Name : Names)
    {
        const FString Path = Name.ToString();
        Require(IsProjectContentPath(Path), TEXT("Type referencer is outside writable project content: ") + Path);
        FString Filename;
        Require(FPackageName::DoesPackageExist(Path, &Filename), TEXT("Missing type referencer: ") + Path);
        Filename = FPaths::ConvertRelativePathToFull(Filename);
        TArray<FString> Parts;
        Files.FindFiles(Parts, *FPaths::ChangeExtension(Filename, TEXT("*")), true, false);
        Require(Parts.Num() == 1 && !Files.IsReadOnly(*Filename), TEXT("Type referencer is split or read-only: ") + Path);
        const FString Before = Revision(Filename);
        UPackage* Package = Scan.Load(Path);
        Scan.RequireComplete();
        Require(Package != nullptr, TEXT("Could not load type referencer: ") + Path);
        UObject* Target = FindPackageAsset(Package);
        TArray<UObject*> Objects;
        GetObjectsWithPackage(Package, Objects, true, RF_Transient);
        for (UObject* Object : Objects)
        {
            if (Object->IsAsset() && Object->GetExternalPackage() == Package)
            {
                Require(!Target || Target == Object, TEXT("Ambiguous external asset: ") + Path);
                Target = Object;
            }
        }
        Require(Target && Target->GetPackage() == Package, TEXT("Cannot identify type referencer asset: ") + Path);
        Require(Revision(Filename) == Before, TEXT("Type referencer changed while loading: ") + Path);
        Revisions->SetStringField(Path, Before);
        Targets.Add({Path, Filename, Before, FString(), Package, Target});
    }
    Response->SetObjectField(TEXT("revisions"), Revisions);
    Require(String(Request, TEXT("expected_revision")) == String(Revisions, *Root), TEXT("Type revision conflict"));
    const bool Preview = Boolean(Request, TEXT("dry_run"), true);
    Response->SetBoolField(TEXT("dry_run"), Preview);
    if (Request->HasField(TEXT("expected_revisions")) || (!Preview && Targets.Num() > 1))
    {
        const FJson Expected = Object(Request, TEXT("expected_revisions"));
        Require(Expected->Values.Num() == Targets.Num(), TEXT("Type referencers changed; repeat the preview"));
        for (const auto& Target : Targets)
        { Require(String(Expected, *Target.Name) == Target.Before, TEXT("Type referencer revision conflict: ") + Target.Name); }
    }
    TSet<UPackage*> PreviouslyDirty;
    for (TObjectIterator<UPackage> It; It; ++It)
    { if (It->IsDirty()) { PreviouslyDirty.Add(*It); } }
    const auto Operations = Array(Request, TEXT("operations"), true);
    Require(Operations.Num() <= 1000, TEXT("At most 1000 type operations per batch"));
    for (int32 Index = 0; Index < Operations.Num(); ++Index)
    {
        Response->SetNumberField(TEXT("operation_index"), Index);
        EditTypeDefinition(Asset, AsObject(Operations[Index]));
    }
    Response->RemoveField(TEXT("operation_index"));
    for (const auto& Target : Targets)
    {
        if (auto* Blueprint = Cast<UBlueprint>(Target.Asset))
        { Require(Compile(Blueprint, Response), TEXT("Type referencer failed compilation: ") + Target.Name); }
        if (auto* Struct = Cast<UUserDefinedStruct>(Target.Asset))
        { Require(Struct->Status == UDSS_UpToDate, TEXT("Dependent struct failed compilation: ") + Target.Name); }
    }
    for (TObjectIterator<UPackage> It; It; ++It)
    {
        if (It->IsDirty() && !PreviouslyDirty.Contains(*It) && IsProjectContentPath(It->GetName()))
        { Require(Seen.Contains(It->GetFName()), TEXT("Type change affected an untracked package: ") + It->GetName()); }
    }
    DescribeTypeDefinition(Asset, Response);
    Response->SetStringField(TEXT("class"), Asset->GetClass()->GetPathName());
    Response->SetObjectField(TEXT("properties"), DescribeEditableProperties(Asset));
    Response->SetStringField(TEXT("revision"), String(Revisions, *Root));
    const FString Scratch = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Staging") / Guid(FGuid::NewGuid()));
    ON_SCOPE_EXIT { Files.DeleteDirectory(*Scratch, false, true); };
    TArray<FString> Changed;
    for (auto& Target : Targets)
    {
        Target.Staged = Scratch / (Target.Name.Mid(1) + FPaths::GetExtension(Target.Filename, true));
        Require(Files.MakeDirectory(*FPaths::GetPath(Target.Staged), true), TEXT("Cannot create type staging folder"));
        FSavePackageArgs Save;
        Save.TopLevelFlags = Target.Asset->GetExternalPackage() ? RF_NoFlags : RF_Standalone;
        Save.SaveFlags = SAVE_NoError;
        Require(UPackage::SavePackage(Target.Package, Target.Asset, *Target.Staged, Save), TEXT("Could not stage type referencer: ") + Target.Name);
        TArray<FString> Parts;
        Files.FindFiles(Parts, *FPaths::ChangeExtension(Target.Staged, TEXT("*")), true, false);
        Require(Parts.Num() == 1, TEXT("Staged type referencer needs multiple files: ") + Target.Name);
        Require(Revision(Target.Filename) == Target.Before, TEXT("Type referencer changed during editing: ") + Target.Name);
        Changed.Add(Target.Name);
    }
    Response->SetArrayField(TEXT("changed_packages"), LevelStrings(Changed));
    if (Preview) { return; }
    if (!WorkerStage.IsEmpty())
    {
        for (const auto& Target : Targets)
        {
            const FString After = StageWrite(Response, Target.Name, Target.Filename, Target.Before, Target.Staged);
            if (Target.Name == Root) { Response->SetStringField(TEXT("revision"), After); }
        }
        return;
    }
    const FString BackupRoot = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Backups") / Guid(FGuid::NewGuid()));
    FJson Backups = MakeShared<FJsonObject>();
    Response->SetObjectField(TEXT("backups"), Backups);
    for (const auto& Target : Targets)
    {
        const FString Backup = BackupRoot / (Target.Name.Mid(1) + FPaths::GetExtension(Target.Filename, true));
        Require(Files.MakeDirectory(*FPaths::GetPath(Backup), true) &&
            Files.Copy(*Backup, *Target.Filename, false) == COPY_OK && Revision(Backup) == Target.Before,
            TEXT("Could not back up type referencer: ") + Target.Name);
        Backups->SetStringField(Target.Name, Backup);
    }
    TArray<int32> Touched;
    try
    {
        for (int32 Index = 0; Index < Targets.Num(); ++Index)
        {
            const auto& Target = Targets[Index];
            Require(Revision(Target.Filename) == Target.Before, TEXT("Type referencer changed before publication: ") + Target.Name);
            ResetLoaders(Target.Package);
            Touched.Add(Index);
            Response->SetBoolField(TEXT("save_attempted"), true);
            Require(Files.Move(*Target.Filename, *Target.Staged, true), TEXT("Could not publish type referencer: ") + Target.Name);
        }
    }
    catch (const FFailure&)
    {
        TArray<FString> Failures;
        for (int32 Index : Touched)
        {
            const auto& Target = Targets[Index];
            if (Files.Copy(*Target.Filename, *String(Backups, *Target.Name), true) != COPY_OK)
            { Failures.Add(Target.Name); }
        }
        Response->SetArrayField(TEXT("rollback_failures"), LevelStrings(Failures));
        throw;
    }
    Response->SetBoolField(TEXT("saved"), true);
    Response->SetStringField(TEXT("revision"), Revision(AssetFilename(Root)));
}
