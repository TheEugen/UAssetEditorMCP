// A dedicated offscreen editor owns the PIE session. Never run on the live editor inbox.
#if PLATFORM_WINDOWS
struct FPlaybackJob
{
    explicit FPlaybackJob(const FString& InRun) : Run(InRun) {}
    FString Run;
    double Deadline = FPlatformTime::Seconds() + 120;
    FJson Request;
    FJson Response = MakeShared<FJsonObject>();
    TWeakObjectPtr<USkeletalMeshComponent> Body;
    TWeakObjectPtr<USphereComponent> Hand, Prop;
    TArray<TSharedPtr<FJsonValue>> Samples;
    int32 Steps = 0;
    bool Ending = false;

    void Start()
    {
        FString Text;
        Require(FFileHelper::LoadFileToString(Text, *(Run / TEXT("request.json"))) &&
            FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Request) && Request &&
            String(Request, TEXT("action")) == TEXT("animation_pie") && Boolean(Request, TEXT("disposable")),
            TEXT("Playback requires a disposable project"));
        Steps = Integer(Request, TEXT("steps"), 60);
        const int32 Fps = Integer(Request, TEXT("fps"), 30);
        Require(Steps > 0 && Steps <= 600 && Fps >= 10 && Fps <= 120, TEXT("Expected 1-600 steps at 10-120 fps"));
        Require(GEditor && !GEditor->IsPlaySessionInProgress() && !GEditor->PlayWorld, TEXT("PIE already active"));
        FApp::SetFixedDeltaTime(1.0 / Fps);
        FApp::SetUseFixedTimeStep(true);
        FRequestPlaySessionParams Params;
        Params.bAllowOnlineSubsystem = false;
        ULevelEditorPlaySettings* Settings = NewObject<ULevelEditorPlaySettings>();
        Settings->SetPlayNetMode(EPlayNetMode::PIE_Standalone);
        Settings->SetPlayNumberOfClients(1);
        Settings->SetRunUnderOneProcess(true);
        Params.EditorPlaySettings = Settings;
        GEditor->RequestPlaySession(Params);
        Response->SetNumberField(TEXT("fps"), Fps);
    }

    void Spawn(UWorld* World)
    {
        auto* Mesh = Cast<USkeletalMesh>(LoadExactAsset(String(Request, TEXT("mesh"))));
        UObject* Source = LoadExactAsset(String(Request, TEXT("asset")));
        auto* Clip = Cast<UAnimSequenceBase>(Source);
        auto* Anim = Cast<UAnimBlueprint>(Source);
        Require(Mesh && Mesh->GetSkeleton() && ((Clip && Clip->GetSkeleton() == Mesh->GetSkeleton() &&
            (Source->IsA<UAnimSequence>() || Source->IsA<UAnimMontage>())) ||
            (Anim && Anim->GeneratedClass && Anim->TargetSkeleton == Mesh->GetSkeleton())), TEXT("Incompatible playback asset"));
        AActor* Owner = World->SpawnActor<AActor>();
        Require(Owner != nullptr, TEXT("Cannot spawn playback actor"));
        Body = NewObject<USkeletalMeshComponent>(Owner);
        Owner->SetRootComponent(Body.Get());
        Body->SetSkeletalMeshAsset(Mesh);
        Body->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        Body->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
        if (Anim) { Body->SetAnimInstanceClass(Anim->GeneratedClass); }
        else { Body->SetAnimationMode(EAnimationMode::AnimationSingleNode); }
        Body->RegisterComponent();
        UAnimInstance* Instance = Body->GetAnimInstance();
        Require(Instance != nullptr, TEXT("No animation instance"));
        Instance->SetRootMotionMode(ERootMotionMode::RootMotionFromEverything);
        if (Clip)
        {
            // The single-node instance registers montage slots when assigning
            // its asset. Direct Montage_Play advances time without a slot pose.
            Body->PlayAnimation(Clip, false);
            if (auto* Montage = Cast<UAnimMontage>(Source))
            { Require(Body->GetAnimInstance()->Montage_IsPlaying(Montage), TEXT("Montage playback failed")); }
        }
        if (Request->HasField(TEXT("prop")))
        {
            FJson Options = Object(Request, TEXT("prop"));
            const FName Socket(*String(Options, TEXT("bone")));
            Require(Body->DoesSocketExist(Socket), TEXT("Unknown contact bone or socket"));
            Hand = NewObject<USphereComponent>(Owner);
            Hand->InitSphereRadius(5);
            Hand->SetupAttachment(Body.Get(), Socket);
            Hand->SetCollisionProfileName(TEXT("BlockAllDynamic"));
            Hand->RegisterComponent();
            AActor* Target = World->SpawnActor<AActor>();
            Require(Target != nullptr, TEXT("Cannot spawn physics prop"));
            Prop = NewObject<USphereComponent>(Target);
            Target->SetRootComponent(Prop.Get());
            Prop->InitSphereRadius(10);
            Prop->SetCollisionProfileName(TEXT("PhysicsActor"));
            Prop->RegisterComponent();
            Prop->SetWorldLocation(LevelVector(Options, TEXT("location"), Hand->GetComponentLocation() + FVector(14, 0, 0)));
            Prop->SetEnableGravity(false);
            Prop->SetSimulatePhysics(true);
            Require(Prop->IsSimulatingPhysics(), TEXT("Physics simulation unavailable"));
        }
    }

    void Sample()
    {
        Require(Body.IsValid() && Body->GetAnimInstance(), TEXT("Playback actor disappeared"));
        auto* Instance = Body->GetAnimInstance();
        FJson Row = MakeShared<FJsonObject>();
        Row->SetNumberField(TEXT("step"), Samples.Num());
        Row->SetNumberField(TEXT("time"), GEditor->PlayWorld->GetTimeSeconds());
        const auto Motion = Instance->ConsumeExtractedRootMotion(1.f);
        if (Motion.bHasRootMotion) { Body->GetOwner()->AddActorLocalTransform(Motion.GetRootMotionTransform()); }
        Row->SetObjectField(TEXT("actor"), DescribeLevelTransform(Body->GetOwner()));
        if (auto* Montage = Instance->GetCurrentActiveMontage())
        {
            Row->SetStringField(TEXT("section"), Instance->Montage_GetCurrentSection(Montage).ToString());
            Row->SetNumberField(TEXT("position"), Instance->Montage_GetPosition(Montage));
            if (const auto* Active = Instance->GetActiveInstanceForMontage(Montage))
            { Row->SetNumberField(TEXT("weight"), Active->GetWeight()); }
        }
        if (Request->HasField(TEXT("machine")))
        {
            const FName Name(*String(Request, TEXT("machine")));
            const int32 Index = Instance->GetStateMachineIndex(Name);
            const auto* Machine = Instance->GetStateMachineInstanceFromName(Name);
            const auto* Description = Instance->GetStateMachineInstanceDesc(Name);
            Require(Index != INDEX_NONE && Machine && Description, TEXT("Missing state machine"));
            Row->SetStringField(TEXT("state"), Instance->GetCurrentStateName(Index).ToString());
            Row->SetNumberField(TEXT("machine_weight"), Instance->GetInstanceMachineWeight(Index));
            FJson Weights = MakeShared<FJsonObject>();
            for (int32 I = 0; I < Description->States.Num(); ++I)
            {
                const float Weight = Machine->GetStateWeight(I);
                if (Weight > 0) { Weights->SetNumberField(Description->States[I].StateName.ToString(), Weight); }
            }
            Row->SetObjectField(TEXT("state_weights"), Weights);
            TArray<TSharedPtr<FJsonValue>> Transitions;
            for (int32 I = 0; I < Description->Transitions.Num(); ++I)
            {
                if (!Machine->IsTransitionActive(I)) { continue; }
                FJson Active = MakeShared<FJsonObject>();
                Active->SetNumberField(TEXT("index"), I);
                Active->SetNumberField(TEXT("elapsed"), Instance->GetInstanceTransitionTimeElapsed(Index, I));
                Transitions.Add(JsonValue(Active));
            }
            Row->SetArrayField(TEXT("transitions"), Transitions);
        }
        TArray<FString> Notifies;
        for (const auto& Ref : Instance->NotifyQueue.AnimNotifies)
        { if (const auto* Event = Ref.GetNotify()) { Notifies.Add(Event->NotifyName.ToString()); } }
        Row->SetArrayField(TEXT("notifies"), LevelStrings(Notifies));
        if (Hand.IsValid() && Prop.IsValid())
        {
            const FVector P = Prop->GetComponentLocation(), V = Prop->GetPhysicsLinearVelocity();
            const FVector H = Hand->GetComponentLocation();
            Row->SetArrayField(TEXT("hand_cm"), LevelVector(H.X, H.Y, H.Z));
            Row->SetArrayField(TEXT("prop_cm"), LevelVector(P.X, P.Y, P.Z));
            Row->SetArrayField(TEXT("velocity_cm_s"), LevelVector(V.X, V.Y, V.Z));
            Row->SetNumberField(TEXT("sphere_gap_cm"), FVector::Dist(P, H) - 15);
        }
        Samples.Add(JsonValue(Row));
    }

    bool Tick()
    {
        try
        {
            Require(FPlatformTime::Seconds() < Deadline, TEXT("PIE timed out"));
            if (!Request) { Start(); return true; }
            if (!Ending)
            {
                if (!GEditor->PlayWorld || !GEditor->PlayWorld->HasBegunPlay())
                { Require(Samples.IsEmpty(), TEXT("PIE stopped during playback")); return true; }
                if (!Body.IsValid() && Samples.IsEmpty()) { Spawn(GEditor->PlayWorld); }
                Sample();
                if (Samples.Num() <= Steps) { return true; }
                GEditor->RequestEndPlayMap();
                Ending = true;
                return true;
            }
            if (GEditor->PlayWorld || GEditor->IsPlaySessionInProgress()) { return true; }
            Response->SetBoolField(TEXT("ok"), true);
            Response->SetArrayField(TEXT("samples"), Samples);
            Response->SetBoolField(TEXT("stopped"), true);
        }
        catch (const FFailure& Error)
        {
            if (GEditor && GEditor->PlayWorld) { GEditor->RequestEndPlayMap(); }
            Response->SetBoolField(TEXT("ok"), false);
            Response->SetStringField(TEXT("error"), Error.Message);
        }
        Response->SetNumberField(TEXT("protocol_version"), ProtocolVersion);
        Response->SetBoolField(TEXT("saved"), false);
        FString Text;
        FJsonSerializer::Serialize(Response.ToSharedRef(), TJsonWriterFactory<>::Create(&Text));
        FFileHelper::SaveStringToFile(Text, *(Run / TEXT("response.json")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        FPlatformMisc::RequestExit(false);
        return false;
    }
};
#endif
