static bool HasVolumeShape(const AVolume* Volume)
{
    return Volume->Brush && Volume->Brush->Polys && !Volume->Brush->Polys->Element.IsEmpty() &&
        Volume->GetComponentsBoundingBox(true).GetSize().GetMin() > KINDA_SMALL_NUMBER;
}

static FString MissingShape(const AVolume* Volume)
{ return Volume->GetActorLabel() + TEXT(" has no shape, so it has no effect. Use set_volume_shape."); }

static FJson DescribeBox(const FBox& Box)
{
    FJson Bounds = MakeShared<FJsonObject>();
    const FVector Size = Box.GetSize();
    Bounds->SetArrayField(TEXT("min"), LevelVector(Box.Min.X, Box.Min.Y, Box.Min.Z));
    Bounds->SetArrayField(TEXT("max"), LevelVector(Box.Max.X, Box.Max.Y, Box.Max.Z));
    Bounds->SetArrayField(TEXT("size"), LevelVector(Size.X, Size.Y, Size.Z));
    return Bounds;
}

static void DescribeVolume(const AActor* Actor, const FJson& Item)
{
    const AVolume* Volume = Cast<AVolume>(Actor);
    if (!Volume) { return; }
    const bool Shaped = HasVolumeShape(Volume);
    Item->SetBoolField(TEXT("has_shape"), Shaped);
    if (Shaped) { Item->SetObjectField(TEXT("bounds"), DescribeBox(Volume->GetComponentsBoundingBox(true))); }
    else { Item->SetStringField(TEXT("warning"), MissingShape(Volume)); }
}

// The builders behind the editor's volume factories. Sizes are world centimeters, so the actor scale becomes 1.
static void ShapeVolume(AActor* Actor, const FJson& Shape, const FJson& Result)
{
    AVolume* Volume = Cast<AVolume>(Actor);
    Require(Volume != nullptr, TEXT("Only volumes accept a shape: ") + Actor->GetClass()->GetPathName());
    const FString Kind = String(Shape, TEXT("type"));
    TSet<FString> Fields{TEXT("type")};
    auto Length = [&](const TCHAR* Key)
    {
        double Value = 0;
        Fields.Add(Key);
        Require(Shape->TryGetNumberField(Key, Value) && Value >= 1 && Value <= 4000000,
            FString::Printf(TEXT("%s shape requires %s between 1 and 4000000 cm"), *Kind, Key));
        return static_cast<float>(Value);
    };
    UBrushBuilder* Builder = nullptr;
    if (Kind == TEXT("box"))
    {
        Fields.Add(TEXT("size"));
        const FVector Size = LevelVector(Shape, TEXT("size"), FVector::ZeroVector);
        Require(Size.GetMin() >= 1 && Size.GetMax() <= 4000000, TEXT("box shape requires size [x, y, z] between 1 and 4000000 cm"));
        auto* Box = NewObject<UCubeBuilder>();
        Box->X = Size.X;
        Box->Y = Size.Y;
        Box->Z = Size.Z;
        Builder = Box;
    }
    else if (Kind == TEXT("sphere"))
    {
        auto* Sphere = NewObject<UTetrahedronBuilder>();
        Sphere->Radius = Length(TEXT("radius"));
        Sphere->SphereExtrapolation = 2;
        Builder = Sphere;
    }
    else
    {
        Require(Kind == TEXT("cylinder"), TEXT("shape type must be box, sphere or cylinder"));
        auto* Cylinder = NewObject<UCylinderBuilder>();
        Cylinder->OuterRadius = Length(TEXT("radius"));
        Cylinder->Z = Length(TEXT("height"));
        Cylinder->Sides = 16;
        Cylinder->AlignToSide = false;
        Builder = Cylinder;
    }
    for (const auto& Pair : Shape->Values) { Require(Fields.Contains(Pair.Key), TEXT("Unknown shape field: ") + Pair.Key); }
    Volume->Modify();
    Volume->SetActorScale3D(FVector::OneVector);
    UActorFactory::CreateBrushForVolumeActor(Volume, Builder);
    Volume->GetBrushComponent()->BuildSimpleBrushCollision();
    Volume->ReregisterAllComponents();
    Require(HasVolumeShape(Volume), TEXT("Could not build the volume shape"));
    DescribeVolume(Volume, Result);
}
