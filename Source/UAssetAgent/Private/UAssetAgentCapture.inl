// Headless, fixed-camera diagnostic renders. Skin imported LOD0 on the CPU
// so the preview works with NullRHI, including machines without a shader cache.
static void CaptureMotionMesh(const FJson& Result, const FString& Directory, UAnimSequence* Clip)
{
    const FString MeshName = String(Result, TEXT("mesh"));
    USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr,
        *(MeshName + TEXT(".") + FPackageName::GetLongPackageAssetName(MeshName)));
    Require(Mesh && Mesh->GetImportedModel() && Mesh->GetImportedModel()->LODModels.Num(),
        TEXT("No imported mesh geometry. Omit mesh for skeletal capture."));
    const FSkeletalMeshLODModel& LOD = Mesh->GetImportedModel()->LODModels[0];
    const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
    const auto& Inverse = Mesh->GetRefBasesInvMatrix();
    const FString View = String(Result, TEXT("view"));
    const auto Frames = Array(Result, TEXT("frames"), true);
    const auto Poses = Array(Result, TEXT("poses"), true);
    Require(LOD.NumVertices && LOD.IndexBuffer.Num() && Frames.Num() == Poses.Num() &&
        int64(LOD.NumVertices) * Frames.Num() <= 12000000, TEXT("Missing geometry or too many vertices. Request fewer frames."));
    const int32 Size = 640;
    Require(Clip && Clip->GetDataModel(), TEXT("Missing animation data"));
    const IAnimationDataModel* Model = Clip->GetDataModel();
    TArray<TSharedPtr<FJsonValue>> MorphSamples;
    TArray<TArray<FVector3f>> Samples;
    FBox3f Bounds(ForceInit);
    for (const auto& Entry : Poses)
    {
        const FJson Pose = AsObject(Entry);
        TArray<FMatrix44f> Skin;
        TArray<FTransform3f> Bones;
        for (int32 I = 0; I < Ref.GetRawBoneNum(); ++I)
        {
            FTransform3f Bone(Ref.GetRawRefBonePose()[I]);
            const FString Name = Ref.GetBoneName(I).ToString();
            if (Pose->HasField(Name))
            {
                const auto Values = Array(Pose, *Name, true);
                Require(Values.Num() == 10, TEXT("Invalid pose sample"));
                auto V = [&](int32 N) { return float(Values[N]->AsNumber()); };
                Bone = FTransform3f(FQuat4f(V(3), V(4), V(5), V(6)), FVector3f(V(0), V(1), V(2)), FVector3f(V(7), V(8), V(9)));
            }
            else if (I) { Bone *= Bones[Ref.GetParentIndex(I)]; }
            Require(Inverse.IsValidIndex(I) && !Bone.ContainsNaN(), TEXT("Invalid skeletal bind pose"));
            Bones.Add(Bone);
            Skin.Add(Inverse[I] * Bone.ToMatrixWithScale());
        }
        // Morph displacements use reference mesh space and precede skinning.
        const float Time = float(Frames[Samples.Num()]->AsNumber() / Model->GetFrameRate().AsDecimal());
        TArray<FVector3f> Offsets;
        FJson Weights = MakeShared<FJsonObject>();
        for (const FFloatCurve& Curve : Model->GetFloatCurves())
        {
            UMorphTarget* Target = Mesh->FindMorphTarget(Curve.GetName());
            if (!Target) { continue; }
            const float Weight = Curve.FloatCurve.Eval(Time);
            Require(FMath::IsFinite(Weight), TEXT("Non-finite morph weight"));
            Weights->SetNumberField(Curve.GetName().ToString(), Weight);
            if (FMath::IsNearlyZero(Weight)) { continue; }
            int32 Count = 0;
            const auto* Deltas = Target->GetMorphTargetDelta(0, Count);
            Require(Deltas && Count > 0, TEXT("Missing LOD0 morph deltas: ") + Target->GetName());
            if (Offsets.IsEmpty()) { Offsets.SetNumZeroed(LOD.NumVertices); }
            for (int32 I = 0; I < Count; ++I)
            {
                Require(Offsets.IsValidIndex(Deltas[I].SourceIdx), TEXT("Invalid morph vertex"));
                Offsets[Deltas[I].SourceIdx] += Deltas[I].PositionDelta * Weight;
            }
        }
        MorphSamples.Add(JsonValue(Weights));
        TArray<FVector3f>& Points = Samples.AddDefaulted_GetRef();
        Points.SetNumZeroed(LOD.NumVertices);
        for (const FSkelMeshSection& Section : LOD.Sections)
        {
            Require(Section.SoftVertices.Num() == Section.NumVertices, TEXT("Missing imported skin weights"));
            int32 Index = Section.BaseVertexIndex;
            for (const FSoftSkinVertex& Vertex : Section.SoftVertices)
            {
                FVector3f P = FVector3f::ZeroVector;
                Require(Points.IsValidIndex(Index), TEXT("Invalid imported vertex"));
                const FVector3f Position = Offsets.IsEmpty() ? Vertex.Position : Vertex.Position + Offsets[Index];
                float Total = 0;
                for (int32 J = 0; J < MAX_TOTAL_INFLUENCES; ++J)
                {
                    const float Weight = Vertex.InfluenceWeights[J];
                    if (!Weight) { continue; }
                    const int32 Local = Vertex.InfluenceBones[J];
                    Require(Section.BoneMap.IsValidIndex(Local) && Skin.IsValidIndex(Section.BoneMap[Local]), TEXT("Invalid mesh bone index"));
                    P += FVector3f(Skin[Section.BoneMap[Local]].TransformPosition(Position)) * Weight;
                    Total += Weight;
                }
                Require(Total > 0 && Points.IsValidIndex(Index), TEXT("Invalid imported vertex"));
                P /= Total;
                const FVector3f Q = View == TEXT("top") ? FVector3f(P.X, -P.Y, P.Z) :
                    View == TEXT("front") ? FVector3f(P.Y, -P.Z, P.X) : FVector3f(P.X, -P.Z, -P.Y);
                Points[Index++] = Q;
                Bounds += Q;
            }
        }
    }
    const FVector3f Center = Bounds.GetCenter();
    const float Scale = Size * .88f / FMath::Max(1.f, FMath::Max(Bounds.GetSize().X, Bounds.GetSize().Y));
    TArray<FString> Images;
    for (int32 Frame = 0; Frame < Samples.Num(); ++Frame)
    {
        TArray<FVector3f>& Points = Samples[Frame];
        for (FVector3f& P : Points) { P = (P - Center) * Scale + FVector3f(Size / 2, Size / 2, 0); }
        TArray<float> Depth;
        TArray<FColor> Pixels;
        Depth.Init(-MAX_flt, Size * Size);
        Pixels.Init(FColor(21, 28, 41), Size * Size);
        int32 Visible = 0;
        for (int32 I = 0; I + 2 < LOD.IndexBuffer.Num(); I += 3)
        {
            const FVector3f A = Points[LOD.IndexBuffer[I]], B = Points[LOD.IndexBuffer[I + 1]], C = Points[LOD.IndexBuffer[I + 2]];
            const FVector3f U = B - A, V = C - A;
            const FVector3f Normal = U ^ V;
            if (FMath::Abs(Normal.Z) < .00001f) { continue; }
            const float Light = FMath::Clamp(.25f + .72f * FMath::Abs(Normal.GetSafeNormal() | FVector3f(-.36f, -.55f, .75f)), .2f, 1.f);
            const FColor Color(uint8(180 * Light), uint8(221 * Light), uint8(245 * Light));
            const int32 MinX = FMath::FloorToInt(FMath::Min3(A.X, B.X, C.X)), MaxX = FMath::CeilToInt(FMath::Max3(A.X, B.X, C.X));
            const int32 MinY = FMath::FloorToInt(FMath::Min3(A.Y, B.Y, C.Y)), MaxY = FMath::CeilToInt(FMath::Max3(A.Y, B.Y, C.Y));
            for (int32 Y = FMath::Max(0, MinY); Y <= FMath::Min(Size - 1, MaxY); ++Y)
            for (int32 X = FMath::Max(0, MinX); X <= FMath::Min(Size - 1, MaxX); ++X)
            {
                const float S = ((X - A.X) * V.Y - (Y - A.Y) * V.X) / Normal.Z;
                const float T = ((Y - A.Y) * U.X - (X - A.X) * U.Y) / Normal.Z;
                if (S < 0 || T < 0 || S + T > 1) { continue; }
                const float Z = A.Z + S * U.Z + T * V.Z;
                const int32 Offset = Y * Size + X;
                if (Z > Depth[Offset]) { Depth[Offset] = Z; Pixels[Offset] = Color; ++Visible; }
            }
        }
        Require(Visible > 0, TEXT("No visible triangles. Try a different view."));
        TArray64<uint8> PNG;
        FImageUtils::PNGCompressImageArray(Size, Size, Pixels, PNG);
        const FString File = Directory / FString::Printf(TEXT("mesh_%06d.png"), int32(Frames[Frame]->AsNumber()));
        Require(!PNG.IsEmpty() && FFileHelper::SaveArrayToFile(PNG, *File), TEXT("Could not save frame PNG"));
        Images.Add(File);
    }
    Result->RemoveField(TEXT("poses"));
    Result->SetArrayField(TEXT("morph_weights"), MorphSamples);
    Result->SetArrayField(TEXT("images"), LevelStrings(Images));
}
