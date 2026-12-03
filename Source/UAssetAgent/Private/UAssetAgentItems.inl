// Resolve the selector against the current array, then use the same ownership
// and reflected-property checks as an explicitly indexed subobject edit.
static void SetItemFragmentProperty(UObject* Defaults, const FJson& Op)
{
    auto* Fragments = FindFProperty<FArrayProperty>(Defaults->GetClass(), TEXT("Fragments"));
    auto* Inner = Fragments ? InstancedObjectProperty(Fragments->Inner) : nullptr;
    Require(Inner != nullptr, TEXT("Expected an instanced item fragment array"));
    UClass* Class = LoadObject<UClass>(nullptr, *String(Op, TEXT("class")));
    Require(Class && Class->IsChildOf(Inner->PropertyClass), TEXT("Expected a Lyra item fragment class"));
    FScriptArrayHelper Array(Fragments, Fragments->ContainerPtrToValuePtr<void>(Defaults));
    int32 Match = INDEX_NONE;
    for (int32 I = 0; I < Array.Num(); ++I)
    {
        UObject* Fragment = Inner->GetObjectPropertyValue(Array.GetRawPtr(I));
        if (Fragment && Fragment->IsA(Class))
        {
            Require(Match == INDEX_NONE, TEXT("Multiple fragments match this class; use an indexed set_subobject_property"));
            Match = I;
        }
    }
    Require(Match != INDEX_NONE, TEXT("No item fragment matches this class"));
    FJson Edit = MakeShared<FJsonObject>();
    Edit->SetStringField(TEXT("op"), TEXT("set_subobject_property"));
    Edit->SetStringField(TEXT("target"), FString::Printf(TEXT("Fragments[%d]"), Match));
    Edit->SetStringField(TEXT("property"), String(Op, TEXT("property")));
    Edit->SetStringField(TEXT("value"), ValueString(Op, TEXT("value")));
    EditOwnedObject(Defaults, Edit);
}
