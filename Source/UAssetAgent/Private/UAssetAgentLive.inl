// The editor consumes only its own session's requests. The commandlet owns
// speculative changes and exits before the editor checks the target again.
#if PLATFORM_WINDOWS
static FTSTicker::FDelegateHandle LiveTicker;
static FString LiveInbox;
static FString LiveMarker;

static void RequireEditorIdle()
{
    Require(IsInGameThread() && GEditor && !IsEngineExitRequested() && !IsGarbageCollecting() && !GIsSlowTask &&
        !UE::IsSavingPackage() && !GIsTransacting && !GEditor->IsTransactionActive() &&
        !GEditor->PlayWorld && !GEditor->IsPlaySessionInProgress(),
        TEXT("Editor busy, saving, transacting or playing. Retry once idle."));
}

static void CheckLiveTarget(const FString& Package, const FString& Filename, bool Create, const FString& Before)
{
    RequireEditorIdle();
    UPackage* Loaded = FindPackage(nullptr, *Package);
    Require(!Loaded || !Loaded->IsDirty(), TEXT("Unsaved editor changes. Save or revert the target in Unreal first."));
    IFileManager& Files = IFileManager::Get();
    Require(!Files.FileExists(*FPaths::ChangeExtension(Filename, TEXT("umap"))) &&
        !Files.FileExists(*FPaths::ChangeExtension(Filename, TEXT("uexp"))) &&
        !Files.FileExists(*FPaths::ChangeExtension(Filename, TEXT("ubulk"))), TEXT("Unsupported live package"));
    if (Create)
    {
        Require(!Loaded && !Files.FileExists(*Filename) && !FPackageName::DoesPackageExist(Package),
            TEXT("Asset already exists in the editor or on disk"));
    }
    else
    {
        Require(!Files.IsReadOnly(*Filename), TEXT("Asset is read-only"));
        Require(Revision(Filename) == Before, TEXT("Revision conflict. Inspect the Blueprint again."));
    }
}

#include "UAssetAgentLiveBatch.inl"

static void LiveRequest(const FJson& Request, const FJson& Response)
{
    const FString Action = String(Request, TEXT("action"));
    if (Action == TEXT("live_dirty"))
    {
        const FString Map = PackagePath(Request);
        const FString External = ULevel::GetExternalActorsPath(Map) + TEXT("/");
        bool Dirty = false;
        for (TObjectIterator<UPackage> It; It && !Dirty; ++It)
        { Dirty = It->IsDirty() && (It->GetName() == Map || It->GetName().StartsWith(External)); }
        Response->SetBoolField(TEXT("editor_dirty"), Dirty);
        return;
    }
    RequireEditorIdle();
    if (Action == TEXT("live_check")) { return; }
    if (Action == TEXT("live_publish")) { PublishLiveBatch(Request, Response); return; }
    const FString Package = PackagePath(Request);
    if (Action == TEXT("inspect") || Action == TEXT("components"))
    {
        Execute(Request, Response);
        UPackage* Loaded = FindPackage(nullptr, *Package);
        Response->SetBoolField(TEXT("editor_dirty"), Loaded && Loaded->IsDirty());
        return;
    }
    Require(Action == TEXT("create") || Action == TEXT("apply"), TEXT("Unsupported live action"));
    const bool Create = Action == TEXT("create");
    const FString Before = Create ? FString() : String(Request, TEXT("expected_revision"));
    const FString Filename = AssetFilename(Package);
    CheckLiveTarget(Package, Filename, Create, Before);
    if (!Request->HasField(TEXT("stage"))) { return; }
    FGuid Stage;
    Require(FGuid::ParseExact(String(Request, TEXT("stage")), EGuidFormats::Digits, Stage), TEXT("Invalid live stage"));
    const FString Run = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Runs") /
        Stage.ToString(EGuidFormats::Digits).ToLower());
    // Bind this package to the commandlet request, even if two assets in
    // different folders happen to share the same short name.
    FString BatchText;
    FJson Batch;
    Require(FFileHelper::LoadFileToString(BatchText, *(Run / TEXT("request.json"))) &&
        FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(BatchText), Batch) && Batch &&
        String(Batch, TEXT("action")) == TEXT("stage_") + Action && PackagePath(Batch) == Package &&
        !Boolean(Batch, TEXT("dry_run")) && (Create || String(Batch, TEXT("expected_revision")) == Before),
        TEXT("Staged request does not match the live edit"));
    const FString Staged = Run / TEXT("Staged") / FPaths::GetCleanFilename(Filename);
    const FString After = String(Request, TEXT("staged_revision"));
    Require(Revision(Staged) == After, TEXT("Staged Blueprint changed"));
    IFileManager& Files = IFileManager::Get();
    if (!Create)
    {
        const FString Backup = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Backups") /
            FGuid::NewGuid().ToString(EGuidFormats::Digits) / FPaths::GetCleanFilename(Filename));
        Require(Files.MakeDirectory(*FPaths::GetPath(Backup), true) && Files.Copy(*Backup, *Filename, false) == COPY_OK &&
            Revision(Backup) == Before, TEXT("Could not verify Blueprint backup"));
        Response->SetStringField(TEXT("backup"), Backup);
    }
    Require(Files.MakeDirectory(*FPaths::GetPath(Filename), true), TEXT("Cannot create asset directory"));
    UPackage* Loaded = FindPackage(nullptr, *Package);
    if (Loaded)
    {
        Require(Loaded->IsFullyLoaded() && !Loaded->ContainsMap(), TEXT("Target is not a fully loaded asset package"));
        ResetLoaders(Loaded);
    }
    CheckLiveTarget(Package, Filename, Create, Before);
    Response->SetBoolField(TEXT("save_attempted"), true);
    Require(MoveFileExW(*Staged, *Filename, Create ? 0 : MOVEFILE_REPLACE_EXISTING) != 0,
        TEXT("Cannot publish staged Blueprint"));
    Response->SetBoolField(TEXT("saved"), true);
    Response->SetStringField(TEXT("revision"), After);
    Require(Revision(Filename) == After, TEXT("Published Blueprint changed. Inspect before retrying."));
    if (Loaded)
    {
        FText Error;
        const bool Reloaded = UPackageTools::ReloadPackages({Loaded}, Error, EReloadPackagesInteractionMode::AssumeNegative);
        Require(Reloaded, TEXT("Saved but editor reload failed. Do not retry the edit. ") + Error.ToString());
    }
    FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().ScanFilesSynchronous({Filename}, true);
    Response->SetBoolField(TEXT("editor_reloaded"), Loaded != nullptr);
}

static bool TickLiveEditor(float)
{
    if (!IsInGameThread() || !GEditor || IsEngineExitRequested()) { return true; }
    IFileManager& Files = IFileManager::Get();
    const FString Pending = LiveInbox / TEXT("pending.json");
    const FString Claimed = LiveInbox / TEXT("claimed.json");
    if (!Files.FileExists(*Pending) || !MoveFileExW(*FPaths::ConvertRelativePathToFull(Pending),
        *FPaths::ConvertRelativePathToFull(Claimed), 0)) { return true; }
    FString Text;
    FJson Request;
    FGuid Id;
    FString IdText;
    if (Files.FileSize(*Claimed) > 4 * 1024 * 1024 || !FFileHelper::LoadFileToString(Text, *Claimed) ||
        !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Request) || !Request ||
        !Request->TryGetStringField(TEXT("id"), IdText) || !FGuid::ParseExact(IdText, EGuidFormats::Digits, Id))
    {
        Files.Delete(*Claimed, false);
        return true;
    }
    FJson Response = MakeShared<FJsonObject>();
    Response->SetNumberField(TEXT("protocol_version"), ProtocolVersion);
    Response->SetBoolField(TEXT("live_editor"), true);
    Response->SetBoolField(TEXT("saved"), false);
    try
    {
        double Deadline = 0;
        Require(Request->TryGetNumberField(TEXT("expires"), Deadline) && FDateTime::UtcNow().ToUnixTimestamp() < Deadline,
            TEXT("Live request expired before the editor accepted it"));
        LiveRequest(Request, Response);
        Response->SetBoolField(TEXT("ok"), true);
    }
    catch (const FFailure& Error)
    {
        Response->SetBoolField(TEXT("ok"), false);
        Response->SetStringField(TEXT("error"), Error.Message);
    }
    const FString Result = LiveInbox / (Id.ToString(EGuidFormats::Digits).ToLower() + TEXT(".json"));
    Text.Reset();
    Files.Delete(*Claimed, false);
    if (FJsonSerializer::Serialize(Response.ToSharedRef(), TJsonWriterFactory<>::Create(&Text)) &&
        FFileHelper::SaveStringToFile(Text, *(Result + TEXT(".tmp")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
    { Files.Move(*Result, *(Result + TEXT(".tmp")), false); }
    return true;
}
#endif

void StartLiveEditor()
{
#if PLATFORM_WINDOWS
    if (!GIsEditor || IsRunningCommandlet() || !FPaths::IsProjectFilePathSet()) { return; }
    // UE 5.4's Control Rig track factory requires level editor modes and
    // asserts in a commandlet. Run this one job in a separate offscreen editor.
    FString Job;
    if (FParse::Value(FCommandLine::Get(), TEXT("UAssetMotionWorker="), Job))
    {
        FGuid Id;
        if (!FGuid::ParseExact(Job, EGuidFormats::Digits, Id)) { return; }
        const FString Run = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Runs") /
            Id.ToString(EGuidFormats::Digits).ToLower());
        FCoreDelegates::OnFEngineLoopInitComplete.AddLambda([Run]()
        {
            if (FParse::Param(FCommandLine::Get(), TEXT("UAssetAgentPlayback")))
            {
                TSharedRef<FPlaybackJob> Playback = MakeShared<FPlaybackJob>(Run);
                LiveTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
                    [Playback](float) { return Playback->Tick(); }));
                return;
            }
            LiveTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Run](float)
            {
                const FString Params = FString::Printf(TEXT("-Request=\"%s\" -Response=\"%s\""),
                    *(Run / TEXT("request.json")), *(Run / TEXT("response.json")));
                NewObject<UUAssetAgentCommandlet>()->Main(Params);
                // Retargeting schedules a content browser callback on the editor's
                // next tick. Let it release its level editor window before shutdown.
                LiveTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
                {
                    FPlatformMisc::RequestExit(false);
                    return false;
                }), 1.0f);
                return false;
            }), 0.5f);
        });
        return;
    }
    bool Enabled = false;
    GConfig->GetBool(TEXT("UAssetAgent"), TEXT("LiveEditor"), Enabled, GEngineIni);
    if (!Enabled && !FParse::Param(FCommandLine::Get(), TEXT("UAssetAgentLive"))) { return; }
    const FString Root = FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Live");
    const FString Session = FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower();
    LiveInbox = Root / Session;
    LiveMarker = Root / FString::Printf(TEXT("%u.session"), FPlatformProcess::GetCurrentProcessId());
    if (IFileManager::Get().MakeDirectory(*LiveInbox, true) &&
        FFileHelper::SaveStringToFile(Session, *LiveMarker, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
    { LiveTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&TickLiveEditor), 0.1f); }
#endif
}

void StopLiveEditor()
{
#if PLATFORM_WINDOWS
    if (LiveTicker.IsValid()) { FTSTicker::RemoveTicker(LiveTicker); }
    if (!LiveMarker.IsEmpty()) { IFileManager::Get().Delete(*LiveMarker, false); }
#endif
}
