static FJson TableRowValues(UDataTable* Table, const uint8* Data)
{
    FJson Values = MakeShared<FJsonObject>();
    for (TFieldIterator<FProperty> It(Table->GetRowStruct()); It; ++It)
    {
        if (It->HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated)) { continue; }
        FString Text;
        It->ExportTextItem_InContainer(Text, Data, nullptr, Table, PPF_None);
        Values->SetStringField(It->GetName(), Text);
    }
    return Values;
}

static void InspectTable(const FJson& Request, const FJson& Response)
{
    const FString Package = PackagePath(Request);
    UDataTable* Table = Cast<UDataTable>(LoadExactAsset(Package));
    Require(Table && Table->GetRowStruct(), TEXT("Expected a DataTable with a row struct"));
    Response->SetStringField(TEXT("revision"), Revision(AssetFilename(Package)));
    Response->SetStringField(TEXT("row_struct"), Table->GetRowStruct()->GetPathName());
    FJson Schema = MakeShared<FJsonObject>();
    for (TFieldIterator<FProperty> It(Table->GetRowStruct()); It; ++It)
    {
        if (It->HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated)) { continue; }
        FJson Column = MakeShared<FJsonObject>();
        Column->SetStringField(TEXT("type"), It->GetCPPType());
        Column->SetStringField(TEXT("authored_name"), It->GetAuthoredName());
        Column->SetBoolField(TEXT("editable"), EditableAssetField(*It) && !It->HasAnyPropertyFlags(CPF_ContainsInstancedReference | CPF_InstancedReference));
        Schema->SetObjectField(It->GetName(), Column);
    }
    Response->SetObjectField(TEXT("schema"), Schema);
    Response->SetNumberField(TEXT("total"), Table->GetRowMap().Num());
    if (Request->HasField(TEXT("row")))
    {
        const FName Row(*String(Request, TEXT("row")));
        const uint8* Data = Table->FindRowUnchecked(Row);
        Require(Data != nullptr, TEXT("Row not found: ") + Row.ToString());
        Response->SetStringField(TEXT("row"), Row.ToString());
        Response->SetObjectField(TEXT("fields"), TableRowValues(Table, Data));
        return;
    }
    const int32 Offset = Integer(Request, TEXT("offset"), 0);
    const int32 Limit = Integer(Request, TEXT("limit"), 100);
    Require(Offset >= 0 && Limit > 0 && Limit <= 1000, TEXT("Expected offset >= 0 and limit 1..1000"));
    TArray<FName> Names = Table->GetRowNames();
    Names.Sort(FNameLexicalLess());
    TArray<TSharedPtr<FJsonValue>> Page;
    for (int32 I = Offset; I < Names.Num() && Page.Num() < Limit; ++I)
    { Page.Add(MakeShared<FJsonValueString>(Names[I].ToString())); }
    Response->SetArrayField(TEXT("rows"), Page);
}

static void EditTableRow(UObject* Asset, const FJson& Op, const FJson& Response)
{
    UDataTable* Table = Cast<UDataTable>(Asset);
    Require(Table && Table->GetClass() == UDataTable::StaticClass() && Table->GetRowStruct(), TEXT("Expected a writable DataTable with a row struct"));
    const FString Name = String(Op, TEXT("row"));
    Require(Name.Len() < NAME_SIZE, TEXT("Row name too long"));
    const FName Row(*Name);
    Require(!Row.IsNone() && DataTableUtils::MakeValidName(Name) == Row, TEXT("Invalid DataTable row name"));
    const uint8* Original = Table->FindRowUnchecked(Row);
    const bool Add = String(Op, TEXT("op")) == TEXT("add_table_row");
    Require(Add ? Original == nullptr : Original != nullptr, Add ? TEXT("Row already exists") : TEXT("Row not found"));
    FStructOnScope Edited(Table->GetRowStruct());
    if (Original) { Table->GetRowStruct()->CopyScriptStruct(Edited.GetStructMemory(), Original); }
    if (!Add || Op->HasField(TEXT("fields")))
    { PatchStructFields(Table, Table->GetRowStruct(), Edited.GetStructMemory(), Object(Op, TEXT("fields"))); }
    Table->Modify();
    Table->AddRow(Row, *reinterpret_cast<const FTableRowBase*>(Edited.GetStructMemory()));
    FJson Changes = Response->HasField(TEXT("changed_rows")) ? Object(Response, TEXT("changed_rows")) : MakeShared<FJsonObject>();
    Changes->SetObjectField(Name, TableRowValues(Table, Table->FindRowUnchecked(Row)));
    Response->SetObjectField(TEXT("changed_rows"), Changes);
}
