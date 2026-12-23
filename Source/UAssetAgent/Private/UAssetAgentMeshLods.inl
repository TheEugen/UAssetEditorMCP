// The request describes LODs 1..N. Every reduction starts from the original mesh.
static void RegenerateMeshLods(UObject* Asset, const FJson& Op)
{
    UStaticMesh* Static = Cast<UStaticMesh>(Asset);
    USkeletalMesh* Skeletal = Cast<USkeletalMesh>(Asset);
    Require(Static || Skeletal, TEXT("regenerate_lods requires a static or skeletal mesh"));
    const auto Percentages = Array(Op, TEXT("triangle_percentages"), true);
    Require(Percentages.Num() > 0 && Percentages.Num() < MAX_STATIC_MESH_LODS,
        TEXT("Specify 1 to 7 triangle_percentages for LODs after LOD 0"));
    const int32 Count = Percentages.Num() + 1;
    const auto Sizes = Array(Op, TEXT("lod_screen_sizes"));
    Require(!Op->HasField(TEXT("lod_screen_sizes")) || Sizes.Num() == Count,
        TEXT("lod_screen_sizes requires one value per LOD including LOD 0"));
    Require(!Op->HasField(TEXT("replace_imported")) || Op->HasTypedField<EJson::Boolean>(TEXT("replace_imported")),
        TEXT("replace_imported must be a boolean"));
    const bool ReplaceImported = Boolean(Op, TEXT("replace_imported"));
    const TCHAR* Imported = TEXT("Mesh has authored lower LODs. Set replace_imported:true to replace them");
    TArray<float> Fractions{1.0f}, Screens;
    for (const auto& Value : Percentages)
    {
        double Percent = 0;
        Require(Value->Type == EJson::Number && Value->TryGetNumber(Percent) &&
            Percent > 0 && Percent < 100 && float(Percent / 100) > 0 && float(Percent / 100) < Fractions.Last(),
            TEXT("triangle_percentages must strictly decrease between 0 and 100, exclusive"));
        Fractions.Add(float(Percent / 100));
    }
    for (int32 Index = 0; Index < Count; ++Index)
    {
        double Size = 1.0 / (1 << Index);
        Require(Sizes.IsEmpty() || (Sizes[Index]->Type == EJson::Number && Sizes[Index]->TryGetNumber(Size) &&
            Size >= 0 && Size <= 1 && (!Index || float(Size) < Screens.Last())),
            TEXT("lod_screen_sizes must decrease strictly within [0, 1]"));
        Screens.Add(float(Size));
    }

    auto* Manager = FModuleManager::LoadModulePtr<IMeshReductionManagerModule>(TEXT("MeshReductionInterface"));
    Require(Manager != nullptr, TEXT("Mesh reduction module unavailable"));
    IMeshReduction* Reducer = Static ? Manager->GetStaticMeshReductionInterface() : Manager->GetSkeletalMeshReductionInterface();
    Require(Reducer && Reducer->IsSupported(), TEXT("No supported mesh reduction plugin for this mesh"));
    int32 BaseTriangles = 0;
    if (Static)
    {
        FStaticMeshCompilingManager::Get().FinishCompilation({Static});
        Require(Static->GetNumLODs() && Static->GetNumSourceModels() && Static->IsMeshDescriptionValid(0),
            TEXT("Static mesh has no editable LOD 0"));
        Require(Static->LODForCollision < Count && Static->GetMinLOD().Default < Count,
            TEXT("Requested chain would remove the collision or minimum LOD"));
        for (int32 Index = 1; Index < Static->GetNumSourceModels(); ++Index)
        { Require(ReplaceImported || !Static->IsMeshDescriptionValid(Index), Imported); }
        BaseTriangles = Static->GetNumTriangles(0);
        Static->SetNumSourceModels(1);
        Static->SetNumSourceModels(Count);
        Static->bAutoComputeLODScreenSize = false;
        Static->GetSourceModel(0).ScreenSize.Default = Screens[0];
        for (int32 Index = 1; Index < Count; ++Index)
        {
            FStaticMeshSourceModel& Level = Static->GetSourceModel(Index);
            Level.BuildSettings = Static->GetSourceModel(0).BuildSettings;
            Level.ReductionSettings.BaseLODModel = 0;
            Level.ReductionSettings.PercentTriangles = Fractions[Index];
            Level.ScreenSize.Default = Screens[Index];
        }
        Static->PostEditChange();
        FStaticMeshCompilingManager::Get().FinishCompilation({Static});
        Require(Static->GetNumLODs() == Count, TEXT("Static mesh LOD build incomplete"));
        Static->GetRenderData()->ResolveSectionInfo(Static);
    }
    else
    {
        FSkinnedAssetCompilingManager::Get().FinishCompilation({Skeletal});
        const auto* Model = Skeletal->GetImportedModel();
        Require(Model && Skeletal->GetLODNum() && Model->LODModels.Num() == Skeletal->GetLODNum() &&
            Skeletal->GetSkeleton(), TEXT("Skeletal mesh needs a valid imported model and skeleton"));
        Require(!Skeletal->GetLODSettings(), TEXT("Shared skeletal LOD Settings control this mesh"));
        Require(Skeletal->GetMeshClothingAssets().IsEmpty(), TEXT("Cannot replace LODs with clothing bindings"));
        Require(Skeletal->GetMinLod().Default < Count, TEXT("Requested chain would remove the minimum LOD"));
        for (int32 Index = 1; Index < Skeletal->GetLODNum(); ++Index)
        {
            Require(ReplaceImported || (Skeletal->GetLODInfo(Index)->bHasBeenSimplified &&
                !Skeletal->HasMeshDescription(Index)), Imported);
        }
        BaseTriangles = Model->LODModels[0].IndexBuffer.Num() / 3;
        const ITargetPlatform* Platform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
        Require(Platform != nullptr, TEXT("Missing target platform for skeletal mesh reduction"));
        {
            // Defer render-data rebuild until every new LOD has both settings and geometry.
            FScopedSkeletalMeshPostEditChange Edit(Skeletal);
            FSkeletalMeshUpdateContext Context;
            Context.SkeletalMesh = Skeletal;
            Skeletal->InvalidateDeriveDataCacheGUID();
            for (int32 Index = Skeletal->GetLODNum() - 1; Index > 0; --Index)
            { FLODUtilities::RemoveLOD(Context, Index); }
            Skeletal->GetLODInfo(0)->ScreenSize.Default = Screens[0];
            for (int32 Index = 1; Index < Count; ++Index)
            {
                FSkeletalMeshLODInfo& Level = Skeletal->AddLODInfo();
                Level.ScreenSize.Default = Screens[Index];
                auto& Settings = Level.ReductionSettings;
                Settings.BaseLOD = 0;
                Settings.TerminationCriterion = SMTC_NumOfTriangles;
                Settings.ReductionMethod = SMOT_NumOfTriangles;
                Settings.NumOfTrianglesPercentage = Fractions[Index];
                Settings.MaxNumOfTrianglesPercentage = MAX_uint32;
                Settings.bRemapMorphTargets = !Skeletal->GetMorphTargets().IsEmpty();
                FLODUtilities::SimplifySkeletalMeshLOD(Context, Index, Platform);
                if (!Model->LODModels.IsValidIndex(Index))
                {
                    Skeletal->RemoveLODInfo(Index);
                    throw FFailure{TEXT("Skeletal mesh reduction failed")};
                }
            }
        }
        FSkinnedAssetCompilingManager::Get().FinishCompilation({Skeletal});
        Require(Skeletal->GetLODNum() == Count && Skeletal->GetImportedModel()->LODModels.Num() == Count,
            TEXT("Skeletal mesh LOD build incomplete"));
    }
    int32 Previous = BaseTriangles;
    for (int32 Index = 0; Index < Count; ++Index)
    {
        const int32 Actual = Static ? Static->GetNumTriangles(Index) :
            Skeletal->GetImportedModel()->LODModels[Index].IndexBuffer.Num() / 3;
        Require(Actual > 0 && (Index ? Actual < Previous : Actual == BaseTriangles),
            FString::Printf(TEXT("LOD %d has %d triangles after reduction (previous %d). Check the source mesh and targets"),
                Index, Actual, Previous));
        Previous = Actual;
    }
}
