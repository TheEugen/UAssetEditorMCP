// Enhanced Input is optional. Its context owns an editable array of FEnhancedActionKeyMapping.
static bool IsInputMappingContext(UObject* Asset)
{
    for (UClass* Type = Asset->GetClass(); Type; Type = Type->GetSuperClass())
    { if (Type->GetPathName() == TEXT("/Script/EnhancedInput.InputMappingContext")) { return true; } }
    return false;
}

class FContextBindings
{
    UObject* Context;
    FArrayProperty* Property;
    FScriptArrayHelper Rows;
    UScriptStruct* Type;
    FObjectProperty* ActionField;
    FStructProperty* KeyField;

    static FArrayProperty* MappingProperty(UObject* Asset)
    {
        auto* Field = FindFProperty<FArrayProperty>(Asset->GetClass(), TEXT("Mappings"));
        Require(IsInputMappingContext(Asset) && Field && CastField<FStructProperty>(Field->Inner),
            TEXT("Expected an Enhanced Input mapping context"));
        return Field;
    }

    UObject* Action(int32 I)
    { return ActionField->GetObjectPropertyValue_InContainer(Rows.GetRawPtr(I)); }

    FKey& Key(int32 I)
    { return *KeyField->ContainerPtrToValuePtr<FKey>(Rows.GetRawPtr(I)); }

    int32 Find(const FString& Package, const FKey& InputKey)
    {
        int32 Index = INDEX_NONE;
        for (int32 I = 0; I < Rows.Num(); ++I)
        {
            UObject* Bound = Action(I);
            if (Bound && Bound->GetOutermost()->GetName() == Package && Key(I) == InputKey)
            {
                Require(Index == INDEX_NONE, TEXT("Multiple bindings match that action and key"));
                Index = I;
            }
        }
        return Index;
    }

public:
    explicit FContextBindings(UObject* Asset)
        : Context(Asset), Property(MappingProperty(Asset)), Rows(Property, Property->ContainerPtrToValuePtr<void>(Asset)),
          Type(CastFieldChecked<FStructProperty>(Property->Inner)->Struct),
          ActionField(FindFProperty<FObjectProperty>(Type, TEXT("Action"))), KeyField(FindFProperty<FStructProperty>(Type, TEXT("Key")))
    {
        Require(ActionField && KeyField && KeyField->Struct == FKey::StaticStruct(), TEXT("Unexpected input mapping layout"));
    }

    void Describe(const FJson& Out)
    {
        TArray<TSharedPtr<FJsonValue>> Bindings;
        for (int32 I = 0; I < Rows.Num(); ++I)
        {
            FJson Binding = MakeShared<FJsonObject>();
            Binding->SetNumberField(TEXT("index"), I);
            Binding->SetStringField(TEXT("action"), Action(I) ? Action(I)->GetOutermost()->GetName() : FString());
            Binding->SetStringField(TEXT("key"), Key(I).GetFName().ToString());
            for (const TCHAR* Name : {TEXT("Triggers"), TEXT("Modifiers")})
            {
                FProperty* Field = FindFProperty<FProperty>(Type, Name);
                if (!Field) { continue; }
                FString Text;
                Field->ExportTextItem_InContainer(Text, Rows.GetRawPtr(I), nullptr, Context, PPF_None);
                Binding->SetStringField(FString(Name).ToLower(), Text);
            }
            Bindings.Add(JsonValue(Binding));
        }
        Out->SetArrayField(TEXT("bindings"), Bindings);
    }

    void Edit(const FJson& Op)
    {
        const FString Kind = String(Op, TEXT("op"));
        const bool Add = Kind == TEXT("add_input_binding");
        const bool Remove = Kind == TEXT("remove_input_binding");
        const FString Package = String(Op, TEXT("action"));
        const FKey OldKey(FName(*String(Op, TEXT("key"))));
        Require(OldKey.IsValid(), TEXT("Unknown input key"));
        int32 Index = Find(Package, OldKey);
        Require(Add ? Index == INDEX_NONE : Index != INDEX_NONE, Add ? TEXT("Binding already exists") : TEXT("Binding not found"));
        const bool ChangeKey = Op->HasField(TEXT("new_key"));
        const bool ChangeAction = Op->HasField(TEXT("new_action"));
        Require((Add || Remove) ? !(ChangeKey || ChangeAction) : (ChangeKey || ChangeAction), TEXT("Use new_key or new_action only on edit_input_binding"));
        const FKey NewKey = ChangeKey ? FKey(FName(*String(Op, TEXT("new_key")))) : OldKey;
        Require(NewKey.IsValid(), TEXT("Unknown replacement input key"));
        const FString NewPackage = ChangeAction ? String(Op, TEXT("new_action")) : Package;
        UObject* Replacement = nullptr;
        if (Add || ChangeAction)
        {
            Require(FPackageName::IsValidLongPackageName(NewPackage), TEXT("Expected an input action package path"));
            Replacement = LoadExactAsset(NewPackage);
            Require(Replacement->IsA(ActionField->PropertyClass), TEXT("Expected an Input Action asset"));
        }
        if (!Add && !Remove)
        {
            const int32 Conflict = Find(NewPackage, NewKey);
            Require(Conflict == INDEX_NONE || Conflict == Index, TEXT("Replacement binding already exists"));
        }
        Context->Modify();
        Context->PreEditChange(Property);
        if (Remove) { Rows.RemoveValues(Index); }
        else
        {
            if (Add) { Index = Rows.AddValue(); }
            if (Replacement) { ActionField->SetObjectPropertyValue_InContainer(Rows.GetRawPtr(Index), Replacement); }
            Key(Index) = NewKey;
        }
        FPropertyChangedEvent Changed(Property, Add ? EPropertyChangeType::ArrayAdd : Remove ? EPropertyChangeType::ArrayRemove : EPropertyChangeType::ValueSet);
        Context->PostEditChangeProperty(Changed);
    }
};
