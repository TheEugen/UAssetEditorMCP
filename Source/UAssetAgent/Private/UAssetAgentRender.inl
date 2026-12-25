// Offscreen scene rendering shared by PIE playback and Sequencer previews.
static void AppendTag(TArray64<uint8>& Out, const ANSICHAR* Tag) { Out.Append(reinterpret_cast<const uint8*>(Tag), 4); }
static void AppendInt(TArray64<uint8>& Out, uint32 Value) { Out.Append(reinterpret_cast<const uint8*>(&Value), 4); }

// Motion JPEG in an AVI container needs no codec library and plays in common players.
static void WriteMotionJpeg(const FString& File, const TArray<TArray64<uint8>>& Frames, int32 Width, int32 Height, double Fps)
{
    Require(!Frames.IsEmpty() && Fps > 0, TEXT("No video frames"));
    uint32 Largest = 0;
    int64 Movie = 4;
    for (const auto& Frame : Frames) { Largest = FMath::Max(Largest, uint32(Frame.Num())); Movie += 8 + Align(Frame.Num(), 2); }
    Require(Movie < (int64(1) << 30), TEXT("Video too large. Capture fewer or smaller frames."));
    const uint32 Rate = uint32(FMath::RoundToInt(Fps * 1000)), Count = Frames.Num(), Header = 4 + 8 + 56 + 12 + 8 + 56 + 8 + 40;
    TArray64<uint8> Out;
    Out.Reserve(Movie + 1024 + Count * 16);
    auto Ints = [&](std::initializer_list<uint32> Values) { for (uint32 Value : Values) { AppendInt(Out, Value); } };
    AppendTag(Out, "RIFF"); AppendInt(Out, uint32(4 + 8 + Header + 8 + Movie + 8 + Count * 16)); AppendTag(Out, "AVI ");
    AppendTag(Out, "LIST"); AppendInt(Out, Header); AppendTag(Out, "hdrl");
    AppendTag(Out, "avih"); AppendInt(Out, 56);
    Ints({uint32(FMath::RoundToInt(1000000 / Fps)), uint32(Largest * Fps), 0, 0x10, Count, 0, 1, Largest, uint32(Width), uint32(Height), 0, 0, 0, 0});
    AppendTag(Out, "LIST"); AppendInt(Out, 4 + 8 + 56 + 8 + 40); AppendTag(Out, "strl");
    AppendTag(Out, "strh"); AppendInt(Out, 56); AppendTag(Out, "vids"); AppendTag(Out, "MJPG");
    Ints({0, 0, 0, 1000, Rate, 0, Count, Largest, uint32(-1), 0, 0, uint32(Width) | (uint32(Height) << 16)});
    AppendTag(Out, "strf"); AppendInt(Out, 40);
    Ints({40, uint32(Width), uint32(Height), 1 | (24 << 16)}); AppendTag(Out, "MJPG"); Ints({uint32(Width * Height * 3), 0, 0, 0, 0});
    AppendTag(Out, "LIST"); AppendInt(Out, uint32(Movie)); AppendTag(Out, "movi");
    for (const auto& Frame : Frames)
    {
        AppendTag(Out, "00dc"); AppendInt(Out, uint32(Frame.Num())); Out.Append(Frame);
        if (Frame.Num() % 2) { Out.Add(0); }
    }
    AppendTag(Out, "idx1"); AppendInt(Out, Count * 16);
    uint32 Offset = 4;
    for (const auto& Frame : Frames)
    { AppendTag(Out, "00dc"); Ints({0x10, Offset, uint32(Frame.Num())}); Offset += 8 + uint32(Align(Frame.Num(), 2)); }
    Require(FFileHelper::SaveArrayToFile(Out, *File), TEXT("Could not save video"));
}

// The engine's Entry map is a small closed room. Keep it out of collision and captures.
static void ClearScene(UWorld* World)
{
    auto Hide = [](UPrimitiveComponent* Component)
    {
        if (!Component) { return; }
        Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Component->SetVisibility(false);
    };
    for (ULevel* Level : World->GetLevels())
    {
        for (const auto& Model : Level->ModelComponents) { Hide(Model); }
        for (AActor* Actor : Level->Actors)
        {
            if (auto* Brush = Cast<ABrush>(Actor)) { Hide(Brush->GetBrushComponent()); }
            // The default spectator pawn has a visible, solid sphere.
            if (Actor && Actor->IsA<APawn>()) { Actor->SetActorHiddenInGame(true); Actor->SetActorEnableCollision(false); }
        }
    }
}

struct FSceneRecorder
{
    TSet<FString> FailedMaterials;
    TWeakObjectPtr<USceneCaptureComponent2D> Camera;
    TArray<TArray64<uint8>> Video;
    bool RecordVideo = false;
    int32 Width = 0, Height = 0;

    void Open(UWorld* World, const FJson& Options, bool Lights)
    {
        Width = Integer(Options, TEXT("width"), 640);
        Height = Integer(Options, TEXT("height"), 360);
        Require(Width >= 64 && Width <= 1920 && Height >= 64 && Height <= 1080 && Width % 2 == 0 && Height % 2 == 0,
            TEXT("Capture size must be even, from 64x64 to 1920x1080"));
        Require(FApp::CanEverRender(), TEXT("Rendering is unavailable in this editor process"));
        RecordVideo = Boolean(Options, TEXT("video"));
        Lights = Boolean(Options, TEXT("lights"), Lights);
        FActorSpawnParameters Parameters;
        Parameters.ObjectFlags = RF_Transient;
        for (int32 I = 0; Lights && I < 3; ++I)
        {
            // A key light with shadows and two soft fills for scenes without lighting.
            const FRotator Angles[] = {{-45, 60, 0}, {-20, -130, 0}, {60, 0, 0}};
            const float Strength[] = {9, 3.5f, 1.5f};
            AActor* Light = World->SpawnActor<AActor>(Parameters);
            auto* Component = NewObject<UDirectionalLightComponent>(Light, NAME_None, RF_Transient);
            Light->SetRootComponent(Component);
            Component->SetMobility(EComponentMobility::Movable);
            Component->SetWorldRotation(Angles[I]);
            Component->SetIntensity(Strength[I]);
            Component->SetCastShadows(I == 0);
            Component->ForwardShadingPriority = 3 - I;
            Component->RegisterComponent();
        }
        auto* Actor = World->SpawnActor<ASceneCapture2D>(Parameters);
        Require(Actor != nullptr, TEXT("Cannot spawn capture camera"));
        Camera = Actor->GetCaptureComponent2D();
        auto* Target = NewObject<UTextureRenderTarget2D>(Actor, NAME_None, RF_Transient);
        Target->RenderTargetFormat = RTF_RGBA8_SRGB;
        Target->ClearColor = FLinearColor(.02f, .03f, .05f);
        Target->InitAutoFormat(Width, Height);
        Target->UpdateResourceImmediate(true);
        Camera->TextureTarget = Target;
        Camera->CaptureSource = SCS_FinalColorLDR;
        Camera->bCaptureEveryFrame = false;
        Camera->bCaptureOnMovement = false;
        Camera->bAlwaysPersistRenderingState = true;
        Camera->ShowFlags.SetCollision(Boolean(Options, TEXT("collision")));
        Camera->ShowFlags.SetMotionBlur(false);
        if (Lights) { Camera->ShowFlags.SetEyeAdaptation(false); }
    }

    static FTransform Pose(const FJson& Options)
    {
        const FVector Location = LevelVector(Options, TEXT("location"), FVector(0, -350, 120));
        const FVector Target = LevelVector(Options, TEXT("look_at"), FVector(0, 0, 90));
        const FVector R = LevelVector(Options, TEXT("rotation"), FVector::ZeroVector);
        return FTransform(Options->HasField(TEXT("rotation")) ? FRotator(R.X, R.Y, R.Z) : (Target - Location).Rotation(), Location);
    }

    void Save(const FTransform& View, float Fov, const FString& File)
    {
        Require(Camera.IsValid(), TEXT("Capture camera left the world"));
        Camera->FOVAngle = FMath::Clamp(Fov, 5.f, 170.f);
        Camera->GetOwner()->SetActorTransform(FTransform(View.GetRotation(), View.GetLocation()));
        // Materials compile when first drawn. Repeat until a capture requests nothing new.
        TArray<FColor> Pixels;
        auto* Target = Camera->TextureTarget.Get();
        for (int32 I = 0; I < 8; ++I)
        {
            Camera->CaptureScene();
            Require(Target->GameThread_GetRenderTargetResource()->ReadPixels(Pixels) && !Pixels.IsEmpty(), TEXT("Cannot read captured frame"));
            if (!GShaderCompilingManager || !GShaderCompilingManager->IsCompiling()) { break; }
            GShaderCompilingManager->FinishAllCompilation();
            GShaderCompilingManager->ProcessAsyncResults(false, true);
        }
        for (FColor& Pixel : Pixels) { Pixel.A = 255; }
        TArray64<uint8> Data;
        FImageUtils::PNGCompressImageArray(Target->SizeX, Target->SizeY, Pixels, Data);
        Require(!Data.IsEmpty() && FFileHelper::SaveArrayToFile(Data, *File), TEXT("Could not save frame PNG"));
        FindFailedMaterials(Camera->GetWorld());
        if (!RecordVideo) { return; }
        Data.Reset();
        Require(FImageUtils::CompressImage(Data, TEXT("jpg"), FImageView(Pixels.GetData(), Target->SizeX, Target->SizeY), 90),
            TEXT("Could not encode video frame"));
        Video.Add(MoveTemp(Data));
    }

    // Unreal silently substitutes the default material when one cannot compile.
    void FindFailedMaterials(UWorld* World)
    {
        for (TActorIterator<AActor> It(World); It; ++It)
        {
            TInlineComponentArray<UPrimitiveComponent*> Parts(*It);
            for (const auto* Part : Parts)
            {
                if (!Part->IsRegistered() || !Part->IsVisible()) { continue; }
                TArray<UMaterialInterface*> Used;
                Part->GetUsedMaterials(Used);
                for (UMaterialInterface* Material : Used)
                {
                    const FMaterialResource* Resource = Material ? Material->GetMaterialResource(World->GetFeatureLevel()) : nullptr;
                    if (Material && (!Resource || !Resource->GetGameThreadShaderMap()))
                    { FailedMaterials.Add(Material->GetOutermost()->GetName()); }
                }
            }
        }
    }

    void Finish(const FString& File, double Fps) const
    {
        WriteMotionJpeg(File, Video, Width, Height, Fps);
    }
};

static TUniquePtr<FSceneRecorder> SequenceRecorder;

// Called by the motion adapter, which evaluates the sequence between frames.
static void RenderSequenceScene(const FString& Directory)
{
    FJson Request, Result = MakeShared<FJsonObject>();
    try
    {
        FString Text;
        Require(FFileHelper::LoadFileToString(Text, *(Directory / TEXT("render.json"))) &&
            FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Request) && Request, TEXT("Invalid render request"));
        const FString Op = String(Request, TEXT("op"));
        UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
        Require(World != nullptr, TEXT("No editor world"));
        if (Op == TEXT("open"))
        {
            if (Boolean(Request, TEXT("empty"))) { ClearScene(World); }
            SequenceRecorder = MakeUnique<FSceneRecorder>();
            SequenceRecorder->Open(World, Object(Request, TEXT("options")), Boolean(Request, TEXT("lights")));
        }
        else if (Op == TEXT("frame"))
        {
            Require(SequenceRecorder.IsValid(), TEXT("Scene renderer is closed"));
            for (TActorIterator<AActor> It(World); It; ++It)
            {
                TInlineComponentArray<USkeletalMeshComponent*> Meshes(*It);
                for (auto* Mesh : Meshes)
                {
                    if (!Mesh->IsRegistered() || !Mesh->GetSkeletalMeshAsset()) { continue; }
                    Mesh->TickAnimation(0, false);
                    Mesh->RefreshBoneTransforms();
                    Mesh->UpdateBounds();
                    Mesh->MarkRenderTransformDirty();
                    Mesh->MarkRenderDynamicDataDirty();
                }
            }
            double Fov = 60;
            Request->TryGetNumberField(TEXT("fov"), Fov);
            SequenceRecorder->Save(FSceneRecorder::Pose(Request), float(Fov), Directory / String(Request, TEXT("file")));
        }
        else
        {
            double Fps = 0;
            Require(Op == TEXT("video") && SequenceRecorder.IsValid() && Request->TryGetNumberField(TEXT("fps"), Fps), TEXT("Invalid render operation"));
            SequenceRecorder->Finish(Directory / String(Request, TEXT("file")), Fps);
        }
        Result->SetArrayField(TEXT("failed_materials"), LevelStrings(SequenceRecorder->FailedMaterials.Array()));
        Result->SetBoolField(TEXT("ok"), true);
    }
    catch (const FFailure& Error)
    {
        Result->SetBoolField(TEXT("ok"), false);
        Result->SetStringField(TEXT("error"), Error.Message);
    }
    FString Text;
    FJsonSerializer::Serialize(Result.ToSharedRef(), TJsonWriterFactory<>::Create(&Text));
    FFileHelper::SaveStringToFile(Text, *(Directory / TEXT("render_result.json")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
}

static FAutoConsoleCommand RenderSequenceCommand(TEXT("UAssetAgent.RenderScene"), TEXT("Render one preview step for the UAssetAgent worker"),
    FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
    {
        FString Job;
        FGuid Id;
        // Only the isolated worker named on the command line may use this command, and only in its own folder.
        if (!FParse::Value(FCommandLine::Get(), TEXT("UAssetMotionWorker="), Job) || !FGuid::ParseExact(Job, EGuidFormats::Digits, Id)) { return; }
        RenderSequenceScene(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("UAssetAgent/Runs") /
            Id.ToString(EGuidFormats::Digits).ToLower()));
    }));
