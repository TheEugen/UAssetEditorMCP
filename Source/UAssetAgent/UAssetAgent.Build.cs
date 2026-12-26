using UnrealBuildTool;

public class UAssetAgent : ModuleRules
{
    public UAssetAgent(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        bEnableExceptions = true;
        if (Target.Platform == UnrealTargetPlatform.Win64)
        {
            PublicSystemLibraries.Add("bcrypt.lib");
            PrivateDependencyModuleNames.Add("FBX");
        }
        PrivateIncludePathModuleNames.Add("PythonScriptPlugin");
        PublicDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine" });
        PrivateDependencyModuleNames.AddRange(new[] {
            "UnrealEd", "BlueprintGraph", "Kismet", "KismetCompiler", "Json", "AssetRegistry", "Projects", "InputCore",
            "AnimGraph", "AnimGraphRuntime", "AnimationModifiers", "AnimationBlueprintLibrary", "TargetPlatform",
            "SkeletalMeshUtilitiesCommon", "MeshReductionInterface", "MeshUtilities", "Slate",
            "UMG", "UMGEditor", "SlateCore", "MovieScene", "AssetTools", "RHI", "RenderCore", "GameplayTags",
            "MaterialEditor", "Landscape", "Foliage", "NavigationSystem", "ImageWrapper"
        });
    }
}
