// Animation layer interfaces, self layers and linked layer nodes. The engine keeps
// UAnimGraphNode_LinkedAnimLayer's setup helpers private to its module, so the same
// reflected fields are filled in here before the node allocates its pins.
static UEdGraph* FindLayerGraph(UBlueprint* BP, FName Layer, UClass*& Interface)
{
    Interface = nullptr;
    for (const FBPInterfaceDescription& Description : BP->ImplementedInterfaces)
    {
        for (UEdGraph* Graph : Description.Graphs)
        {
            if (Graph && Graph->GetFName() == Layer && Graph->IsA<UAnimationGraph>())
            { Interface = Description.Interface; return Graph; }
        }
    }
    for (UEdGraph* Graph : BP->FunctionGraphs)
    {
        if (Graph && Graph->GetFName() == Layer && Layer != UEdGraphSchema_K2::GN_AnimGraph && Graph->IsA<UAnimationGraph>())
        { return Graph; }
    }
    return nullptr;
}

static UK2Node* NewLinkedLayer(UAnimBlueprint* BP, UEdGraph* Graph, const FJson& Op)
{
    const FName Layer(*String(Op, TEXT("layer")));
    UClass* Interface = nullptr;
    UEdGraph* Source = FindLayerGraph(BP, Layer, Interface);
    Require(Source != nullptr, TEXT("Layer not found. Implement its interface or add it with add_layer: ") + Layer.ToString());
    Require(Source != Graph, TEXT("A layer cannot link itself"));
    auto* Node = NewObject<UAnimGraphNode_LinkedAnimLayer>(Graph);
    auto* Field = FindFProperty<FStructProperty>(Node->GetClass(), TEXT("FunctionReference"));
    Require(Field && Field->Struct == FMemberReference::StaticStruct(), TEXT("Unsupported linked layer node"));
    FMemberReference& Reference = *Field->ContainerPtrToValuePtr<FMemberReference>(Node);
    Node->Node.Layer = Layer;
    Node->Node.Interface = Interface;
    if (Interface)
    {
        Node->InterfaceGuid = Source->InterfaceGuid;
        FGuid Function;
        FBlueprintEditorUtils::GetFunctionGuidFromClassByFieldName(
            FBlueprintEditorUtils::GetMostUpToDateClass(Interface), Layer, Function);
        Reference.SetExternalMember(Layer, Interface, Function);
    }
    else { Reference.SetSelfMember(Layer); }
    if (Op->HasField(TEXT("instance")))
    {
        Require(Interface != nullptr, TEXT("A self layer cannot use another instance"));
        auto* Other = Cast<UAnimBlueprint>(LoadExactAsset(String(Op, TEXT("instance"))));
        Require(Other && Other != BP && Other->GeneratedClass && Other->GeneratedClass->ImplementsInterface(Interface) &&
            (Other->bIsTemplate || Other->TargetSkeleton == BP->TargetSkeleton),
            TEXT("instance must be an animation Blueprint with this interface and skeleton"));
        Node->Node.InstanceClass = Other->GeneratedClass.Get();
    }
    return Node;
}

// Layer parameters start as hidden optional pins. Show them so they can be connected.
static void ShowLayerPins(UK2Node* Node)
{
    auto* Field = FindFProperty<FArrayProperty>(Node->GetClass(), TEXT("CustomPinProperties"));
    const auto* Item = Field ? CastField<FStructProperty>(Field->Inner) : nullptr;
    Require(Item && Item->Struct == FOptionalPinFromProperty::StaticStruct(), TEXT("Unsupported linked layer pins"));
    FScriptArrayHelper Pins(Field, Field->ContainerPtrToValuePtr<void>(Node));
    for (int32 I = 0; I < Pins.Num(); ++I) { reinterpret_cast<FOptionalPinFromProperty*>(Pins.GetRawPtr(I))->bShowPin = true; }
    if (Pins.Num()) { Node->ReconstructNode(); }
}

// Returns the new graph's result node. Pose inputs are added in call order.
static UAnimGraphNode_Root* AddAnimationLayer(UBlueprint* BP, const FJson& Op, TArray<UAnimGraphNode_LinkedInputPose*>& Inputs)
{
    auto* Anim = Cast<UAnimBlueprint>(BP);
    Require(Anim && !UAnimBlueprint::FindRootAnimBlueprint(Anim), TEXT("add_layer requires an animation Blueprint or layer interface without an animation Blueprint parent"));
    const FString Name = String(Op, TEXT("name"));
    AvailableName(BP, Name);
    TSet<FName> Names;
    TArray<TPair<FName, TArray<FAnimBlueprintFunctionPinInfo>>> Poses;
    for (const auto& Value : Array(Op, TEXT("poses")))
    {
        const FJson Entry = AsObject(Value);
        const FString Pose = String(Entry, TEXT("name"));
        ValidName(Pose);
        Require(!Names.Contains(FName(*Pose)), TEXT("Duplicate layer input: ") + Pose);
        Names.Add(FName(*Pose));
        auto& Added = Poses.Emplace_GetRef(FName(*Pose), TArray<FAnimBlueprintFunctionPinInfo>());
        for (const auto& Item : Array(Entry, TEXT("parameters")))
        {
            const FJson Parameter = AsObject(Item);
            const FString Label = String(Parameter, TEXT("name"));
            ValidName(Label);
            Require(!Names.Contains(FName(*Label)), TEXT("Duplicate layer input: ") + Label);
            Names.Add(FName(*Label));
            Added.Value.Emplace(FName(*Label), PinType(Object(Parameter, TEXT("type"))));
        }
    }
    Require(Poses.Num() <= 16, TEXT("Limit a layer to 16 input poses"));
    BP->Modify();
    UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(BP, FName(*Name), UAnimationGraph::StaticClass(), UAnimationGraphSchema::StaticClass());
    FBlueprintEditorUtils::AddDomainSpecificGraph(BP, Graph);
    TArray<UAnimGraphNode_Root*> Roots;
    Graph->GetNodesOfClass(Roots);
    Require(Graph->GetName() == Name && Roots.Num() == 1, TEXT("Unable to create layer graph"));
    if (Op->HasField(TEXT("group"))) { Roots[0]->Node.SetGroup(FName(*String(Op, TEXT("group")))); }
    for (int32 I = 0; I < Poses.Num(); ++I)
    {
        auto* Input = NewObject<UAnimGraphNode_LinkedInputPose>(Graph);
        Graph->AddNode(Input, false, false);
        Input->CreateNewGuid();
        Input->PostPlacedNewNode();
        Input->Node.Name = Poses[I].Key;
        Input->Inputs = Poses[I].Value;
        Input->InputPoseIndex = I;
        Input->AllocateDefaultPins();
        Input->NodePosX = -400;
        Input->NodePosY = 200 * I;
        Inputs.Add(Input);
    }
    FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
    return Roots[0];
}
