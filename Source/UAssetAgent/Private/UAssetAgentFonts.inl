// Font faces and composite fonts.
static void SaveStandaloneAsset(UObject* Asset, const FString& Package, const FString& Filename,
    const FString& Before, const FJson& Response);

struct FFontTables
{
    const TArray<uint8>& Bytes;

    uint32 Read(int64 Offset, int32 Size) const
    {
        Require(Offset >= 0 && Offset + Size <= Bytes.Num(), TEXT("Damaged font file"));
        uint32 Value = 0;
        for (int32 I = 0; I < Size; ++I) { Value = (Value << 8) | Bytes[Offset + I]; }
        return Value;
    }

    // Validate the table directory and return the family and style.
    void Describe(const FJson& Out) const
    {
        const uint32 Signature = Read(0, 4);
        Require(Signature == 0x00010000 || Signature == 0x4F54544F || Signature == 0x74727565, TEXT("Expected a TrueType or OpenType font"));
        const int32 Count = Read(4, 2);
        TMap<uint32, uint32> Tables;
        for (int32 I = 0; I < Count; ++I)
        {
            const int64 Entry = 12 + 16LL * I;
            const uint32 Offset = Read(Entry + 8, 4), Length = Read(Entry + 12, 4);
            Require(static_cast<int64>(Offset) + Length <= Bytes.Num(), TEXT("Damaged font file"));
            Tables.Add(Read(Entry, 4), Offset);
        }
        for (uint32 Tag : {0x636D6170u, 0x68656164u, 0x6E616D65u}) // cmap, head, name
        { Require(Tables.Contains(Tag), TEXT("Font file lacks a required table")); }
        Out->SetStringField(TEXT("format"), Signature == 0x4F54544F ? TEXT("otf") : TEXT("ttf"));
        Out->SetBoolField(TEXT("variable"), Tables.Contains(0x66766172)); // fvar
        const int64 Names = Tables[0x6E616D65];
        const int32 NameCount = Read(Names + 2, 2);
        const int64 Strings = Names + Read(Names + 4, 2);
        for (int32 I = 0; I < NameCount; ++I)
        {
            const int64 Entry = Names + 6 + 12LL * I;
            const uint32 Id = Read(Entry + 6, 2);
            if (Read(Entry, 2) != 3 || Read(Entry + 4, 2) != 0x409 || (Id != 1 && Id != 2 && Id != 4)) { continue; }
            FString Text;
            const int32 Length = Read(Entry + 8, 2);
            const int64 Start = Strings + Read(Entry + 10, 2);
            for (int32 At = 0; At + 1 < Length; At += 2) { Text.AppendChar(static_cast<TCHAR>(Read(Start + At, 2))); }
            Out->SetStringField(Id == 1 ? TEXT("family") : Id == 2 ? TEXT("style") : TEXT("full_name"), Text);
        }
    }
};

static void DescribeFontFace(const UFontFace* Face, const FJson& Response)
{
    FJson Out = MakeShared<FJsonObject>();
    const TArray<uint8>& Bytes = Face->FontFaceData->GetData();
    Out->SetNumberField(TEXT("bytes"), Bytes.Num());
    Out->SetStringField(TEXT("source"), Face->SourceFilename);
    FSHAHash Hash;
    FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num(), Hash.Hash);
    Out->SetStringField(TEXT("data_sha1"), Hash.ToString().ToLower());
    try { FFontTables{Bytes}.Describe(Out); }
    catch (const FFailure& Failure) { Out->SetStringField(TEXT("warning"), Failure.Message); }
    Response->SetObjectField(TEXT("font_face"), Out);
}

static void DescribeFont(const UFont* Font, const FJson& Response)
{
    const auto Typefaces = [](const FTypeface& Family)
    {
        TArray<TSharedPtr<FJsonValue>> Items;
        for (const FTypefaceEntry& Entry : Family.Fonts)
        {
            FJson Item = MakeShared<FJsonObject>();
            Item->SetStringField(TEXT("name"), Entry.Name.ToString());
            Item->SetStringField(TEXT("face"), GetPathNameSafe(Entry.Font.GetFontFaceAsset()));
            Item->SetNumberField(TEXT("sub_face"), Entry.Font.GetSubFaceIndex());
            Items.Add(JsonValue(Item));
        }
        return Items;
    };
    FJson Out = MakeShared<FJsonObject>();
    Out->SetBoolField(TEXT("runtime"), Font->FontCacheType == EFontCacheType::Runtime);
    Out->SetArrayField(TEXT("typefaces"), Typefaces(Font->CompositeFont.DefaultTypeface));
    Out->SetArrayField(TEXT("fallback_typefaces"), Typefaces(Font->CompositeFont.FallbackTypeface.Typeface));
    TArray<TSharedPtr<FJsonValue>> Sub;
    for (const FCompositeSubFont& Entry : Font->CompositeFont.SubTypefaces)
    {
        FJson Item = MakeShared<FJsonObject>();
        Item->SetStringField(TEXT("name"), Entry.EditorName.ToString());
        Item->SetStringField(TEXT("cultures"), Entry.Cultures);
        Item->SetArrayField(TEXT("typefaces"), Typefaces(Entry.Typeface));
        Sub.Add(JsonValue(Item));
    }
    Out->SetArrayField(TEXT("sub_typefaces"), Sub);
    Response->SetObjectField(TEXT("font"), Out);
}

static bool EditFont(UObject* Asset, const FJson& Op)
{
    const FString Kind = String(Op, TEXT("op"));
    if (Kind != TEXT("set_typeface") && Kind != TEXT("remove_typeface")) { return false; }
    UFont* Font = Cast<UFont>(Asset);
    Require(Font && Font->FontCacheType == EFontCacheType::Runtime, TEXT("Typefaces require a runtime Font"));
    const FString Family = String(Op, TEXT("family"), TEXT("default"), false);
    Require(Family == TEXT("default") || Family == TEXT("fallback"), TEXT("family must be default or fallback"));
    TArray<FTypefaceEntry>& Fonts = Family == TEXT("default") ? Font->CompositeFont.DefaultTypeface.Fonts :
        Font->CompositeFont.FallbackTypeface.Typeface.Fonts;
    const FName Name(*String(Op, TEXT("typeface")));
    const int32 Index = Fonts.IndexOfByPredicate([&](const FTypefaceEntry& Entry) { return Entry.Name == Name; });
    if (Kind == TEXT("remove_typeface"))
    {
        Require(Index != INDEX_NONE, TEXT("Typeface not found: ") + Name.ToString());
        Fonts.RemoveAt(Index);
    }
    else
    {
        const FString Path = String(Op, TEXT("face"));
        const UFontFace* Face = Cast<UFontFace>(LoadExactAsset(Path));
        Require(Face != nullptr, TEXT("Expected a Font Face: ") + Path);
        const int32 SubFace = Integer(Op, TEXT("sub_face"), 0);
        Require(SubFace >= 0, TEXT("sub_face must not be negative"));
        FTypefaceEntry& Entry = Index == INDEX_NONE ? Fonts.Emplace_GetRef(Name) : Fonts[Index];
        Entry.Font = FFontData(Face, SubFace);
    }
    Font->CompositeFont.MakeDirty();
    return true;
}

// Replacing keeps the asset and its hinting, loading and layout settings. Only the letters change.
static void ImportFontFace(const FJson& Request, const FJson& Response)
{
    const FString Package = PackagePath(Request);
    const FString Filename = AssetFilename(Package);
    const bool Dry = Boolean(Request, TEXT("dry_run"), true);
    const bool Replace = Boolean(Request, TEXT("replace"));
    FString Source = String(Request, TEXT("source"));
    Source.ReplaceInline(TEXT("\\"), TEXT("/"));
    Require(Source.EndsWith(TEXT(".ttf")) || Source.EndsWith(TEXT(".otf")), TEXT("Wrong file extension. Expected .ttf or .otf"));
    Response->SetBoolField(TEXT("dry_run"), Dry);
    TArray<uint8> Bytes;
    ReadImportSource(Source, Request, Response, Bytes);
    FFontTables{Bytes}.Describe(MakeShared<FJsonObject>());
    const bool Exists = FPackageName::DoesPackageExist(Package);
    FString Before;
    UFontFace* Face = nullptr;
    if (Exists)
    {
        Before = Revision(Filename);
        Response->SetStringField(TEXT("revision"), Before);
        Require(Replace, TEXT("Asset already exists: ") + Package);
        Require(Boolean(Request, TEXT("capture_revisions")) || String(Request, TEXT("expected_revision")) == Before,
            TEXT("Revision conflict: ") + Package);
        Face = Cast<UFontFace>(LoadExactAsset(Package));
        Require(Face != nullptr, TEXT("Replacement class mismatch. Expected a Font Face"));
    }
    else
    {
        Require(!Replace, TEXT("replace requires an existing asset"));
        Face = NewObject<UFontFace>(CreatePackage(*Package), FName(*FPackageName::GetLongPackageAssetName(Package)),
            RF_Public | RF_Standalone | RF_Transactional);
    }
    Response->SetStringField(TEXT("package"), Package);
    Face->Modify();
    // Give the face its own buffer. The font cache may still use the old one.
    Face->FontFaceData = MakeShared<FFontFaceData, ESPMode::ThreadSafe>(MoveTemp(Bytes));
    Face->SourceFilename = Source;
    if (Request->HasField(TEXT("hinting")))
    { SetNestedDefault(Face, TEXT("Hinting"), String(Request, TEXT("hinting"))); }
    if (Request->HasField(TEXT("loading_policy")))
    { SetNestedDefault(Face, TEXT("LoadingPolicy"), String(Request, TEXT("loading_policy"))); }
    DescribeFontFace(Face, Response);
    if (!Dry) { SaveStandaloneAsset(Face, Package, Filename, Before, Response); }
}
