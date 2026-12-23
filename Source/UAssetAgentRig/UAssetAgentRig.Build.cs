using UnrealBuildTool;

public class UAssetAgentRig : ModuleRules
{
    public UAssetAgentRig(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        bEnableExceptions = true;
        PrivateDependencyModuleNames.AddRange(new[] {
            "Core", "CoreUObject", "Engine", "Json", "UnrealEd", "UAssetAgent",
            "RigVM", "RigVMDeveloper", "ControlRig", "ControlRigDeveloper"
        });
    }
}
