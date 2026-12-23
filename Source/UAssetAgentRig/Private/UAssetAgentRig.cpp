#include "IUAssetAgentRig.h"
#include "ControlRigBlueprint.h"
#include "RigVMModel/RigVMController.h"
#include "RigVMModel/RigVMGraph.h"
#include "RigVMModel/RigVMNode.h"
#include "RigVMModel/RigVMPin.h"
#include "RigVMModel/RigVMLink.h"
#include "RigVMModel/Nodes/RigVMUnitNode.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Rigs/RigHierarchy.h"
#include "Misc/ScopeExit.h"

namespace
{
using FJson = TSharedPtr<FJsonObject>;

void Check(bool Value, const FString& Error)
{
    if (!Value) { throw Error; }
}

FString String(const FJsonObject& Object, const TCHAR* Key, bool Required = true)
{
    FString Value;
    Check(Object.TryGetStringField(Key, Value) || (!Required && !Object.HasField(Key)), FString(TEXT("Expected string: ")) + Key);
    Check(!Required || !Value.IsEmpty(), FString(TEXT("Expected nonempty string: ")) + Key);
    return Value;
}

TSharedPtr<FJsonValue> Json(const FJson& Object) { return MakeShared<FJsonValueObject>(Object); }

FJson DescribePin(URigVMPin* Pin)
{
    FJson Result = MakeShared<FJsonObject>();
    Result->SetStringField(TEXT("path"), Pin->GetPinPath());
    Result->SetStringField(TEXT("type"), Pin->GetCPPType());
    Result->SetStringField(TEXT("direction"), StaticEnum<ERigVMPinDirection>()->GetNameStringByValue(int64(Pin->GetDirection())));
    Result->SetStringField(TEXT("default"), Pin->GetDefaultValue());
    TArray<TSharedPtr<FJsonValue>> Children;
    for (URigVMPin* Child : Pin->GetSubPins()) { Children.Add(Json(DescribePin(Child))); }
    Result->SetArrayField(TEXT("subpins"), Children);
    return Result;
}

URigVMGraph* SelectGraph(UControlRigBlueprint* Blueprint, const FString& Path)
{
    if (Path.IsEmpty()) { return Blueprint->GetModel(); }
    URigVMGraph* Match = nullptr;
    for (URigVMGraph* Graph : Blueprint->GetAllModels())
    {
        if (Graph->GetNodePath() == Path || Graph->GetPathName() == Path || Graph->GetName() == Path)
        {
            Check(Match == nullptr, TEXT("Ambiguous RigVM graph; use its full path"));
            Match = Graph;
        }
    }
    Check(Match != nullptr, TEXT("RigVM graph not found: ") + Path);
    return Match;
}

void Describe(UControlRigBlueprint* Blueprint, const FJsonObject& Request, FJsonObject& Response)
{
    const FString Mode = String(Request, TEXT("response_mode"), false);
    Check(!Request.HasField(TEXT("node_filter")), TEXT("Control Rig inspection uses RigVM graph selection"));
    URigVMGraph* Selected = Mode == TEXT("graph") ? SelectGraph(Blueprint, String(Request, TEXT("graph"))) : nullptr;
    FJson Result = MakeShared<FJsonObject>();
    Result->SetStringField(TEXT("asset"), Blueprint->GetOutermost()->GetName());
    Result->SetStringField(TEXT("asset_class"), Blueprint->GetClass()->GetPathName());
    Result->SetStringField(TEXT("kind"), TEXT("control_rig"));
    TArray<TSharedPtr<FJsonValue>> Graphs;
    for (URigVMGraph* Graph : Blueprint->GetAllModels())
    {
        if (Selected && Graph != Selected) { continue; }
        FJson Item = MakeShared<FJsonObject>();
        Item->SetStringField(TEXT("name"), Graph->GetName());
        Item->SetStringField(TEXT("path"), Graph->GetNodePath());
        Item->SetNumberField(TEXT("node_count"), Graph->GetNodes().Num());
        if (Mode != TEXT("summary"))
        {
            TArray<TSharedPtr<FJsonValue>> Nodes, Links;
            for (URigVMNode* Node : Graph->GetNodes())
            {
                FJson Entry = MakeShared<FJsonObject>();
                Entry->SetStringField(TEXT("name"), Node->GetName());
                Entry->SetStringField(TEXT("class"), Node->GetClass()->GetPathName());
                Entry->SetNumberField(TEXT("x"), Node->GetPosition().X);
                Entry->SetNumberField(TEXT("y"), Node->GetPosition().Y);
                if (auto* Unit = Cast<URigVMUnitNode>(Node))
                { Entry->SetStringField(TEXT("struct"), GetPathNameSafe(Unit->GetScriptStruct())); }
                TArray<TSharedPtr<FJsonValue>> Pins;
                for (URigVMPin* Pin : Node->GetPins()) { Pins.Add(Json(DescribePin(Pin))); }
                Entry->SetArrayField(TEXT("pins"), Pins);
                Nodes.Add(Json(Entry));
            }
            for (URigVMLink* Link : Graph->GetLinks())
            {
                FJson Entry = MakeShared<FJsonObject>();
                Entry->SetStringField(TEXT("from"), Link->GetSourcePinPath());
                Entry->SetStringField(TEXT("to"), Link->GetTargetPinPath());
                Links.Add(Json(Entry));
            }
            Item->SetArrayField(TEXT("nodes"), Nodes);
            Item->SetArrayField(TEXT("links"), Links);
        }
        Graphs.Add(Json(Item));
    }
    Result->SetArrayField(TEXT("rig_graphs"), Graphs);
    TArray<TSharedPtr<FJsonValue>> Hierarchy;
    for (const FRigElementKey& Key : Blueprint->Hierarchy->GetAllKeys())
    {
        FJson Entry = MakeShared<FJsonObject>();
        Entry->SetStringField(TEXT("name"), Key.Name.ToString());
        Entry->SetStringField(TEXT("type"), StaticEnum<ERigElementType>()->GetNameStringByValue(int64(Key.Type)));
        if (Blueprint->Hierarchy->Find<FRigTransformElement>(Key))
        { Entry->SetStringField(TEXT("initial_local_transform"), Blueprint->Hierarchy->GetLocalTransform(Key, true).ToString()); }
        Hierarchy.Add(Json(Entry));
    }
    Result->SetArrayField(TEXT("hierarchy"), Hierarchy);
    Response.SetObjectField(TEXT("blueprint"), Result);
}

void Edit(UControlRigBlueprint* Blueprint, const FJsonObject& Op, FJsonObject& Response)
{
    const FString Kind = String(Op, TEXT("op"));
    if (Kind == TEXT("set_rig_initial_transform"))
    {
        const int64 Type = StaticEnum<ERigElementType>()->GetValueByNameString(String(Op, TEXT("type")));
        Check(Type != INDEX_NONE, TEXT("Unknown rig element type"));
        FRigElementKey Key(FName(*String(Op, TEXT("name"))), ERigElementType(Type));
        Check(Blueprint->Hierarchy->Find<FRigTransformElement>(Key) != nullptr, TEXT("Rig hierarchy transform element not found"));
        FTransform Transform;
        Check(Transform.InitFromString(String(Op, TEXT("value"))) && !Transform.ContainsNaN(), TEXT("Invalid transform"));
        Blueprint->Hierarchy->Modify();
        Blueprint->Hierarchy->SetLocalTransform(Key, Transform, true, true, false);
        Blueprint->PropagateHierarchyFromBPToInstances();
        return;
    }
    URigVMGraph* Graph = SelectGraph(Blueprint, String(Op, TEXT("graph"), false));
    Check(Graph != nullptr, TEXT("Control Rig has no model graph"));
    URigVMController* Controller = Blueprint->GetController(Graph);
    Check(Controller != nullptr, TEXT("Control Rig has no graph controller"));
    bool Success = false;
    if (Kind == TEXT("add_rig_unit"))
    {
        double X = 0, Y = 0;
        Op.TryGetNumberField(TEXT("x"), X);
        Op.TryGetNumberField(TEXT("y"), Y);
        Check(FMath::IsFinite(X) && FMath::IsFinite(Y), TEXT("Node position must be finite"));
        const FString Name = String(Op, TEXT("name"));
        Check(Graph->FindNodeByName(FName(*Name)) == nullptr, TEXT("Node name already exists"));
        auto* Node = Controller->AddUnitNodeFromStructPath(String(Op, TEXT("struct")), TEXT("Execute"), FVector2D(X, Y), Name, false);
        Success = Node != nullptr;
        if (Node) { Response.SetStringField(TEXT("added_node"), Node->GetName()); }
    }
    else if (Kind == TEXT("remove_rig_node"))
    { Success = Controller->RemoveNodeByName(FName(*String(Op, TEXT("name"))), false); }
    else if (Kind == TEXT("set_rig_pin_default"))
    {
        Check(Op.HasField(TEXT("value")), TEXT("Pin default requires a value"));
        Success = Controller->SetPinDefaultValue(String(Op, TEXT("pin")), String(Op, TEXT("value"), false), true, false);
    }
    else if (Kind == TEXT("connect_rig_pins"))
    { Success = Controller->AddLink(String(Op, TEXT("from")), String(Op, TEXT("to")), false); }
    else if (Kind == TEXT("disconnect_rig_pins"))
    { Success = Controller->BreakLink(String(Op, TEXT("from")), String(Op, TEXT("to")), false); }
    else { throw TEXT("Unsupported Control Rig operation: ") + Kind; }
    Check(Success, TEXT("RigVM rejected operation: ") + Kind);
}
}

class FUAssetAgentRig : public IUAssetAgentRig
{
public:
    bool Run(UBlueprint* Asset, const FJsonObject& Request, FJsonObject& Response, FString& Error) override
    {
        try
        {
            auto* Blueprint = Cast<UControlRigBlueprint>(Asset);
            Check(Blueprint && Blueprint->Hierarchy, TEXT("Expected a Control Rig Blueprint with a hierarchy"));
            if (String(Request, TEXT("action")) == TEXT("apply"))
            {
                const TArray<TSharedPtr<FJsonValue>>* Operations = nullptr;
                Check(Request.TryGetArrayField(TEXT("operations"), Operations) && Operations->Num() <= 1000, TEXT("Expected at most 1000 rig operations"));
                const bool AutoCompile = Blueprint->GetAutoVMRecompile();
                Blueprint->SetAutoVMRecompile(false);
                ON_SCOPE_EXIT { Blueprint->SetAutoVMRecompile(AutoCompile); };
                Blueprint->Modify();
                for (int32 Index = 0; Index < Operations->Num(); ++Index)
                {
                    Response.SetNumberField(TEXT("operation_index"), Index);
                    Check((*Operations)[Index]->Type == EJson::Object, TEXT("Expected operation object"));
                    Edit(Blueprint, *(*Operations)[Index]->AsObject(), Response);
                }
                Response.RemoveField(TEXT("operation_index"));
                FCompilerResultsLog Log;
                FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection, &Log);
                Blueprint->RecompileVM();
                TArray<TSharedPtr<FJsonValue>> Errors;
                for (const auto& Message : Blueprint->GetCompileLog().Messages)
                { Errors.Add(MakeShared<FJsonValueString>(Message->ToText().ToString())); }
                Response.SetArrayField(TEXT("rig_diagnostics"), Errors);
                Check(Log.NumErrors == 0 && Blueprint->GetCompileLog().NumErrors == 0 && Blueprint->Status != BS_Error, TEXT("Control Rig compilation failed"));
                if (String(Request, TEXT("response_mode"), false) == TEXT("minimal")) { return true; }
            }
            Describe(Blueprint, Request, Response);
            return true;
        }
        catch (const FString& Message) { Error = Message; return false; }
    }
};

IMPLEMENT_MODULE(FUAssetAgentRig, UAssetAgentRig)
