// Import many files in one process. Each item succeeds or fails on its own.
static void ImportItems(const FJson& Request, const FJson& Response)
{
    const bool Dry = Boolean(Request, TEXT("dry_run"), true);
    Response->SetBoolField(TEXT("dry_run"), Dry);
    FGuid Batch;
    Require(FGuid::ParseExact(String(Request, TEXT("batch")), EGuidFormats::Digits, Batch), TEXT("Invalid batch"));
    const FString Folder = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Batches") /
        Batch.ToString(EGuidFormats::Digits).ToLower());
    // Held until this process ends. If the runner was stopped, its worker may still be importing.
    const TUniquePtr<FArchive> Lock(IFileManager::Get().CreateFileWriter(*(Folder / TEXT("worker.lock"))));
    Require(Lock.IsValid(), TEXT("An earlier Unreal process still works on this batch. Wait for it, then continue the run"));
    const auto Items = Array(Request, TEXT("items"));
    Require(!Items.IsEmpty() && Items.Num() <= 100, TEXT("Supply 1 to 100 items"));
    TArray<TSharedPtr<FJsonValue>> Results;
    for (const auto& Value : Items)
    {
        if (IFileManager::Get().FileExists(*(Folder / TEXT("cancel")))) { Response->SetBoolField(TEXT("cancelled"), true); break; }
        const FJson Item = AsObject(Value);
        FJson Result = MakeShared<FJsonObject>();
        const double Start = FPlatformTime::Seconds();
        try
        {
            const FString Action = String(Item, TEXT("action"));
            Require(Action.StartsWith(TEXT("import_")), TEXT("Invalid import item"));
            Item->SetBoolField(TEXT("dry_run"), Dry);
            if (Action == TEXT("import_font")) { ImportFontFace(Item, Result); }
            else { ImportAction(Action, Item, Result); }
            if (Result->HasField(TEXT("staged")))
            {
                if (!Response->HasField(TEXT("staged"))) { Response->SetObjectField(TEXT("staged"), MakeShared<FJsonObject>()); }
                const FJson Plan = Object(Response, TEXT("staged"));
                const FJson Staged = Object(Result, TEXT("staged"));
                for (const auto& Pair : Staged->Values) { Require(!Plan->HasField(Pair.Key), TEXT("Duplicate target: ") + Pair.Key); }
                for (const auto& Pair : Staged->Values) { Plan->SetField(Pair.Key, Pair.Value); }
            }
            Result->SetBoolField(TEXT("ok"), true);
        }
        catch (const FFailure& Failure)
        {
            Result->SetBoolField(TEXT("ok"), false);
            Result->SetStringField(TEXT("error"), Failure.Message);
        }
        Result->SetField(TEXT("index"), Item->TryGetField(TEXT("index")));
        Result->SetNumberField(TEXT("seconds"), FPlatformTime::Seconds() - Start);
        Results.Add(JsonValue(Result));
        // The runner reads this line if Unreal stops before it writes a response.
        FString Line;
        FJsonSerializer::Serialize(Result.ToSharedRef(), TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Line));
        Require(FFileHelper::SaveStringToFile(Line + TEXT("\n"), *(Folder / TEXT("progress.jsonl")),
            FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_Append), TEXT("Cannot record progress"));
        CollectGarbage(RF_NoFlags);
    }
    Response->SetArrayField(TEXT("items"), Results);
}
