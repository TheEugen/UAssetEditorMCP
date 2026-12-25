static void DescribeSequence(UAnimSequence* Sequence, const FJson& Response)
{
    FJson Animation = MakeShared<FJsonObject>();
    Animation->SetStringField(TEXT("skeleton"), GetPathNameSafe(Sequence->GetSkeleton()));
    Animation->SetNumberField(TEXT("length"), Sequence->GetPlayLength());
    Animation->SetBoolField(TEXT("root_motion"), Sequence->HasRootMotion());
    Animation->SetBoolField(TEXT("force_lock"), Sequence->bForceRootLock);
    Animation->SetBoolField(TEXT("normalized"), Sequence->bUseNormalizedRootMotionScale);
    Animation->SetStringField(TEXT("lock"), Sequence->RootMotionRootLock == ERootMotionRootLock::RefPose ?
        TEXT("reference") : Sequence->RootMotionRootLock == ERootMotionRootLock::AnimFirstFrame ? TEXT("first") : TEXT("zero"));
    auto* Settings = Sequence->CurveCompressionSettings.Get();
    Animation->SetStringField(TEXT("compression_settings"), GetPathNameSafe(Settings));
    Animation->SetStringField(TEXT("codec"), Settings && Settings->Codec ? Settings->Codec->GetClass()->GetPathName() : FString());
    FJson Curves = MakeShared<FJsonObject>();
    if (const IAnimationDataModel* Model = Sequence->GetDataModel())
    {
        for (const FFloatCurve& Curve : Model->GetFloatCurves())
        {
            TArray<TSharedPtr<FJsonValue>> Keys;
            for (const FRichCurveKey& Source : Curve.FloatCurve.GetConstRefOfKeys())
            {
                FJson Key = MakeShared<FJsonObject>();
                Key->SetNumberField(TEXT("time"), Source.Time);
                Key->SetNumberField(TEXT("value"), Source.Value);
                Keys.Add(JsonValue(Key));
            }
            Curves->SetArrayField(Curve.GetName().ToString(), Keys);
        }
    }
    Animation->SetObjectField(TEXT("float_curves"), Curves);
    Response->SetObjectField(TEXT("animation"), Animation);
}

static UObject* NotifyPayload(const FAnimNotifyEvent& Event)
{
    return Event.Notify ? static_cast<UObject*>(Event.Notify.Get()) : Event.NotifyStateClass.Get();
}

static void DescribeNotifies(UAnimSequenceBase* Clip, const FJson& Response)
{
    TArray<TSharedPtr<FJsonValue>> Tracks, Events;
    for (const FAnimNotifyTrack& Track : Clip->AnimNotifyTracks)
    { Tracks.Add(MakeShared<FJsonValueString>(Track.TrackName.ToString())); }
    for (const FAnimNotifyEvent& Event : Clip->Notifies)
    {
        FJson Entry = MakeShared<FJsonObject>();
        Entry->SetStringField(TEXT("id"), Guid(Event.Guid));
        Entry->SetStringField(TEXT("name"), Event.NotifyName.ToString());
        Entry->SetStringField(TEXT("track"), Clip->AnimNotifyTracks.IsValidIndex(Event.TrackIndex) ?
            Clip->AnimNotifyTracks[Event.TrackIndex].TrackName.ToString() : FString());
        Entry->SetNumberField(TEXT("time"), Event.GetTime());
        Entry->SetNumberField(TEXT("duration"), Event.GetDuration());
        if (UObject* Payload = NotifyPayload(Event))
        {
            Entry->SetStringField(TEXT("class"), Payload->GetClass()->GetPathName());
            Entry->SetObjectField(TEXT("properties"), DescribeEditableProperties(Payload));
            if (const auto* Field = FindFProperty<FObjectProperty>(Payload->GetClass(), TEXT("RootMotionModifier")))
            {
                if (UObject* Modifier = Field->GetObjectPropertyValue_InContainer(Payload))
                { Entry->SetObjectField(TEXT("modifier"), DescribeEditableProperties(Modifier)); }
            }
        }
        Events.Add(JsonValue(Entry));
    }
    Response->SetArrayField(TEXT("notify_tracks"), Tracks);
    Response->SetArrayField(TEXT("notifies"), Events);
}

static float AnimationTime(const FJson& Op, const FString& Field, float Default)
{
    if (!Op->HasField(Field)) { return Default; }
    double Value = 0;
    Require(Op->HasTypedField<EJson::Number>(Field) && Op->TryGetNumberField(Field, Value) &&
        Value >= 0 && Value <= MAX_flt, TEXT("Invalid seconds: ") + Field);
    return float(Value);
}

static void EditNotify(UAnimSequenceBase* Clip, const FJson& Op, const FString& Kind)
{
    Require(Clip && (Clip->IsA<UAnimSequence>() || Clip->IsA<UAnimMontage>()), TEXT("Expected sequence or montage"));
    using Library = UAnimationBlueprintLibrary;
    const bool Add = Kind == TEXT("add_notify");
    FAnimNotifyEvent* Event = nullptr;
    if (!Add)
    {
        const FString Id = String(Op, TEXT("id"));
        for (FAnimNotifyEvent& Candidate : Clip->Notifies)
        {
            if (Guid(Candidate.Guid) != Id) { continue; }
            Require(!Event && Candidate.Guid.IsValid(), TEXT("Ambiguous notify ID"));
            Event = &Candidate;
        }
        Require(Event != nullptr, TEXT("Unknown notify ID"));
        if (Kind == TEXT("remove_notify"))
        {
            Clip->Notifies.RemoveAt(int32(Event - Clip->Notifies.GetData()));
            Clip->RefreshCacheData();
            return;
        }
    }
    const float Time = AnimationTime(Op, TEXT("time"), Add ? -1.f : Event->GetTime());
    const float Duration = AnimationTime(Op, TEXT("duration"), Add ? 0.f : Event->GetDuration());
    Require(Time >= 0 && Time + Duration <= Clip->GetPlayLength(), TEXT("Notify outside clip"));
    if (Add || Op->HasField(TEXT("track")))
    {
        const FName Track(*String(Op, TEXT("track")));
        Require(!Track.IsNone(), TEXT("Expected a track name"));
        if (!Library::IsValidAnimNotifyTrackName(Clip, Track)) { Library::AddAnimationNotifyTrack(Clip, Track); }
        if (Add)
        {
            UClass* Class = LoadObject<UClass>(nullptr, *String(Op, TEXT("class")));
            Require(Class && !Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists) &&
                Class->IsChildOf(Duration > 0 ? UAnimNotifyState::StaticClass() : UAnimNotify::StaticClass()),
                TEXT("A notify state requires positive duration and an instant notify requires zero duration"));
            UObject* Added = nullptr;
            if (Duration > 0) { Added = Library::AddAnimationNotifyStateEvent(Clip, Track, Time, Duration, Class); }
            else { Added = Library::AddAnimationNotifyEvent(Clip, Track, Time, Class); }
            Event = Clip->Notifies.FindByPredicate([Added](const FAnimNotifyEvent& E) { return NotifyPayload(E) == Added; });
            Require(Added && Event, TEXT("Cannot add notify"));
        }
        else
        {
            // Track creation can refresh and reorder the event cache.
            const FString Id = String(Op, TEXT("id"));
            Event = Clip->Notifies.FindByPredicate([&](const FAnimNotifyEvent& E) { return Guid(E.Guid) == Id; });
            Require(Event != nullptr, TEXT("Notify lost on track change"));
            Event->TrackIndex = Clip->AnimNotifyTracks.IndexOfByPredicate([Track](const FAnimNotifyTrack& T) { return T.TrackName == Track; });
            Require(Event->TrackIndex != INDEX_NONE, TEXT("Cannot find notify track"));
        }
    }
    if (!Add && (Op->HasField(TEXT("time")) || Op->HasField(TEXT("duration"))))
    {
        Require((Duration > 0) == (Event->NotifyStateClass != nullptr), TEXT("Invalid duration for notify type"));
        Event->SetTime(Time);
        Event->RefreshTriggerOffset(Clip->CalculateOffsetForNotify(Time));
    }
    if (Duration > 0 && (Add || Op->HasField(TEXT("time")) || Op->HasField(TEXT("duration"))))
    {
        Event->SetDuration(Duration);
        Event->EndLink.Link(Clip, Time + Duration, Event->GetSlotIndex());
        Event->RefreshEndTriggerOffset(Clip->CalculateOffsetForNotify(Time + Duration));
    }
    if (Op->HasField(TEXT("properties")))
    {
        UObject* Payload = NotifyPayload(*Event);
        Require(Payload && Payload->GetOuter() == Clip, TEXT("Expected owned notify instance"));
        const FJson Fields = Object(Op, TEXT("properties"));
        for (const auto& Pair : Fields->Values)
        {
            FJson Edit = MakeShared<FJsonObject>();
            Edit->SetStringField(TEXT("op"), TEXT("set_property"));
            Edit->SetStringField(TEXT("property"), Pair.Key);
            Edit->SetField(TEXT("value"), Pair.Value);
            EditAssetProperty(Payload, Edit, false);
        }
    }
    if (Op->HasField(TEXT("warp_target")) || Op->HasField(TEXT("warp_properties")))
    {
        UObject* Payload = NotifyPayload(*Event);
        Require(Payload && Payload->GetClass()->GetPathName() == TEXT("/Script/MotionWarping.AnimNotifyState_MotionWarping"),
            TEXT("Warp fields require a Motion Warping notify state"));
        auto* Field = FindFProperty<FObjectProperty>(Payload->GetClass(), TEXT("RootMotionModifier"));
        UObject* Modifier = Field ? Field->GetObjectPropertyValue_InContainer(Payload) : nullptr;
        Require(Modifier && Modifier->GetOuter() == Payload, TEXT("Missing owned motion modifier"));
        if (Op->HasField(TEXT("warp_target"))) { SetNestedDefault(Modifier, TEXT("WarpTargetName"), String(Op, TEXT("warp_target"))); }
        if (Op->HasField(TEXT("warp_properties")))
        {
            for (const auto& Pair : Object(Op, TEXT("warp_properties"))->Values)
            {
                FJson Edit = MakeShared<FJsonObject>();
                Edit->SetStringField(TEXT("op"), TEXT("set_property"));
                Edit->SetStringField(TEXT("property"), Pair.Key);
                Edit->SetField(TEXT("value"), Pair.Value);
                EditAssetProperty(Modifier, Edit, false);
            }
        }
    }
    Clip->SortNotifies();
    Clip->RefreshCacheData();
}

static void SetMontageTracks(UAnimMontage* Montage, const FJson& Op)
{
    TArray<FSlotAnimationTrack> Tracks;
    TSet<FName> Names;
    USkeleton* Skeleton = Montage->GetSkeleton();
    FName Group;
    for (const auto& Value : Array(Op, TEXT("tracks"), true))
    {
        FJson Entry = AsObject(Value);
        const FName Slot(*String(Entry, TEXT("slot")));
        Require(Skeleton->ContainsSlotName(Slot) && !Names.Contains(Slot), TEXT("Unknown or duplicate slot"));
        if (Tracks.IsEmpty()) { Group = Skeleton->GetSlotGroupName(Slot); }
        Require(Group == Skeleton->GetSlotGroupName(Slot), TEXT("Montage slots must share a group"));
        Names.Add(Slot);
        FSlotAnimationTrack& Track = Tracks.AddDefaulted_GetRef();
        Track.SlotName = Slot;
        float Position = 0;
        for (const auto& Item : Array(Entry, TEXT("segments"), true))
        {
            FJson E = AsObject(Item);
            UAnimSequence* Clip = Cast<UAnimSequence>(LoadExactAsset(String(E, TEXT("clip"))));
            Require(Clip && Clip->GetSkeleton() == Skeleton, TEXT("Incompatible montage segment"));
            FAnimSegment& S = Track.AnimTrack.AnimSegments.AddDefaulted_GetRef();
            S.SetAnimReference(Clip, true);
            S.StartPos = Position;
            S.AnimStartTime = AnimationTime(E, TEXT("start"), 0);
            S.AnimEndTime = AnimationTime(E, TEXT("end"), Clip->GetPlayLength());
            S.AnimPlayRate = AnimationTime(E, TEXT("rate"), 1);
            S.LoopingCount = Integer(E, TEXT("loops"), 1);
            Require(S.AnimStartTime < S.AnimEndTime && S.AnimEndTime <= Clip->GetPlayLength() &&
                S.LoopingCount > 0 && S.LoopingCount <= 10000 && S.AnimPlayRate > 0 &&
                FMath::IsFinite(S.AnimPlayRate * Clip->RateScale) && !FMath::IsNearlyZero(S.AnimPlayRate * Clip->RateScale),
                TEXT("Invalid segment range, rate or loop count"));
            Position += S.GetLength();
            Require(Position > S.StartPos && Position <= 36000, TEXT("Invalid montage length"));
        }
        Require(Position > 0, TEXT("Missing montage segments"));
    }
    Require(!Tracks.IsEmpty() && !Op->HasField(TEXT("slot")), TEXT("Supply tracks or a slot rename"));
    Montage->SlotAnimTracks = MoveTemp(Tracks);
    const float Length = Montage->CalculateSequenceLength();
    Montage->SetCompositeLength(Length);
    if (!Op->HasField(TEXT("sections")))
    {
        for (FCompositeSection& S : Montage->CompositeSections)
        {
            Require(S.GetTime() < Length, TEXT("Section outside replacement tracks"));
            S.Link(Montage, S.GetTime());
        }
    }
    for (FAnimNotifyEvent& Event : Montage->Notifies)
    {
        const int32 Slot = Event.GetSlotIndex();
        const float Time = Event.GetTime(), Duration = Event.GetDuration();
        Require(Montage->SlotAnimTracks.IsValidIndex(Slot) && Time + Duration <= Length,
            TEXT("Notify outside replacement tracks"));
        Event.Link(Montage, Time, Slot);
        if (Duration > 0) { Event.EndLink.Link(Montage, Time + Duration, Slot); }
    }
}

static void EditMontage(UAnimMontage* Montage, const FJson& Op)
{
    Require(Montage && Montage->GetSkeleton(), TEXT("Expected montage with skeleton"));
    if (Op->HasField(TEXT("tracks"))) { SetMontageTracks(Montage, Op); }
    if (Op->HasField(TEXT("sections")))
    {
        TArray<FCompositeSection> Sections;
        TSet<FName> Names;
        for (const auto& Item : Array(Op, TEXT("sections"), true))
        {
            FJson Entry = AsObject(Item);
            const FName Name(*String(Entry, TEXT("name")));
            const float Time = AnimationTime(Entry, TEXT("time"), -1.f);
            Require(!Name.IsNone() && !Names.Contains(Name) && Time < Montage->GetPlayLength() &&
                (Sections.IsEmpty() ? Time == 0 : Time > Sections.Last().GetTime()),
                TEXT("Expected unique montage sections in increasing order starting at zero"));
            Names.Add(Name);
            FCompositeSection& Section = Sections.AddDefaulted_GetRef();
            if (Montage->IsValidSectionName(Name)) { Section = Montage->GetAnimCompositeSection(Montage->GetSectionIndex(Name)); }
            Section.SectionName = Name;
            Section.NextSectionName = FName(*String(Entry, TEXT("next"), FString(), false));
            Section.Link(Montage, Time);
        }
        Require(!Sections.IsEmpty(), TEXT("Expected montage sections"));
        for (const auto& S : Sections)
        { Require(S.NextSectionName.IsNone() || Names.Contains(S.NextSectionName), TEXT("Unknown next section")); }
        Montage->CompositeSections = MoveTemp(Sections);
    }
    if (Op->HasField(TEXT("slot")))
    {
        const FName Name(*String(Op, TEXT("slot")));
        const int32 Index = Integer(Op, TEXT("track"), 0);
        Require(Montage->SlotAnimTracks.IsValidIndex(Index) && Montage->GetSkeleton()->ContainsSlotName(Name),
            TEXT("Invalid track or unregistered slot"));
        for (int32 I = 0; I < Montage->SlotAnimTracks.Num(); ++I)
        { Require(I == Index || Montage->SlotAnimTracks[I].SlotName != Name, TEXT("Duplicate montage slot")); }
        Montage->SlotAnimTracks[Index].SlotName = Name;
    }
    if (Op->HasField(TEXT("blend_in"))) { Montage->BlendIn.SetBlendTime(AnimationTime(Op, TEXT("blend_in"), 0)); }
    if (Op->HasField(TEXT("blend_out"))) { Montage->BlendOut.SetBlendTime(AnimationTime(Op, TEXT("blend_out"), 0)); }
    Montage->RefreshCacheData();
}

static bool EditAnimation(UObject* Asset, const FJson& Op, const FJson& Response)
{
    const FString Kind = String(Op, TEXT("op"));
    if (Kind == TEXT("add_notify") || Kind == TEXT("edit_notify") || Kind == TEXT("remove_notify"))
    { EditNotify(Cast<UAnimSequenceBase>(Asset), Op, Kind); return true; }
    if (Kind == TEXT("edit_montage")) { EditMontage(Cast<UAnimMontage>(Asset), Op); return true; }
    if (Kind == TEXT("set_face_keys"))
    {
        auto* Clip = Cast<UAnimSequence>(Asset);
        auto* Mesh = Cast<USkeletalMesh>(LoadExactAsset(String(Op, TEXT("mesh"))));
        Require(Clip && Mesh && Mesh->GetSkeleton() == Clip->GetSkeleton(), TEXT("Incompatible facial mesh"));
        const auto Mapping = Object(Op, TEXT("mapping"));
        const auto Keys = Array(Op, TEXT("keys"), true);
        Require(!Mapping->Values.IsEmpty() && !Keys.IsEmpty() && int64(Keys.Num()) * Mapping->Values.Num() <= 100000,
            TEXT("Expected a mapping and bounded timed keys"));
        TSet<FName> Shapes;
        TArray<TSharedPtr<FJsonValue>> Missing;
        for (const auto& Pair : Mapping->Values)
        {
            const FName Shape(*String(Mapping, *Pair.Key));
            Require(!Shapes.Contains(Shape), TEXT("Duplicate shape mapping"));
            Shapes.Add(Shape);
            if (!Mesh->FindMorphTarget(Shape)) { Missing.Add(MakeShared<FJsonValueString>(Shape.ToString())); }
        }
        for (const auto& Key : Keys)
        {
            const auto Values = Object(AsObject(Key), TEXT("values"));
            for (const auto& Pair : Values->Values)
            { if (!Mapping->HasField(Pair.Key)) { Missing.Add(MakeShared<FJsonValueString>(Pair.Key)); } }
        }
        Response->SetArrayField(TEXT("unmapped"), Missing);
        Require(Missing.IsEmpty(), TEXT("Unmapped facial channels or missing morph targets"));
        for (const auto& Pair : Mapping->Values)
        {
            TArray<TSharedPtr<FJsonValue>> Curve;
            for (const auto& Value : Keys)
            {
                const FJson Source = AsObject(Value);
                const auto Values = Object(Source, TEXT("values"));
                double Weight = 0;
                Require(!Values->HasField(Pair.Key) || (Values->TryGetNumberField(Pair.Key, Weight) &&
                    Weight >= 0 && Weight <= 1), TEXT("Invalid facial weight"));
                FJson Key = MakeShared<FJsonObject>();
                Key->SetNumberField(TEXT("time"), AnimationTime(Source, TEXT("time"), -1));
                Key->SetNumberField(TEXT("value"), Weight);
                Curve.Add(JsonValue(Key));
            }
            FJson Edit = MakeShared<FJsonObject>();
            Edit->SetStringField(TEXT("op"), TEXT("set_float_curve"));
            Edit->SetStringField(TEXT("curve"), String(Mapping, *Pair.Key));
            Edit->SetArrayField(TEXT("keys"), Curve);
            EditAnimation(Asset, Edit, Response);
        }
        return true;
    }
    if (Kind != TEXT("set_float_curve") && Kind != TEXT("apply_distance_curve") && Kind != TEXT("set_curve_compression")) { return false; }
    UAnimSequence* Sequence = Cast<UAnimSequence>(Asset);
    Require(Sequence && Sequence->GetSkeleton() && Sequence->GetDataModel(), TEXT("Expected an animation sequence with a skeleton and editable data"));
    if (Kind == TEXT("set_curve_compression"))
    {
        auto* Settings = Cast<UAnimCurveCompressionSettings>(LoadExactAsset(String(Op, TEXT("settings"))));
        Require(Settings && Settings->AreSettingsValid(), TEXT("Expected valid animation curve compression settings"));
        Sequence->CurveCompressionSettings = Settings;
        const ITargetPlatform* Platform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
        Require(Platform != nullptr, TEXT("Missing running target platform"));
        FCompressedAnimSequence& Data = Sequence->CacheDerivedData(Platform);
        if (Op->HasField(TEXT("verify_indexed_curve")))
        {
            auto* Codec = Cast<UAnimCurveCompressionCodec_UniformIndexable>(Data.CurveCompressionCodec);
            const float* Buffer = nullptr;
            int32 Count = 0;
            float Rate = 0;
            Require(Codec && !Data.CompressedCurveByteStream.IsEmpty() && Codec->GetCurveBufferAndSamples(Data,
                FName(*String(Op, TEXT("verify_indexed_curve"))), Buffer, Count, Rate) && Buffer && Count > 0,
                TEXT("Curve has no UniformIndexable compressed samples"));
            Response->SetNumberField(TEXT("indexed_curve_samples"), Count);
        }
        return true;
    }
    const FName Name(*String(Op, TEXT("curve"), TEXT("Distance"), Kind == TEXT("set_float_curve")));
    Require(!Name.IsNone(), TEXT("Expected a curve name"));
    const FAnimationCurveIdentifier Id(Name, ERawCurveTrackTypes::RCT_Float);
    auto& Controller = Sequence->GetController();
    const bool Exists = Sequence->GetDataModel()->FindFloatCurve(Id) != nullptr;
    if (Kind == TEXT("set_float_curve"))
    {
        TArray<FRichCurveKey> Keys;
        for (const auto& Value : Array(Op, TEXT("keys"), true))
        {
            FJson Key = AsObject(Value);
            double Time = 0, Number = 0;
            Require(Key->TryGetNumberField(TEXT("time"), Time) && Time >= 0 && Time <= Sequence->GetPlayLength() &&
                (Keys.IsEmpty() || float(Time) > Keys.Last().Time) && Key->TryGetNumberField(TEXT("value"), Number) &&
                FMath::Abs(Number) <= MAX_flt, TEXT("Expected finite keys in strictly increasing sequence time"));
            Keys.Emplace(float(Time), float(Number));
        }
        Require(!Keys.IsEmpty() && (Exists || Controller.AddCurve(Id)) && Controller.SetCurveKeys(Id, Keys), TEXT("Could not write float keys"));
        return true;
    }
    const int32 Rate = Integer(Op, TEXT("sample_rate"), 30);
    Require(Sequence->HasRootMotion() && Sequence->GetPlayLength() > 0, TEXT("DistanceCurveModifier requires root motion and a positive duration"));
    Require(Rate > 0 && double(Rate) * Sequence->GetPlayLength() < MAX_int32, TEXT("Invalid distance sample rate"));
    UClass* Class = LoadClass<UAnimationModifier>(nullptr, TEXT("/Script/AnimationLocomotionLibraryEditor.DistanceCurveModifier"));
    Require(Class != nullptr, TEXT("Enable the Animation Locomotion Library plugin for DistanceCurveModifier"));
    UAnimationModifier* Modifier = NewObject<UAnimationModifier>(GetTransientPackage(), Class);
    SetNestedDefault(Modifier, TEXT("CurveName"), Name.ToString());
    SetNestedDefault(Modifier, TEXT("SampleRate"), FString::FromInt(Rate));
    SetNestedDefault(Modifier, TEXT("bStopAtEnd"), Boolean(Op, TEXT("stop_at_end")) ? TEXT("True") : TEXT("False"));
    if (Exists)
    {
        Require(Boolean(Op, TEXT("replace_existing")), TEXT("Distance curve exists; set replace_existing to regenerate it"));
        Require(Controller.RemoveCurve(Id), TEXT("Could not remove previous distance curve"));
    }
    // Invoke the stock modifier once. Its generated keys belong to the sequence.
    Modifier->OnApply(Sequence);
    const FFloatCurve* Result = Sequence->GetDataModel()->FindFloatCurve(Id);
    Require(Result && Result->FloatCurve.GetNumKeys() > 0, TEXT("DistanceCurveModifier produced no keys"));
    return true;
}
