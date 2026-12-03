struct FEditableStructField
{
    FProperty* Field;
    void* Address;
};

static FEditableStructField FindStructField(const UStruct* Type, void* Data, const FString& Path)
{
    TArray<FString> Parts;
    Path.ParseIntoArray(Parts, TEXT("."), false);
    Require(!Parts.IsEmpty(), TEXT("Expected a struct member path"));
    FProperty* Field = nullptr;
    for (int32 I = 0; I < Parts.Num(); ++I)
    {
        Field = FindFProperty<FProperty>(Type, FName(*Parts[I]));
        if (!Field)
        {
            for (TFieldIterator<FProperty> It(Type); It; ++It)
            { if (It->GetAuthoredName() == Parts[I]) { Field = *It; break; } }
        }
        Require(EditableAssetField(Field), TEXT("Editable struct member not found: ") + Path);
        Data = Field->ContainerPtrToValuePtr<void>(Data);
        if (I + 1 < Parts.Num())
        {
            auto* Nested = CastField<FStructProperty>(Field);
            Require(Nested != nullptr, TEXT("Expected a struct in member path: ") + Path);
            Type = Nested->Struct;
        }
    }
    return {Field, Data};
}

static void PatchStructFields(UObject* Owner, const UScriptStruct* Type, void* Data, const FJson& Fields)
{
    Require(!Fields->Values.IsEmpty(), TEXT("fields must contain at least one member"));
    for (const auto& Pair : Fields->Values)
    {
        auto Member = FindStructField(Type, Data, Pair.Key);
        Require(!Member.Field->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference),
            TEXT("Use owned subobject operations for instanced members"));
        Require(Pair.Value->Type == EJson::String, TEXT("Member values must be Unreal text strings"));
        const FString Text = Pair.Value->AsString();
        const TCHAR* End = Member.Field->ImportText_Direct(*Text, Member.Address, Owner, PPF_None);
        Require(End && FString(End).TrimStartAndEnd().IsEmpty(), TEXT("Invalid Unreal text for ") + Pair.Key);
    }
}

static void PatchArrayEntry(UObject* Owner, const FJson& Op)
{
    const FString Path = String(Op, TEXT("property"));
    auto Slot = FindStructField(Owner->GetClass(), Owner, Path);
    auto* ArrayField = CastField<FArrayProperty>(Slot.Field);
    auto* Inner = ArrayField ? CastField<FStructProperty>(ArrayField->Inner) : nullptr;
    Require(Inner != nullptr, TEXT("Expected an editable array of structs: ") + Path);
    FScriptArrayHelper Array(ArrayField, Slot.Address);
    Require(Op->HasField(TEXT("index")) != Op->HasField(TEXT("match")), TEXT("Supply exactly one of index or match"));
    int32 Index = Integer(Op, TEXT("index"), INDEX_NONE);
    if (Op->HasField(TEXT("match")))
    {
        FJson Match = Object(Op, TEXT("match"));
        Require(!Match->Values.IsEmpty(), TEXT("match needs at least one member"));
        for (int32 I = 0; I < Array.Num(); ++I)
        {
            bool Matches = true;
            for (const auto& Pair : Match->Values)
            {
                auto Member = FindStructField(Inner->Struct, Array.GetRawPtr(I), Pair.Key);
                const FString Expected = ValueString(Match, *Pair.Key);
                FString Actual;
                Member.Field->ExportTextItem_Direct(Actual, Member.Address, nullptr, Owner, PPF_None);
                Matches &= Actual == Expected || (CastField<FObjectPropertyBase>(Member.Field) &&
                    FPackageName::ExportTextPathToObjectPath(Actual) == Expected);
            }
            if (Matches)
            {
                Require(Index == INDEX_NONE, TEXT("Array selector matched multiple entries: ") + Path);
                Index = I;
            }
        }
    }
    Require(Array.IsValidIndex(Index), TEXT("Array entry not found: ") + Path);
    FStructOnScope Edited(Inner->Struct);
    Inner->Struct->CopyScriptStruct(Edited.GetStructMemory(), Array.GetRawPtr(Index));
    PatchStructFields(Owner, Inner->Struct, Edited.GetStructMemory(), Object(Op, TEXT("fields")));
    Owner->Modify();
    Owner->PreEditChange(ArrayField);
    Inner->Struct->CopyScriptStruct(Array.GetRawPtr(Index), Edited.GetStructMemory());
    FPropertyChangedEvent Changed(ArrayField, EPropertyChangeType::ValueSet);
    Owner->PostEditChangeProperty(Changed);
}
