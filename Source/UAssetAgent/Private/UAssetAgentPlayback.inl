// A dedicated offscreen editor owns the PIE session. Never run on the live editor inbox.
#if PLATFORM_WINDOWS
static FRotator PlaybackRotation(const FJson& Options, const TCHAR* Field)
{
    const FVector R = LevelVector(Options, Field, FVector::ZeroVector);
    return FRotator(R.X, R.Y, R.Z);
}

// Closest distance between two convex bodies by alternating projections. Zero when overlapping.
static float PlaybackGap(const FBodyInstance& A, const FBodyInstance& B, const FVector& Start)
{
    FVector OnA = Start, OnB = Start;
    float Squared = MAX_flt;
    for (int32 I = 0; I < 6; ++I)
    {
        float Distance = 0;
        if (!A.GetSquaredDistanceToBody(OnB, Distance, OnA)) { return MAX_flt; }
        if (Distance <= 0) { return 0; }
        if (!B.GetSquaredDistanceToBody(OnA, Squared, OnB)) { return MAX_flt; }
        if (Squared <= 0) { return 0; }
    }
    return FMath::Sqrt(Squared);
}

struct FPlaybackProp
{
    FString Name;
    TWeakObjectPtr<UPrimitiveComponent> Mesh;
};

struct FPlaybackWarp
{
    FString Name;
    FTransform Target;
    float End = -1;
    bool Done = false;
};

struct FPlaybackJob
{
    explicit FPlaybackJob(const FString& InRun) : Run(InRun) {}
    FString Run;
    double Deadline = FPlatformTime::Seconds() + 600; // Includes shader compilation. The client enforces its own timeout.
    FJson Request;
    FJson Response = MakeShared<FJsonObject>();
    TWeakObjectPtr<USkeletalMeshComponent> Body;
    TWeakObjectPtr<USphereComponent> Hand, Prop;
    TArray<TSharedPtr<FJsonValue>> Samples;
    int32 Steps = 0;
    bool Ending = false;
    TWeakObjectPtr<ACharacter> Character;
    TUniquePtr<FSceneRecorder> Recorder;
    FTransform View;
    float Fov = 60;
    TArray<FPlaybackProp> Props;
    TArray<FPlaybackWarp> Warps;
    TWeakObjectPtr<UAnimMontage> WarpMontage;
    TArray<FString> Images;
    TArray<TSharedPtr<FJsonValue>> Contacts, WarpResults;
    TMap<FString, FJson> OpenContacts;
    FVector FeetStart = FVector::ZeroVector;
    int32 Every = 0;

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
        if (!Request->HasField(TEXT("map"))) { ClearScene(World); }
        const FJson Origin = Request->HasField(TEXT("origin")) ? Object(Request, TEXT("origin")) : MakeShared<FJsonObject>();
        const FTransform Start(PlaybackRotation(Origin, TEXT("rotation")), LevelVector(Origin, TEXT("location"), FVector::ZeroVector));
        const bool HasWarps = Request->HasField(TEXT("warp_targets"));
        AActor* Owner = nullptr;
        if (HasWarps || Request->HasField(TEXT("character"))) { Owner = SpawnCharacter(World, Start); }
        else
        {
            Owner = World->SpawnActor<AActor>();
            Require(Owner != nullptr, TEXT("Cannot spawn playback actor"));
            Body = NewObject<USkeletalMeshComponent>(Owner);
            Owner->SetRootComponent(Body.Get());
            Owner->SetActorTransform(Start);
        }
        Body->SetSkeletalMeshAsset(Mesh);
        const bool Physical = Boolean(Request, TEXT("physics_body"), Request->HasField(TEXT("props")));
        Require(!Physical || Mesh->GetPhysicsAsset(), TEXT("Body contacts require a physics asset on the skeletal mesh"));
        if (Physical)
        {
            Body->SetCollisionProfileName(TEXT("CharacterMesh"));
            Body->SetCollisionResponseToAllChannels(ECR_Block);
            Body->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
            Body->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
        }
        else { Body->SetCollisionEnabled(ECollisionEnabled::NoCollision); }
        Body->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
        if (Anim) { Body->SetAnimInstanceClass(Anim->GeneratedClass); }
        else { Body->SetAnimationMode(EAnimationMode::AnimationSingleNode); }
        if (!Body->IsRegistered()) { Body->RegisterComponent(); }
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
        for (const auto& Value : Array(Request, TEXT("link_layers")))
        {
            FString Path;
            Require(Anim && Value->TryGetString(Path), TEXT("link_layers requires an animation Blueprint asset and package paths"));
            auto* Layer = Cast<UAnimBlueprint>(LoadExactAsset(Path));
            Require(Layer && Layer->GeneratedClass && Layer->GeneratedClass->IsChildOf(UAnimInstance::StaticClass()),
                TEXT("Expected an animation Blueprint in link_layers: ") + Path);
            Instance->LinkAnimClassLayers(Layer->GeneratedClass.Get());
        }
        if (Request->HasField(TEXT("montage")))
        {
            auto* Montage = Cast<UAnimMontage>(LoadExactAsset(String(Request, TEXT("montage"))));
            Require(Anim && Montage && Montage->GetSkeleton() == Mesh->GetSkeleton(),
                TEXT("montage requires an animation Blueprint asset and a compatible montage"));
            Require(Instance->Montage_Play(Montage) > 0, TEXT("Montage playback failed"));
        }
        if (HasWarps) { AddWarps(Source); }
        SpawnProps(World);
        if (Request->HasField(TEXT("capture"))) { SpawnCamera(World); }
        FeetStart = Feet().GetLocation();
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

    AActor* SpawnCharacter(UWorld* World, const FTransform& Start)
    {
        const FJson Options = Request->HasField(TEXT("character")) ? Object(Request, TEXT("character")) : MakeShared<FJsonObject>();
        const FString Movement = String(Options, TEXT("movement"), TEXT("flying"), false);
        Require(Movement == TEXT("flying") || Movement == TEXT("walking"), TEXT("character movement must be flying or walking"));
        FActorSpawnParameters Parameters;
        Parameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
        const float Half = GetDefault<ACharacter>()->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
        FTransform Placed = Start;
        Placed.AddToTranslation(Start.GetUnitAxis(EAxis::Z) * Half);
        UClass* Class = ACharacter::StaticClass();
        if (Options->HasField(TEXT("class")))
        {
            auto* Blueprint = Cast<UBlueprint>(LoadExactAsset(String(Options, TEXT("class"))));
            Class = Blueprint ? Blueprint->GeneratedClass.Get() : nullptr;
            Require(Class && Class->IsChildOf<ACharacter>() && !Class->HasAnyClassFlags(CLASS_Abstract), TEXT("character class must be a Character Blueprint package"));
            Placed = Start;
            Placed.AddToTranslation(Start.GetUnitAxis(EAxis::Z) * CastChecked<ACharacter>(Class->GetDefaultObject())->GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
        }
        Character = World->SpawnActor<ACharacter>(Class, Placed, Parameters);
        Require(Character.IsValid(), TEXT("Cannot spawn playback character"));
        Body = Character->GetMesh();
        if (!Options->HasField(TEXT("class")) || Options->HasField(TEXT("mesh_yaw")))
        {
            const FVector Offset(0, 0, -Character->GetCapsuleComponent()->GetScaledCapsuleHalfHeight());
            const FRotator Facing(0, Number(Options, TEXT("mesh_yaw"), 0), 0);
            Body->SetRelativeLocationAndRotation(Offset, Facing);
            Character->CacheInitialMeshOffset(Offset, Facing);
        }
        auto* Mover = Character->GetCharacterMovement();
        Mover->bRunPhysicsWithNoController = true;
        Mover->DefaultLandMovementMode = Movement == TEXT("flying") ? MOVE_Flying : MOVE_Walking;
        Mover->SetMovementMode(Mover->DefaultLandMovementMode);
        return Character.Get();
    }

    static double Number(const FJson& Json, const TCHAR* Field, double Default)
    {
        double Value = Default;
        Require(!Json->HasField(Field) || (Json->HasTypedField<EJson::Number>(Field) && Json->TryGetNumberField(Field, Value) &&
            FMath::IsFinite(Value) && FMath::Abs(Value) <= 1e7), FString(TEXT("Invalid number: ")) + Field);
        return Value;
    }

    // Root on the ground: the capsule base for a character, otherwise the actor.
    FTransform Feet() const
    {
        FTransform Result = Body->GetOwner()->GetActorTransform();
        if (Character.IsValid())
        { Result.AddToTranslation(-Result.GetUnitAxis(EAxis::Z) * Character->GetCapsuleComponent()->GetScaledCapsuleHalfHeight()); }
        return Result;
    }

    // Motion Warping is an optional engine plugin, so resolve its component by reflection.
    void AddWarps(UObject* Source)
    {
        auto* Montage = Cast<UAnimMontage>(Source);
        if (!Montage && Request->HasField(TEXT("montage"))) { Montage = Cast<UAnimMontage>(LoadExactAsset(String(Request, TEXT("montage")))); }
        Require(Montage && Montage->HasRootMotion(), TEXT("warp_targets requires a montage whose clip enables root motion"));
        WarpMontage = Montage;
        UClass* Class = LoadClass<UActorComponent>(nullptr, TEXT("/Script/MotionWarping.MotionWarpingComponent"), nullptr, LOAD_Quiet | LOAD_NoWarn);
        Require(Class != nullptr, TEXT("Enable the Motion Warping plugin for warp_targets"));
        auto* Component = NewObject<UActorComponent>(Character.Get(), Class);
        Component->RegisterComponent();
        UFunction* Function = Component->FindFunction(TEXT("AddOrUpdateWarpTargetFromTransform"));
        Require(Component->HasBeenInitialized() && Function, TEXT("Motion Warping component unavailable"));
        const auto* Label = FindFProperty<FNameProperty>(Function, TEXT("WarpTargetName"));
        const auto* Place = FindFProperty<FStructProperty>(Function, TEXT("TargetTransform"));
        Require(Label && Place && Place->Struct == TBaseStructure<FTransform>::Get(), TEXT("Unsupported Motion Warping version"));
        const auto Targets = Array(Request, TEXT("warp_targets"), true);
        Require(!Targets.IsEmpty() && Targets.Num() <= 16, TEXT("Supply 1 to 16 warp targets"));
        for (const auto& Value : Targets)
        {
            const FJson Entry = AsObject(Value);
            FPlaybackWarp& Warp = Warps.AddDefaulted_GetRef();
            Warp.Name = String(Entry, TEXT("name"));
            Warp.Target = FTransform(PlaybackRotation(Entry, TEXT("rotation")), LevelVector(Entry, TEXT("location"), FVector::ZeroVector));
            for (const FAnimNotifyEvent& Event : Montage->Notifies)
            {
                const UObject* Payload = Event.NotifyStateClass.Get();
                const auto* Field = Payload ? FindFProperty<FObjectProperty>(Payload->GetClass(), TEXT("RootMotionModifier")) : nullptr;
                const UObject* Modifier = Field ? Field->GetObjectPropertyValue_InContainer(Payload) : nullptr;
                const auto* Name = Modifier ? FindFProperty<FNameProperty>(Modifier->GetClass(), TEXT("WarpTargetName")) : nullptr;
                if (Name && Name->GetPropertyValue_InContainer(Modifier) == FName(*Warp.Name)) { Warp.End = FMath::Max(Warp.End, Event.GetEndTriggerTime()); }
            }
            Require(Warp.End > 0, TEXT("The montage has no Motion Warping window for target ") + Warp.Name);
            FStructOnScope Parameters(Function);
            Label->SetPropertyValue_InContainer(Parameters.GetStructMemory(), FName(*Warp.Name));
            *Place->ContainerPtrToValuePtr<FTransform>(Parameters.GetStructMemory()) = Warp.Target;
            Component->ProcessEvent(Function, Parameters.GetStructMemory());
        }
    }

    void SpawnProps(UWorld* World)
    {
        const auto Entries = Array(Request, TEXT("props"));
        Require(Entries.Num() <= 16, TEXT("Limit playback to 16 props"));
        for (const auto& Value : Entries)
        {
            const FJson Entry = AsObject(Value);
            const bool Authored = Entry->HasField(TEXT("class"));
            const FString Name = String(Entry, TEXT("name"));
            Require(!Props.ContainsByPredicate([&](const FPlaybackProp& P) { return P.Name == Name; }), TEXT("Duplicate prop: ") + Name);
            const bool Simulate = Boolean(Entry, TEXT("simulate"), true);
            const FTransform Place(PlaybackRotation(Entry, TEXT("rotation")),
                LevelVector(Entry, TEXT("location"), FVector::ZeroVector), LevelVector(Entry, TEXT("scale"), FVector::OneVector));
            UPrimitiveComponent* Component = nullptr;
            if (Authored)
            {
                auto* Blueprint = Cast<UBlueprint>(LoadExactAsset(String(Entry, TEXT("class"))));
                Require(Blueprint && Blueprint->GeneratedClass && Blueprint->GeneratedClass->IsChildOf<AActor>() && !Entry->HasField(TEXT("mesh")),
                    TEXT("prop class must be an Actor Blueprint package, without mesh"));
                AActor* Actor = World->SpawnActor<AActor>(Blueprint->GeneratedClass.Get(), Place);
                Require(Actor != nullptr, TEXT("Cannot spawn prop ") + Name);
                Component = Cast<UPrimitiveComponent>(Actor->GetRootComponent());
                if (!Component) { Component = Actor->FindComponentByClass<UPrimitiveComponent>(); }
                Require(Component != nullptr, TEXT("Prop has no collision component: ") + Name);
            }
            else
            {
                auto* Mesh = Cast<UStaticMesh>(LoadExactAsset(String(Entry, TEXT("mesh"))));
                Require(Mesh && Mesh->GetBodySetup(), TEXT("Expected a static mesh with collision"));
                AActor* Actor = World->SpawnActor<AActor>();
                Require(Actor != nullptr, TEXT("Cannot spawn prop"));
                auto* Shape = NewObject<UStaticMeshComponent>(Actor);
                Component = Shape;
                Actor->SetRootComponent(Shape);
                Shape->SetMobility(EComponentMobility::Movable);
                Shape->SetStaticMesh(Mesh);
                Shape->SetCollisionProfileName(Simulate ? TEXT("PhysicsActor") : TEXT("BlockAll"));
                Actor->SetActorTransform(Place);
                Shape->RegisterComponent();
            }
            if (Entry->HasField(TEXT("profile"))) { Component->SetCollisionProfileName(FName(*String(Entry, TEXT("profile")))); }
            if (!Authored || Entry->HasField(TEXT("gravity"))) { Component->SetEnableGravity(Boolean(Entry, TEXT("gravity"), true)); }
            if (Entry->HasField(TEXT("mass_kg")))
            {
                const double Mass = Number(Entry, TEXT("mass_kg"), 1);
                Require(Mass > 0, TEXT("mass_kg must be positive"));
                Component->SetMassOverrideInKg(NAME_None, float(Mass));
            }
            const bool Configure = !Authored || Entry->HasField(TEXT("simulate"));
            if (Configure) { Component->SetSimulatePhysics(Simulate); }
            Require((!Configure || Component->IsSimulatingPhysics() == Simulate) && Component->GetBodyInstance() && Component->GetBodyInstance()->IsValidBodyInstance(),
                TEXT("Physics body unavailable for prop ") + Name);
            Props.Add({Name, Component});
        }
    }

    void SpawnCamera(UWorld* World)
    {
        const FJson Options = Object(Request, TEXT("capture"));
        Every = Integer(Options, TEXT("every"), 5);
        Require(Every > 0 && Steps / Every < 300, TEXT("Limit captures to 300 frames"));
        View = FSceneRecorder::Pose(Options);
        Fov = float(Number(Options, TEXT("fov"), 60));
        Recorder = MakeUnique<FSceneRecorder>();
        Recorder->Open(World, Options, !Request->HasField(TEXT("map")));
    }

    void Capture(int32 Step)
    {
        if (!Recorder || Step % Every != 0) { return; }
        const FString File = Run / FString::Printf(TEXT("pie_%06d.png"), Step);
        Recorder->Save(View, Fov, File);
        Images.Add(File);
    }

    void SampleProps(const FJson& Row, int32 Step)
    {
        TArray<TSharedPtr<FJsonValue>> Rows;
        TSet<FString> Touching;
        for (const FPlaybackProp& Item : Props)
        {
            Require(Item.Mesh.IsValid(), TEXT("Prop left the world: ") + Item.Name);
            const FBodyInstance* Object = Item.Mesh->GetBodyInstance();
            FJson Entry = DescribeLevelTransform(Item.Mesh->GetOwner());
            Entry->SetStringField(TEXT("name"), Item.Name);
            const FVector V = Item.Mesh->GetPhysicsLinearVelocity(), W = Item.Mesh->GetPhysicsAngularVelocityInDegrees();
            Entry->SetArrayField(TEXT("velocity_cm_s"), LevelVector(V.X, V.Y, V.Z));
            Entry->SetArrayField(TEXT("angular_deg_s"), LevelVector(W.X, W.Y, W.Z));
            float Nearest = MAX_flt;
            FString NearestBone;
            auto Measure = [&](const FBodyInstance* Part, const FString& Bone)
            {
                if (!Part || !Part->IsValidBodyInstance()) { return; }
                const float Gap = PlaybackGap(*Part, *Object, Item.Mesh->Bounds.Origin);
                if (Gap < Nearest) { Nearest = Gap; NearestBone = Bone; }
                if (Gap > 1.f) { return; }
                const FString Key = Item.Name + TEXT("|") + Bone;
                Touching.Add(Key);
                if (!OpenContacts.Contains(Key))
                {
                    FJson Contact = MakeShared<FJsonObject>();
                    Contact->SetStringField(TEXT("prop"), Item.Name);
                    Contact->SetStringField(TEXT("body"), Bone);
                    Contact->SetNumberField(TEXT("start"), Step);
                    OpenContacts.Add(Key, Contact);
                    Contacts.Add(JsonValue(Contact));
                }
                OpenContacts[Key]->SetNumberField(TEXT("end"), Step);
            };
            if (Body->GetCollisionEnabled() == ECollisionEnabled::QueryAndPhysics)
            {
                for (const FBodyInstance* Part : Body->Bodies)
                { if (Part && Part->BodySetup.IsValid()) { Measure(Part, Body->GetBoneName(Part->InstanceBoneIndex).ToString()); } }
            }
            if (Character.IsValid()) { Measure(Character->GetCapsuleComponent()->GetBodyInstance(), TEXT("capsule")); }
            if (!NearestBone.IsEmpty() && Nearest < MAX_flt)
            {
                Entry->SetNumberField(TEXT("gap_cm"), Nearest);
                Entry->SetStringField(TEXT("nearest"), NearestBone);
            }
            Rows.Add(JsonValue(Entry));
        }
        for (auto It = OpenContacts.CreateIterator(); It; ++It) { if (!Touching.Contains(It.Key())) { It.RemoveCurrent(); } }
        Row->SetArrayField(TEXT("props"), Rows);
    }

    void SampleWarps(float Position, int32 Step)
    {
        for (FPlaybackWarp& Warp : Warps)
        {
            if (Warp.Done || Position < Warp.End - KINDA_SMALL_NUMBER) { continue; }
            Warp.Done = true;
            const FTransform Current = Feet();
            const FVector Moved = Current.GetLocation() - FeetStart;
            FJson Entry = MakeShared<FJsonObject>();
            Entry->SetStringField(TEXT("name"), Warp.Name);
            Entry->SetNumberField(TEXT("step"), Step);
            Entry->SetNumberField(TEXT("window_end"), Warp.End);
            if (Position < MAX_flt) { Entry->SetNumberField(TEXT("position"), Position); }
            Entry->SetArrayField(TEXT("displacement_cm"), LevelVector(Moved.X, Moved.Y, Moved.Z));
            const FVector Miss = Warp.Target.GetLocation() - Current.GetLocation();
            Entry->SetArrayField(TEXT("remaining_cm"), LevelVector(Miss.X, Miss.Y, Miss.Z));
            if (const auto* Montage = WarpMontage.Get(); Montage && Montage->bEnableAutoBlendOut)
            {
                // The engine stops applying montage root motion when the montage starts blending out.
                const float Trigger = Montage->BlendOutTriggerTime >= 0 ? Montage->BlendOutTriggerTime : Montage->GetDefaultBlendOutTime();
                const float Out = Montage->GetPlayLength() - Trigger;
                Entry->SetNumberField(TEXT("blend_out_start"), Out);
                Entry->SetBoolField(TEXT("cut_by_blend_out"), Out < Warp.End - KINDA_SMALL_NUMBER);
            }
            Entry->SetNumberField(TEXT("location_error_cm"), FVector::Dist(Current.GetLocation(), Warp.Target.GetLocation()));
            Entry->SetNumberField(TEXT("rotation_error_deg"), FMath::RadiansToDegrees(Current.GetRotation().AngularDistance(Warp.Target.GetRotation())));
            WarpResults.Add(JsonValue(Entry));
        }
    }

    void SampleBones(const FJson& Row)
    {
        FJson Bones = MakeShared<FJsonObject>();
        const auto Names = Array(Request, TEXT("bones"));
        Require(Names.Num() <= 64, TEXT("Limit playback samples to 64 bones"));
        for (const auto& Value : Names)
        {
            FString Name;
            Require(Value->TryGetString(Name) && Body->DoesSocketExist(FName(*Name)), TEXT("Unknown bone or socket: ") + Name);
            FJson Entry = MakeShared<FJsonObject>();
            for (const bool Global : {false, true})
            {
                const FTransform T = Body->GetSocketTransform(FName(*Name), Global ? RTS_World : RTS_Component);
                const FVector P = T.GetLocation();
                const FQuat Q = T.GetRotation();
                FJson Space = MakeShared<FJsonObject>();
                Space->SetArrayField(TEXT("translation"), LevelVector(P.X, P.Y, P.Z));
                auto Rotation = LevelVector(Q.X, Q.Y, Q.Z);
                Rotation.Add(MakeShared<FJsonValueNumber>(Q.W));
                Space->SetArrayField(TEXT("rotation"), Rotation);
                Entry->SetObjectField(Global ? TEXT("world") : TEXT("component"), Space);
            }
            Bones->SetObjectField(Name, Entry);
        }
        Row->SetObjectField(TEXT("bones"), Bones);
    }

    void SetVariables(UAnimInstance* Instance, int32 Step)
    {
        for (const auto& Value : Array(Request, TEXT("variables")))
        {
            const FJson Entry = AsObject(Value);
            if (Integer(Entry, TEXT("step"), 0) != Step) { continue; }
            const FString Name = String(Entry, TEXT("name")), Text = ValueString(Entry, TEXT("value"));
            FProperty* Property = FindFProperty<FProperty>(Instance->GetClass(), FName(*Name));
            Require(Property && Property->ImportText_InContainer(*Text, Instance, Instance, PPF_None) != nullptr,
                TEXT("Cannot set animation variable: ") + Name);
        }
    }

    void Sample()
    {
        Require(Body.IsValid() && Body->GetAnimInstance(), TEXT("Playback actor disappeared"));
        auto* Instance = Body->GetAnimInstance();
        FJson Row = MakeShared<FJsonObject>();
        const int32 Step = Samples.Num();
        SetVariables(Instance, Step);
        Row->SetNumberField(TEXT("step"), Step);
        Row->SetNumberField(TEXT("time"), GEditor->PlayWorld->GetTimeSeconds());
        if (!Character.IsValid())
        {
            const auto Motion = Instance->ConsumeExtractedRootMotion(1.f);
            if (Motion.bHasRootMotion) { Body->GetOwner()->AddActorLocalTransform(Motion.GetRootMotionTransform()); }
        }
        const FVector Ground = Feet().GetLocation();
        Row->SetArrayField(TEXT("feet_cm"), LevelVector(Ground.X, Ground.Y, Ground.Z));
        if (Request->HasField(TEXT("bones"))) { SampleBones(Row); }
        if (!Props.IsEmpty()) { SampleProps(Row, Step); }
        Row->SetObjectField(TEXT("actor"), DescribeLevelTransform(Body->GetOwner()));
        if (auto* Montage = Instance->GetCurrentActiveMontage())
        {
            Row->SetStringField(TEXT("section"), Instance->Montage_GetCurrentSection(Montage).ToString());
            Row->SetNumberField(TEXT("position"), Instance->Montage_GetPosition(Montage));
            if (const auto* Active = Instance->GetActiveInstanceForMontage(Montage))
            { Row->SetNumberField(TEXT("weight"), Active->GetWeight()); }
        }
        if (!Warps.IsEmpty())
        {
            // The montage stops being active while it blends out, but still moves the character.
            float Position = MAX_flt;
            for (const FAnimMontageInstance* Active : Instance->MontageInstances)
            { if (Active && Active->Montage == WarpMontage.Get()) { Position = Active->GetPosition(); } }
            SampleWarps(Position, Step);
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
        Capture(Step);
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
            if (!Props.IsEmpty()) { Response->SetArrayField(TEXT("contacts"), Contacts); }
            if (!Images.IsEmpty()) { Response->SetArrayField(TEXT("images"), LevelStrings(Images)); }
            if (Recorder) { Response->SetArrayField(TEXT("failed_materials"), LevelStrings(Recorder->FailedMaterials.Array())); }
            if (Recorder && Recorder->RecordVideo)
            {
                const FString File = Run / TEXT("pie.avi");
                Recorder->Finish(File, double(Integer(Request, TEXT("fps"), 30)) / Every);
                Response->SetStringField(TEXT("video"), File);
            }
            if (!Warps.IsEmpty())
            {
                TArray<FString> Pending;
                for (const auto& Warp : Warps) { if (!Warp.Done) { Pending.Add(Warp.Name); } }
                Response->SetArrayField(TEXT("warps"), WarpResults);
                Response->SetArrayField(TEXT("unfinished_warps"), LevelStrings(Pending));
            }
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
