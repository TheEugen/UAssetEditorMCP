struct FExperienceTrace
{
    FString Search;
    TArray<TSharedPtr<FJsonValue>> Rows;
    TMap<FString, FString> Revisions;

    void Properties(UObject* Object, const FString& Prefix, const FString& Via)
    {
        for (TFieldIterator<FProperty> It(Object->GetClass()); It; ++It)
        {
            if (EditableAssetField(*It))
            { Value(Object, *It, It->ContainerPtrToValuePtr<void>(Object), Prefix + It->GetName(), Via); }
        }
    }

    void Value(UObject* Owner, FProperty* Field, void* Address, const FString& Path, const FString& Via)
    {
        if (auto* ArrayField = CastField<FArrayProperty>(Field))
        {
            FScriptArrayHelper Array(ArrayField, Address);
            for (int32 I = 0; I < Array.Num(); ++I)
            { Value(Owner, ArrayField->Inner, Array.GetRawPtr(I), FString::Printf(TEXT("%s[%d]"), *Path, I), Via); }
            return;
        }
        if (auto* Struct = CastField<FStructProperty>(Field))
        {
            bool Expanded = false;
            for (TFieldIterator<FProperty> It(Struct->Struct); It; ++It)
            {
                if (!EditableAssetField(*It)) { continue; }
                Value(Owner, *It, It->ContainerPtrToValuePtr<void>(Address), Path + TEXT(".") + It->GetName(), Via);
                Expanded = true;
            }
            if (Expanded) { return; }
        }
        FString Text;
        Field->ExportTextItem_Direct(Text, Address, nullptr, Owner, PPF_None);
        const FString Source = Owner->GetOutermost()->GetName();
        const FString Class = Owner->GetClass()->GetPathName();
        if (Search.IsEmpty() || Text.Contains(Search) || Path.Contains(Search) || Class.Contains(Search) || Source.Contains(Search))
        {
            FJson Row = MakeShared<FJsonObject>();
            Row->SetStringField(TEXT("asset"), Source);
            if (!Revisions.Contains(Source)) { Revisions.Add(Source, Revision(AssetFilename(Source))); }
            Row->SetStringField(TEXT("revision"), Revisions.FindChecked(Source));
            Row->SetStringField(TEXT("property"), Path);
            Row->SetStringField(TEXT("value"), Text);
            Row->SetStringField(TEXT("owner_class"), Class);
            Row->SetStringField(TEXT("via"), Via);
            Rows.Add(JsonValue(Row));
        }
        if (auto* Ref = CastField<FObjectProperty>(Field))
        {
            UObject* Target = Ref->GetObjectPropertyValue(Address);
            if (!Target) { return; }
            if (Field->HasAnyPropertyFlags(CPF_InstancedReference) && Target->GetOuter() == Owner)
            { Properties(Target, Path + TEXT("."), Via); }
            else if ((Path.StartsWith(TEXT("ActionSets[")) || Path == TEXT("DefaultPawnData") ||
                Path.StartsWith(TEXT("AbilitySets[")) || Path == TEXT("InputConfig")) &&
                IsProjectContentPath(Target->GetOutermost()->GetName()) && Target->IsAsset() &&
                !Via.Contains(Target->GetPathName() + TEXT(" -> ")))
            { Properties(Target, FString(), Via + Owner->GetPathName() + TEXT(" -> ") + Path + TEXT(" -> ")); }
        }
    }
};

static void TraceExperience(const FJson& Request, const FJson& Response)
{
    TArray<FString> Packages;
    if (Request->HasField(TEXT("asset")))
    {
        Require(!Request->HasField(TEXT("path")), TEXT("Choose asset or path"));
        Packages.Add(PackagePath(Request));
    }
    else
    {
        FJson Query = MakeShared<FJsonObject>();
        Query->SetStringField(TEXT("native_parent"), TEXT("/Script/LyraGame.LyraExperienceDefinition"));
        Query->SetStringField(TEXT("path"), String(Request, TEXT("path"), FString(), false));
        Query->SetNumberField(TEXT("limit"), 1000);
        FJson Page = MakeShared<FJsonObject>();
        do
        {
            Query->SetNumberField(TEXT("offset"), Packages.Num());
            SearchAssets(Query, Page);
            for (const auto& Entry : Array(Page, TEXT("assets")))
            { Packages.Add(String(AsObject(Entry), TEXT("asset"))); }
        } while (Packages.Num() < Integer(Page, TEXT("total")));
    }
    TArray<TSharedPtr<FJsonValue>> Experiences;
    for (const FString& Package : Packages)
    {
        UBlueprint* BP = Cast<UBlueprint>(LoadExactAsset(Package));
        Require(BP && BP->GeneratedClass && BlueprintKind(BP) == TEXT("experience"), TEXT("Expected a Lyra experience: ") + Package);
        FExperienceTrace Trace;
        Trace.Search = String(Request, TEXT("search"), FString(), false);
        Trace.Properties(BP->GeneratedClass->GetDefaultObject(), FString(), FString());
        if (Trace.Rows.IsEmpty() && !Trace.Search.IsEmpty()) { continue; }
        FJson Result = MakeShared<FJsonObject>();
        Result->SetStringField(TEXT("experience"), Package);
        Result->SetArrayField(TEXT("settings"), Trace.Rows);
        Experiences.Add(JsonValue(Result));
    }
    Response->SetArrayField(TEXT("experiences"), Experiences);
}
