// Editor-only Blend Space layout and instantaneous engine interpolation queries.
static int32 BlendDimensions(const UClass* Class)
{
    const FString Path = Class->GetPathName();
    if (Path == TEXT("/Script/Engine.BlendSpace1D") || Path == TEXT("/Script/Engine.AimOffsetBlendSpace1D")) { return 1; }
    if (Path == TEXT("/Script/Engine.BlendSpace") || Path == TEXT("/Script/Engine.AimOffsetBlendSpace")) { return 2; }
    return 0;
}

static FVector BlendPoint(UBlendSpace* Space, const TSharedPtr<FJsonValue>& Value)
{
    const TArray<TSharedPtr<FJsonValue>>* Point = nullptr;
    Require(Value && Value->TryGetArray(Point) && Point->Num() == BlendDimensions(Space->GetClass()),
        TEXT("Point must have one coordinate per axis"));
    FVector Result = FVector::ZeroVector;
    for (int32 I = 0; I < Point->Num(); ++I)
    {
        const FBlendParameter& Axis = Space->GetBlendParameter(I);
        Require((*Point)[I]->Type == EJson::Number && (*Point)[I]->TryGetNumber(Result[I]) &&
            Result[I] >= Axis.Min && Result[I] <= Axis.Max, TEXT("Coordinate outside axis"));
    }
    return Result;
}

static void SetBlendSpace(UBlendSpace* Space, const FJson& Op)
{
    Require(Space && BlendDimensions(Space->GetClass()) > 0, TEXT("Expected a Blend Space or Aim Offset"));
    const int32 Count = BlendDimensions(Space->GetClass());
    if (!Space->GetSkeleton() || Op->HasField(TEXT("skeleton")))
    {
        USkeleton* Skeleton = Cast<USkeleton>(LoadExactAsset(String(Op, TEXT("skeleton"))));
        Require(Skeleton && (!Space->GetSkeleton() || Skeleton == Space->GetSkeleton()), TEXT("Incompatible skeleton"));
        Space->SetSkeleton(Skeleton);
    }
    const auto Axes = Array(Op, TEXT("axes"), true);
    const auto Samples = Array(Op, TEXT("samples"), true);
    Require(Axes.Num() == Count && Samples.Num() > 0 && Samples.Num() <= 512,
        TEXT("Supply all axes and 1 to 512 samples"));
    for (int32 I = Space->GetBlendSamples().Num() - 1; I >= 0; --I)
    { Require(Space->DeleteSample(I), TEXT("Could not clear previous layout")); }
    FStructProperty* Parameters = FindFProperty<FStructProperty>(Space->GetClass(), TEXT("BlendParameters"));
    Require(Parameters && Parameters->ArrayDim >= Count && Parameters->Struct == FBlendParameter::StaticStruct(),
        TEXT("Unsupported Blend Space axis layout"));
    for (int32 I = 0; I < Count; ++I)
    {
        FJson Entry = AsObject(Axes[I]);
        FBlendParameter& Axis = *Parameters->ContainerPtrToValuePtr<FBlendParameter>(Space, I);
        Axis.DisplayName = String(Entry, TEXT("name"));
        Axis.GridNum = Integer(Entry, TEXT("divisions"), 4);
        Axis.bSnapToGrid = false;
        Axis.bWrapInput = Boolean(Entry, TEXT("wrap"));
        double Low = 0, High = 0;
        Require(Entry->TryGetNumberField(TEXT("min"), Low) && Entry->TryGetNumberField(TEXT("max"), High) &&
            Low >= -1.e8 && High <= 1.e8 && float(High) > float(Low) && Axis.GridNum >= 1 && Axis.GridNum <= 128,
            TEXT("Invalid axis range or grid divisions"));
        Axis.Min = float(Low);
        Axis.Max = float(High);
        Space->InterpolationParam[I].InterpolationTime = AnimationTime(Entry, TEXT("smoothing"), 0);
    }
    for (const auto& Item : Samples)
    {
        FJson Entry = AsObject(Item);
        const FVector Point = BlendPoint(Space, Entry->TryGetField(TEXT("point")));
        UAnimSequence* Clip = Cast<UAnimSequence>(LoadExactAsset(String(Entry, TEXT("clip"))));
        Require(Clip && Clip->GetSkeleton() == Space->GetSkeleton() && Space->ValidateAnimationSequence(Clip),
            TEXT("Incompatible sample skeleton or additive type: ") + String(Entry, TEXT("clip")));
        Require(Space->AddSample(Clip, Point) != INDEX_NONE, TEXT("Duplicate or invalid sample coordinates"));
    }
    Space->ValidateSampleData();
    Space->ResampleData();
    Require(Space->GetBlendSamples().Num() == Samples.Num(), TEXT("Unreal rejected samples"));
}

static void DescribeBlendSpace(UBlendSpace* Space, const FJson& Request, const FJson& Response)
{
    const int32 Count = BlendDimensions(Space->GetClass());
    if (Count == 0) { return; }
    FJson Result = MakeShared<FJsonObject>();
    Result->SetStringField(TEXT("skeleton"), GetPathNameSafe(Space->GetSkeleton()));
    TArray<TSharedPtr<FJsonValue>> Axes, Samples, Evaluations;
    for (int32 I = 0; I < Count; ++I)
    {
        const FBlendParameter& Axis = Space->GetBlendParameter(I);
        FJson Entry = MakeShared<FJsonObject>();
        Entry->SetStringField(TEXT("name"), Axis.DisplayName);
        Entry->SetNumberField(TEXT("min"), Axis.Min);
        Entry->SetNumberField(TEXT("max"), Axis.Max);
        Entry->SetNumberField(TEXT("divisions"), Axis.GridNum);
        Entry->SetBoolField(TEXT("wrap"), Axis.bWrapInput);
        Entry->SetNumberField(TEXT("smoothing"), Space->InterpolationParam[I].InterpolationTime);
        Axes.Add(JsonValue(Entry));
    }
    for (const auto& Sample : Space->GetBlendSamples())
    {
        FJson Entry = MakeShared<FJsonObject>();
        Entry->SetStringField(TEXT("clip"), Sample.Animation ? Sample.Animation->GetOutermost()->GetName() : FString());
        TArray<TSharedPtr<FJsonValue>> Coordinates;
        for (int32 I = 0; I < Count; ++I) { Coordinates.Add(MakeShared<FJsonValueNumber>(Sample.SampleValue[I])); }
        Entry->SetArrayField(TEXT("point"), Coordinates);
        Samples.Add(JsonValue(Entry));
    }
    auto Points = Array(Request, TEXT("sample_points"));
    Require(Points.Num() <= 512, TEXT("Limit to 512 sample points"));
    for (const auto& Value : Points)
    {
        int32 Index = INDEX_NONE;
        TArray<FBlendSampleData> Weights;
        Require(!Samples.IsEmpty() && Space->GetSamplesFromBlendInput(BlendPoint(Space, Value), Weights, Index, false),
            TEXT("No interpolation data at point"));
        FJson Entry = MakeShared<FJsonObject>();
        for (const auto& Weight : Weights)
        { Entry->SetNumberField(FString::FromInt(Weight.SampleDataIndex), Weight.GetClampedWeight()); }
        Evaluations.Add(JsonValue(Entry));
    }
    Result->SetArrayField(TEXT("axes"), Axes);
    Result->SetArrayField(TEXT("samples"), Samples);
    Result->SetArrayField(TEXT("weights"), Evaluations);
    Response->SetObjectField(TEXT("blend_space"), Result);
}
