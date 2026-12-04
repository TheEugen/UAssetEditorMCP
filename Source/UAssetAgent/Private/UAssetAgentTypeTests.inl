IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUAssetAgentStructTableTest, "UAssetAgent.TypeDefinitions.StructTable",
    EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FUAssetAgentStructTableTest::RunTest(const FString& Parameters)
{
    using namespace UAssetAgentTests;
    try
    {
        const FString Root = TestRoot();
        const FString StructPath = Root + TEXT("/Schema");
        UUserDefinedStruct* Struct = FStructureEditorUtils::CreateUserDefinedStruct(
            CreatePackage(*StructPath), TEXT("Schema"), RF_Public | RF_Standalone);
        Require(Struct != nullptr, TEXT("Could not create fixture struct"));
        const FGuid Field = FStructureEditorUtils::GetVarDesc(Struct)[0].VarGuid;
        FEdGraphPinType Integer;
        Integer.PinCategory = UEdGraphSchema_K2::PC_Int;
        Require(FStructureEditorUtils::ChangeVariableType(Struct, Field, Integer) &&
            FStructureEditorUtils::RenameVariable(Struct, Field, TEXT("Count")), TEXT("Could not define fixture field"));
        Save(Struct);
        const FString TablePath = Root + TEXT("/Table");
        UDataTable* Table = NewObject<UDataTable>(CreatePackage(*TablePath), TEXT("Table"), RF_Public | RF_Standalone);
        Table->RowStruct = Struct;
        Require(Table->CreateTableFromJSONString(TEXT("[{\"Name\":\"Saved\",\"Count\":19}]")).IsEmpty(), TEXT("Could not create fixture row"));
        Save(Table);
        const FString TableBefore = Revision(AssetFilename(TablePath));
        FJson Request = Json(TEXT(R"({"action":"asset_apply","dry_run":false,"operations":[
            {"op":"rename_struct_field","field":"Count","name":"RenamedCount"},
            {"op":"add_struct_field","name":"Added","type":{"category":"bool"},"default":"True"}]})"));
        Request->SetStringField(TEXT("asset"), StructPath);
        Request->SetStringField(TEXT("expected_revision"), Revision(AssetFilename(StructPath)));
        FJson Expected = MakeShared<FJsonObject>();
        Expected->SetStringField(StructPath, Revision(AssetFilename(StructPath)));
        Expected->SetStringField(TablePath, TableBefore);
        Request->SetObjectField(TEXT("expected_revisions"), Expected);
        FJson Result = MakeShared<FJsonObject>();
        Execute(Request, Result);
        TestTrue(TEXT("Schema and table saved"), Boolean(Result, TEXT("saved")));
        TestEqual(TEXT("Table backup preserves original bytes"),
            Revision(String(Object(Result, TEXT("backups")), *TablePath)), TableBefore);
        const auto* Property = CastFieldChecked<FIntProperty>(FStructureEditorUtils::GetPropertyByGuid(Struct, Field));
        TestEqual(TEXT("Row value survives field rename"), Property->GetPropertyValue_InContainer(Table->FindRowUnchecked(TEXT("Saved"))), 19);
        UE_LOG(LogTemp, Display, TEXT("TypeTableFixture %s"), *TablePath);
    }
    catch (const UAssetAgent::FFailure& Failure) { AddError(Failure.Message); }
    return true;
}
