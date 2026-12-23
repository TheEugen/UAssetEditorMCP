static const TMap<FString, EMaterialProperty> SurfaceOutputs = {
    {TEXT("base_color"), MP_BaseColor}, {TEXT("metallic"), MP_Metallic}, {TEXT("specular"), MP_Specular},
    {TEXT("roughness"), MP_Roughness}, {TEXT("normal"), MP_Normal}, {TEXT("ambient_occlusion"), MP_AmbientOcclusion},
    {TEXT("emissive"), MP_EmissiveColor}, {TEXT("opacity_mask"), MP_OpacityMask}, {TEXT("opacity"), MP_Opacity}
};

static void DescribeMaterialGraph(UMaterial* Material, const FJson& Response)
{
    Response->SetStringField(TEXT("asset"), Material->GetOutermost()->GetName());
    Response->SetBoolField(TEXT("two_sided"), Material->TwoSided);
    Response->SetBoolField(TEXT("skeletal_mesh"), Material->bUsedWithSkeletalMesh);
    Response->SetStringField(TEXT("blend_mode"), StaticEnum<EBlendMode>()->GetNameStringByValue(Material->BlendMode).RightChop(6).ToLower());
    auto DescribeLink = [](const FJson& Links, const FString& Key, const FExpressionInput* Input)
    {
        if (!Input || !Input->Expression) { return; }
        FJson Link = MakeShared<FJsonObject>();
        Link->SetStringField(TEXT("node"), Input->Expression->GetName());
        Link->SetNumberField(TEXT("output_index"), Input->OutputIndex);
        Links->SetObjectField(Key, Link);
    };
    TArray<TSharedPtr<FJsonValue>> Nodes;
    for (UMaterialExpression* Expression : Material->GetExpressions())
    {
        if (!Expression) { continue; }
        FJson Node = MakeShared<FJsonObject>();
        Node->SetStringField(TEXT("id"), Expression->GetName());
        Node->SetStringField(TEXT("class"), Expression->GetClass()->GetName());
        Node->SetNumberField(TEXT("x"), Expression->MaterialExpressionEditorX);
        Node->SetNumberField(TEXT("y"), Expression->MaterialExpressionEditorY);
        if (!Expression->GetParameterName().IsNone())
        { Node->SetStringField(TEXT("name"), Expression->GetParameterName().ToString()); }
        if (auto* Scalar = Cast<UMaterialExpressionScalarParameter>(Expression))
        { Node->SetNumberField(TEXT("value"), Scalar->DefaultValue); }
        if (auto* Switch = Cast<UMaterialExpressionStaticSwitchParameter>(Expression))
        { Node->SetBoolField(TEXT("value"), Switch->DefaultValue); }
        if (auto* Vector = Cast<UMaterialExpressionVectorParameter>(Expression))
        {
            const FLinearColor Color = Vector->DefaultValue;
            Node->SetArrayField(TEXT("value"), {MakeShared<FJsonValueNumber>(Color.R), MakeShared<FJsonValueNumber>(Color.G),
                MakeShared<FJsonValueNumber>(Color.B), MakeShared<FJsonValueNumber>(Color.A)});
        }
        if (auto* Sample = Cast<UMaterialExpressionTextureSampleParameter2D>(Expression); Sample && Sample->Texture)
        { Node->SetStringField(TEXT("texture"), Sample->Texture->GetOutermost()->GetName()); }
        FJson Inputs = MakeShared<FJsonObject>();
        auto Pins = Expression->GetInputsView();
        for (int32 I = 0; I < Pins.Num(); ++I)
        { DescribeLink(Inputs, Expression->GetInputName(I).ToString(), Pins[I]); }
        Node->SetObjectField(TEXT("inputs"), Inputs);
        Nodes.Add(JsonValue(Node));
    }
    Response->SetArrayField(TEXT("nodes"), Nodes);
    FJson Outputs = MakeShared<FJsonObject>();
    for (const auto& Pair : SurfaceOutputs)
    { DescribeLink(Outputs, Pair.Key, Material->GetExpressionInputForProperty(Pair.Value)); }
    Response->SetObjectField(TEXT("outputs"), Outputs);
}

static void CreateMaterialGraph(const FJson& Request, const FJson& Response)
{
    const FString Package = PackagePath(Request);
    const FString Filename = AssetFilename(Package);
    const bool Dry = Boolean(Request, TEXT("dry_run"), true);
    Response->SetBoolField(TEXT("dry_run"), Dry);
    Require(!FPackageName::DoesPackageExist(Package) && !IFileManager::Get().FileExists(*Filename), TEXT("Material target already exists"));
    const auto Nodes = Array(Request, TEXT("nodes"), true);
    const FJson Outputs = Object(Request, TEXT("outputs"));
    Require(Nodes.Num() > 0 && Nodes.Num() <= 256 && !Outputs->Values.IsEmpty(), TEXT("Supply 1-256 nodes and at least one output"));
    const FString Blend = String(Request, TEXT("blend_mode"), TEXT("opaque"), false);
    Require(Blend == TEXT("opaque") || Blend == TEXT("masked") || Blend == TEXT("translucent"), TEXT("Unsupported blend_mode"));
    auto* Material = NewObject<UMaterial>(CreatePackage(*Package), *FPackageName::GetLongPackageAssetName(Package),
        RF_Public | RF_Standalone | RF_Transactional);
    Material->BlendMode = Blend == TEXT("masked") ? BLEND_Masked : Blend == TEXT("translucent") ? BLEND_Translucent : BLEND_Opaque;
    Material->TwoSided = Boolean(Request, TEXT("two_sided"));
    Material->bUsedWithSkeletalMesh = Boolean(Request, TEXT("skeletal_mesh"), true);

    // Inputs can reference earlier nodes only. This rules out cycles before compilation.
    TMap<FName, UMaterialExpression*> Built;
    TSet<FName> Names;
    TMap<int32, int32> Rows;
    int32 Column = 0;
    auto Wire = [&](FExpressionInput& Input, const FString& Link)
    {
        FString Id, Channel;
        if (!Link.Split(TEXT("."), &Id, &Channel)) { Id = Link; }
        UMaterialExpression* Source = Built.FindRef(FName(*Id));
        Require(Source != nullptr, TEXT("Unknown or forward node reference: ") + Link);
        int32 Index = 0;
        if (Id != Link)
        {
            Require(Channel.Len() == 1 && FString(TEXT("rgba")).FindChar(Channel[0], Index) &&
                (Source->IsA<UMaterialExpressionTextureSampleParameter2D>() || Source->IsA<UMaterialExpressionVectorParameter>()),
                TEXT("Expected .r, .g, .b or .a on a vector or texture: ") + Link);
            ++Index;
        }
        Input.Connect(Index, Source);
        Column = FMath::Max(Column, Source->MaterialExpressionEditorX + 320);
    };
    for (int32 I = 0; I < Nodes.Num(); ++I)
    {
        Response->SetNumberField(TEXT("node_index"), I);
        const FJson Node = AsObject(Nodes[I]);
        const FString Id = String(Node, TEXT("id"));
        ValidName(Id);
        Require(!Built.Contains(FName(*Id)), TEXT("Duplicate node id: ") + Id);
        const FString Type = String(Node, TEXT("type"));
        TSet<FString> Fields{TEXT("id"), TEXT("type")};
        auto Parameter = [&]()
        {
            Fields.Add(TEXT("name"));
            const FString Name = String(Node, TEXT("name"), Id, false);
            Require(!Name.TrimStartAndEnd().IsEmpty() && Name.Len() <= 128, TEXT("Invalid parameter name"));
            const FName Key(*Name);
            Require(!Key.IsNone() && !Names.Contains(Key), TEXT("Invalid or duplicate parameter: ") + Name);
            Names.Add(Key);
            return Key;
        };
        Column = 0;
        const FName ObjectName(*(TEXT("Node_") + Id));
        UMaterialExpression* Expression = nullptr;
        if (Type == TEXT("scalar"))
        {
            auto* Scalar = NewObject<UMaterialExpressionScalarParameter>(Material, ObjectName, RF_Transactional);
            Scalar->ParameterName = Parameter();
            Fields.Add(TEXT("value"));
            Scalar->DefaultValue = MaterialNumber(Node->TryGetField(TEXT("value")));
            Expression = Scalar;
        }
        else if (Type == TEXT("vector"))
        {
            auto* Vector = NewObject<UMaterialExpressionVectorParameter>(Material, ObjectName, RF_Transactional);
            Vector->ParameterName = Parameter();
            Fields.Add(TEXT("value"));
            const auto RGBA = Array(Node, TEXT("value"), true);
            Require(RGBA.Num() == 4, TEXT("Vector requires [r, g, b, a]"));
            Vector->DefaultValue = FLinearColor(MaterialNumber(RGBA[0]), MaterialNumber(RGBA[1]),
                MaterialNumber(RGBA[2]), MaterialNumber(RGBA[3]));
            Expression = Vector;
        }
        else if (Type == TEXT("texture"))
        {
            Fields.Add(TEXT("texture"));
            const FString Path = String(Node, TEXT("texture"));
            Require(IsProjectContentPath(Path) || (Path.StartsWith(TEXT("/Engine/")) && FPackageName::IsValidLongPackageName(Path)),
                TEXT("Expected a texture package"));
            auto* Sample = NewObject<UMaterialExpressionTextureSampleParameter2D>(Material, ObjectName, RF_Transactional);
            Sample->ParameterName = Parameter();
            Sample->Texture = Cast<UTexture2D>(LoadExactAsset(Path));
            Require(Sample->Texture != nullptr, TEXT("Expected a Texture2D: ") + Path);
            Sample->AutoSetSampleType();
            Expression = Sample;
        }
        else if (Type == TEXT("one_minus"))
        {
            auto* Invert = NewObject<UMaterialExpressionOneMinus>(Material, ObjectName, RF_Transactional);
            Fields.Add(TEXT("input"));
            Wire(Invert->Input, String(Node, TEXT("input")));
            Expression = Invert;
        }
        else
        {
            auto Binary = [&](auto* Op)
            {
                Fields.Add(TEXT("a"));
                Fields.Add(TEXT("b"));
                Wire(Op->A, String(Node, TEXT("a")));
                Wire(Op->B, String(Node, TEXT("b")));
                Expression = Op;
            };
            if (Type == TEXT("multiply")) { Binary(NewObject<UMaterialExpressionMultiply>(Material, ObjectName, RF_Transactional)); }
            else if (Type == TEXT("add")) { Binary(NewObject<UMaterialExpressionAdd>(Material, ObjectName, RF_Transactional)); }
            else if (Type == TEXT("lerp"))
            {
                auto* Lerp = NewObject<UMaterialExpressionLinearInterpolate>(Material, ObjectName, RF_Transactional);
                Binary(Lerp);
                Fields.Add(TEXT("alpha"));
                Wire(Lerp->Alpha, String(Node, TEXT("alpha")));
            }
            else if (Type == TEXT("static_switch"))
            {
                auto* Switch = NewObject<UMaterialExpressionStaticSwitchParameter>(Material, ObjectName, RF_Transactional);
                Binary(Switch);
                Switch->ParameterName = Parameter();
                Fields.Add(TEXT("value"));
                Require(Node->HasTypedField<EJson::Boolean>(TEXT("value")), TEXT("Static switch requires a boolean value"));
                Switch->DefaultValue = Boolean(Node, TEXT("value"));
            }
            else { throw FFailure{TEXT("Unsupported material node: ") + Type}; }
        }
        for (const auto& Pair : Node->Values) { Require(Fields.Contains(Pair.Key), TEXT("Unknown node field: ") + Pair.Key); }
        Expression->Material = Material;
        Expression->MaterialExpressionEditorX = Column;
        Expression->MaterialExpressionEditorY = Rows.FindOrAdd(Column)++ * 320;
        Expression->UpdateMaterialExpressionGuid(true, false);
        Expression->UpdateParameterGuid(true, false);
        Material->GetExpressionCollection().AddExpression(Expression);
        Built.Add(FName(*Id), Expression);
    }
    Response->RemoveField(TEXT("node_index"));
    for (const auto& Pair : Outputs->Values)
    {
        const auto* Property = SurfaceOutputs.Find(Pair.Key);
        Require(Property && Material->IsPropertyActiveInEditor(*Property), TEXT("Unknown or inactive material output: ") + Pair.Key);
        FExpressionInput* Input = Material->GetExpressionInputForProperty(*Property);
        Require(Input != nullptr, TEXT("Missing material input"));
        Wire(*Input, String(Outputs, *Pair.Key));
    }
    int32 Right = 0;
    for (auto& Pair : Built) { Right = FMath::Max(Right, Pair.Value->MaterialExpressionEditorX + 360); }
    for (auto& Pair : Built) { Pair.Value->MaterialExpressionEditorX -= Right; }
    Material->PostEditChange();
    ValidateMaterialShaders(Material, nullptr, Response);
    DescribeMaterialGraph(Material, Response);
    if (!Dry) { SaveStandaloneAsset(Material, Package, Filename, FString(), Response); }
}
