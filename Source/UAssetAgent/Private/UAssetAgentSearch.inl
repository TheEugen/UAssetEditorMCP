static void SearchAssets(const FJson& Request, const FJson& Response)
{
    const FString Path = String(Request, TEXT("path"), FString(), false);
    const FString Name = String(Request, TEXT("name"), FString(), false);
    const FString Class = String(Request, TEXT("class"), FString(), false);
    const FString Parent = String(Request, TEXT("native_parent"), FString(), false);
    const int32 Offset = Integer(Request, TEXT("offset"), 0);
    const int32 Limit = Integer(Request, TEXT("limit"), 100);
    Require(Offset >= 0 && Limit > 0 && Limit <= 1000, TEXT("Expected offset >= 0 and limit 1..1000"));
    FARFilter Filter;
    if (!Path.IsEmpty())
    {
        Require(IsProjectContentPath(Path, true), TEXT("Expected a project content folder: ") + Path);
        Filter.PackagePaths.Add(FName(*Path));
    }
    else
    {
        Filter.PackagePaths.Add(TEXT("/Game"));
        for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPluginsWithContent())
        {
            if (Plugin->GetLoadedFrom() != EPluginLoadedFrom::Project) { continue; }
            FString Root = Plugin->GetMountedAssetPath();
            Root.RemoveFromEnd(TEXT("/"));
            Filter.PackagePaths.AddUnique(FName(*Root));
        }
    }
    Filter.bRecursivePaths = true;
    Filter.bIncludeOnlyOnDiskAssets = true;
    IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
    Registry.SearchAllAssets(true);
    TArray<FAssetData> Matches;
    Registry.EnumerateAssets(Filter, [&](const FAssetData& Asset)
    {
        const FString NativeParent = FPackageName::ExportTextPathToObjectPath(Asset.GetTagValueRef<FString>(FBlueprintTags::NativeParentClassPath));
        if ((Name.IsEmpty() || Asset.AssetName.ToString().Contains(Name)) &&
            (Class.IsEmpty() || Asset.AssetClassPath.ToString() == Class) && (Parent.IsEmpty() || Parent == NativeParent))
        { Matches.Add(Asset); }
        return true;
    }, false);
    Matches.Sort([](const FAssetData& A, const FAssetData& B) {
        return A.PackageName == B.PackageName ? A.AssetName.LexicalLess(B.AssetName) : A.PackageName.LexicalLess(B.PackageName);
    });
    TArray<TSharedPtr<FJsonValue>> Rows;
    for (int32 I = Offset; I < Matches.Num() && Rows.Num() < Limit; ++I)
    {
        const FAssetData& Asset = Matches[I];
        FJson Row = MakeShared<FJsonObject>();
        const FString Package = Asset.PackageName.ToString();
        Row->SetStringField(TEXT("asset"), Package);
        Row->SetStringField(TEXT("name"), Asset.AssetName.ToString());
        Row->SetStringField(TEXT("class"), Asset.AssetClassPath.ToString());
        Row->SetStringField(TEXT("mount"), TEXT("/") + FPackageName::GetPackageMountPoint(Package).ToString());
        Rows.Add(JsonValue(Row));
    }
    Response->SetNumberField(TEXT("total"), Matches.Num());
    Response->SetArrayField(TEXT("assets"), Rows);
}
