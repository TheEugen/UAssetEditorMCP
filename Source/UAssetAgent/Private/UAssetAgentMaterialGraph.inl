static const TMap<FString, EMaterialProperty> SurfaceOutputs = {
    {TEXT("base_color"), MP_BaseColor}, {TEXT("metallic"), MP_Metallic}, {TEXT("specular"), MP_Specular},
    {TEXT("roughness"), MP_Roughness}, {TEXT("normal"), MP_Normal}, {TEXT("ambient_occlusion"), MP_AmbientOcclusion},
    {TEXT("emissive"), MP_EmissiveColor}, {TEXT("opacity_mask"), MP_OpacityMask}, {TEXT("opacity"), MP_Opacity},
    {TEXT("anisotropy"), MP_Anisotropy}, {TEXT("tangent"), MP_Tangent}, {TEXT("subsurface_color"), MP_SubsurfaceColor},
    {TEXT("custom_data_0"), MP_CustomData0}, {TEXT("custom_data_1"), MP_CustomData1}, {TEXT("refraction"), MP_Refraction},
    {TEXT("world_position_offset"), MP_WorldPositionOffset}, {TEXT("pixel_depth_offset"), MP_PixelDepthOffset},
    {TEXT("shading_model"), MP_ShadingModel}, {TEXT("displacement"), MP_Displacement},
    {TEXT("material_attributes"), MP_MaterialAttributes}
};

static FString SnakeName(const FString& Name)
{
    FString Out;
    for (int32 I = 0; I < Name.Len(); ++I)
    {
        const bool Upper = FChar::IsUpper(Name[I]);
        if (Upper && I && Name[I - 1] != '_' && (!FChar::IsUpper(Name[I - 1]) || (I + 1 < Name.Len() && FChar::IsLower(Name[I + 1]))))
        { Out.AppendChar('_'); }
        Out.AppendChar(FChar::ToLower(Name[I]));
    }
    return Out;
}

// Engine enums carry a short prefix such as BLEND_ or SAMPLERTYPE_.
static FString EnumName(const UEnum* Enum, int64 Value)
{
    FString Name = Enum->GetNameStringByValue(Value), Rest;
    return SnakeName(Name.Split(TEXT("_"), nullptr, &Rest) ? Rest : Name);
}

static int64 EnumValue(const UEnum* Enum, const FJson& J, const TCHAR* Key)
{
    const FString Text = String(J, Key);
    TArray<FString> Names;
    for (int32 I = 0; I < Enum->NumEnums() - 1; ++I)
    {
        const FString Name = EnumName(Enum, Enum->GetValueByIndex(I));
        if (Name.Replace(TEXT("_"), TEXT("")) == Text.Replace(TEXT("_"), TEXT("")).ToLower()) { return Enum->GetValueByIndex(I); }
        Names.Add(Name);
    }
    throw FFailure{FString::Printf(TEXT("Unknown %s: %s. Expected one of "), Key, *Text) + FString::Join(Names, TEXT(", "))};
}

struct FMaterialNodeKind
{
    const TCHAR* Type;
    const TCHAR* Class;
    const TCHAR* Links;
};

// Links map JSON fields to the expression's input properties, in the order field=Property.
static const FMaterialNodeKind MaterialNodeKinds[] = {
    {TEXT("scalar"), TEXT("ScalarParameter"), TEXT("")},
    {TEXT("vector"), TEXT("VectorParameter"), TEXT("")},
    {TEXT("texture"), TEXT("TextureSampleParameter2D"), TEXT("uv=Coordinates")},
    {TEXT("texture_sample"), TEXT("TextureSample"), TEXT("uv=Coordinates,texture_object=TextureObject")},
    {TEXT("texture_object"), TEXT("TextureObject"), TEXT("")},
    {TEXT("texture_object_parameter"), TEXT("TextureObjectParameter"), TEXT("")},
    {TEXT("static_switch"), TEXT("StaticSwitchParameter"), TEXT("a=A,b=B")},
    {TEXT("add"), TEXT("Add"), TEXT("a=A,b=B")},
    {TEXT("subtract"), TEXT("Subtract"), TEXT("a=A,b=B")},
    {TEXT("multiply"), TEXT("Multiply"), TEXT("a=A,b=B")},
    {TEXT("divide"), TEXT("Divide"), TEXT("a=A,b=B")},
    {TEXT("min"), TEXT("Min"), TEXT("a=A,b=B")},
    {TEXT("max"), TEXT("Max"), TEXT("a=A,b=B")},
    {TEXT("append"), TEXT("AppendVector"), TEXT("a=A,b=B")},
    {TEXT("distance"), TEXT("Distance"), TEXT("a=A,b=B")},
    {TEXT("lerp"), TEXT("LinearInterpolate"), TEXT("a=A,b=B,alpha=Alpha")},
    {TEXT("one_minus"), TEXT("OneMinus"), TEXT("input=Input")},
    {TEXT("saturate"), TEXT("Saturate"), TEXT("input=Input")},
    {TEXT("normalize"), TEXT("Normalize"), TEXT("input=VectorInput")},
    {TEXT("component_mask"), TEXT("ComponentMask"), TEXT("input=Input")},
    {TEXT("constant"), TEXT("Constant"), TEXT("")},
    {TEXT("constant"), TEXT("Constant2Vector"), TEXT("")},
    {TEXT("constant"), TEXT("Constant3Vector"), TEXT("")},
    {TEXT("constant"), TEXT("Constant4Vector"), TEXT("")},
    {TEXT("texture_coordinate"), TEXT("TextureCoordinate"), TEXT("")},
    {TEXT("world_position"), TEXT("WorldPosition"), TEXT("")},
    {TEXT("camera_position"), TEXT("CameraPositionWS"), TEXT("")},
    {TEXT("vertex_normal"), TEXT("VertexNormalWS"), TEXT("")},
    {TEXT("custom"), TEXT("Custom"), TEXT("")}
};

static const FMaterialNodeKind* MaterialNodeKind(const UMaterialExpression* Expression)
{
    const FString Name = Expression->GetClass()->GetName().RightChop(18); // MaterialExpression
    return Algo::FindByPredicate(MaterialNodeKinds, [&](const FMaterialNodeKind& Kind) { return Name == Kind.Class; });
}

static FString NodeKindName(const UMaterialExpression* Expression)
{
    const FMaterialNodeKind* Kind = MaterialNodeKind(Expression);
    return Kind ? Kind->Type : TEXT("expression");
}

static bool ContainsExpressionInput(const FProperty* Property)
{
    if (const auto* Items = CastField<FArrayProperty>(Property)) { return ContainsExpressionInput(Items->Inner); }
    const auto* Struct = CastField<FStructProperty>(Property);
    if (!Struct) { return false; }
    if (Struct->Struct->GetFName() == NAME_ExpressionInput) { return true; }
    for (TFieldIterator<FProperty> It(Struct->Struct); It; ++It) { if (ContainsExpressionInput(*It)) { return true; } }
    return false;
}

static TSharedPtr<FJsonValue> ColorValue(const FLinearColor& Color, int32 Count = 4)
{
    TArray<TSharedPtr<FJsonValue>> Values{MakeShared<FJsonValueNumber>(Color.R), MakeShared<FJsonValueNumber>(Color.G),
        MakeShared<FJsonValueNumber>(Color.B), MakeShared<FJsonValueNumber>(Color.A)};
    Values.SetNum(Count);
    return MakeShared<FJsonValueArray>(Values);
}

static FJson DescribeCustomOutputs(const UMaterialExpressionCustom* Custom)
{
    FJson Outputs = MakeShared<FJsonObject>();
    for (const FCustomOutput& Output : Custom->AdditionalOutputs)
    { Outputs->SetStringField(Output.OutputName.ToString(), EnumName(StaticEnum<ECustomMaterialOutputType>(), Output.OutputType)); }
    return Outputs;
}

static void DescribeMaterialNode(UMaterialExpression* Expression, const FJson& Node)
{
    Node->SetStringField(TEXT("type"), NodeKindName(Expression));
    if (!Expression->Desc.IsEmpty()) { Node->SetStringField(TEXT("desc"), Expression->Desc); }
    auto Number = [&](const TCHAR* Property)
    {
        const auto* Field = FindFProperty<FFloatProperty>(Expression->GetClass(), Property);
        return Field ? Field->GetPropertyValue_InContainer(Expression) : 0.0f;
    };
    auto Color = [&](const TCHAR* Property)
    { return *FindFProperty<FStructProperty>(Expression->GetClass(), Property)->ContainerPtrToValuePtr<FLinearColor>(Expression); };
    const FString Class = Expression->GetClass()->GetName().RightChop(18);
    if (auto* Scalar = Cast<UMaterialExpressionScalarParameter>(Expression))
    { Node->SetNumberField(TEXT("value"), Scalar->DefaultValue); }
    if (auto* Switch = Cast<UMaterialExpressionStaticSwitchParameter>(Expression))
    { Node->SetBoolField(TEXT("value"), Switch->DefaultValue); }
    if (auto* Vector = Cast<UMaterialExpressionVectorParameter>(Expression))
    { Node->SetField(TEXT("value"), ColorValue(Vector->DefaultValue)); }
    if (Class == TEXT("Constant")) { Node->SetNumberField(TEXT("value"), Number(TEXT("R"))); }
    if (Class == TEXT("Constant2Vector")) { Node->SetField(TEXT("value"), ColorValue(FLinearColor(Number(TEXT("R")), Number(TEXT("G")), 0), 2)); }
    if (Class == TEXT("Constant3Vector")) { Node->SetField(TEXT("value"), ColorValue(Color(TEXT("Constant")), 3)); }
    if (Class == TEXT("Constant4Vector")) { Node->SetField(TEXT("value"), ColorValue(Color(TEXT("Constant")))); }
    if (Class == TEXT("ComponentMask"))
    {
        FString Channels;
        for (const TCHAR* Channel : {TEXT("R"), TEXT("G"), TEXT("B"), TEXT("A")})
        {
            if (FindFProperty<FBoolProperty>(Expression->GetClass(), Channel)->GetPropertyValue_InContainer(Expression))
            { Channels += FString(Channel).ToLower(); }
        }
        Node->SetStringField(TEXT("channels"), Channels);
    }
    if (auto* Base = Cast<UMaterialExpressionTextureBase>(Expression))
    {
        if (Base->Texture) { Node->SetStringField(TEXT("texture"), Base->Texture->GetOutermost()->GetName()); }
        Node->SetStringField(TEXT("sampler_type"), EnumName(StaticEnum<EMaterialSamplerType>(), Base->SamplerType));
    }
    if (auto* Sample = Cast<UMaterialExpressionTextureSample>(Expression))
    { Node->SetStringField(TEXT("sampler_source"), EnumName(StaticEnum<ESamplerSourceMode>(), Sample->SamplerSource)); }
    if (auto* Custom = Cast<UMaterialExpressionCustom>(Expression))
    {
        Node->SetStringField(TEXT("code"), Custom->Code);
        Node->SetStringField(TEXT("description"), Custom->Description);
        Node->SetStringField(TEXT("output_type"), EnumName(StaticEnum<ECustomMaterialOutputType>(), Custom->OutputType));
        Node->SetObjectField(TEXT("outputs"), DescribeCustomOutputs(Custom));
        TArray<TSharedPtr<FJsonValue>> Names;
        for (const FCustomInput& Input : Custom->Inputs) { Names.Add(MakeShared<FJsonValueString>(Input.InputName.ToString())); }
        Node->SetArrayField(TEXT("input_names"), Names);
    }
    FJson Properties = MakeShared<FJsonObject>();
    for (TFieldIterator<FProperty> It(Expression->GetClass()); It; ++It)
    {
        if (It->GetOwnerClass() == UMaterialExpression::StaticClass() || It->GetOwnerClass() == UObject::StaticClass() ||
            !It->HasAnyPropertyFlags(CPF_Edit) || It->HasAnyPropertyFlags(CPF_Transient | CPF_EditConst) ||
            ContainsExpressionInput(*It) || It->GetFName() == TEXT("Code")) { continue; }
        FString Text;
        It->ExportTextItem_InContainer(Text, Expression, nullptr, Expression, PPF_None);
        Properties->SetStringField(It->GetName(), Text);
    }
    Node->SetObjectField(TEXT("properties"), Properties);
}

static void ForEachUsage(TFunctionRef<void(const FString&, FBoolProperty*)> Visit)
{
    for (TFieldIterator<FBoolProperty> It(UMaterial::StaticClass()); It; ++It)
    {
        const FString Name = It->GetName();
        if (Name.StartsWith(TEXT("bUsedWith")) && It->HasAnyPropertyFlags(CPF_Edit)) { Visit(SnakeName(Name.Mid(9)), *It); }
    }
}

static void DescribeMaterialGraph(UMaterial* Material, const FJson& Response)
{
    Response->SetStringField(TEXT("asset"), Material->GetOutermost()->GetName());
    Response->SetBoolField(TEXT("two_sided"), Material->TwoSided);
    Response->SetBoolField(TEXT("skeletal_mesh"), Material->bUsedWithSkeletalMesh);
    Response->SetStringField(TEXT("blend_mode"), EnumName(StaticEnum<EBlendMode>(), Material->BlendMode));
    Response->SetStringField(TEXT("domain"), EnumName(StaticEnum<EMaterialDomain>(), Material->MaterialDomain));
    Response->SetStringField(TEXT("translucency_lighting"), EnumName(StaticEnum<ETranslucencyLightingMode>(), Material->TranslucencyLightingMode));
    const auto* Shading = FindFProperty<FByteProperty>(UMaterial::StaticClass(), TEXT("ShadingModel"));
    Response->SetStringField(TEXT("shading_model"), EnumName(StaticEnum<EMaterialShadingModel>(), Shading->GetPropertyValue_InContainer(Material)));
    Response->SetNumberField(TEXT("opacity_mask_clip_value"), Material->OpacityMaskClipValue);
    Response->SetBoolField(TEXT("use_material_attributes"), Material->bUseMaterialAttributes);
    FJson Usage = MakeShared<FJsonObject>();
    ForEachUsage([&](const FString& Name, const FBoolProperty* Property)
    { Usage->SetBoolField(Name, Property->GetPropertyValue_InContainer(Material)); });
    Response->SetObjectField(TEXT("usage"), Usage);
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
        DescribeMaterialNode(Expression, Node);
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

class FMaterialGraph
{
    UMaterial* Material;
    TMap<FString, UMaterialExpression*> Aliases;
    TMap<int32, int32> Rows;
    int32 Top = 0;
    int32 Column = 0;

    static FString Flat(const FString& Name) { return Name.Replace(TEXT(" "), TEXT("")).Replace(TEXT("_"), TEXT("")).ToLower(); }

    static void Known(const FJson& Node, const TSet<FString>& Fields)
    { for (const auto& Pair : Node->Values) { Require(Fields.Contains(Pair.Key), TEXT("Unknown node field: ") + Pair.Key); } }

    static FExpressionInput* InputProperty(UMaterialExpression* Expression, const FString& Name)
    {
        const auto* Field = FindFProperty<FStructProperty>(Expression->GetClass(), *Name);
        return Field && Field->Struct->GetFName() == NAME_ExpressionInput ? Field->ContainerPtrToValuePtr<FExpressionInput>(Expression) : nullptr;
    }

    static FExpressionInput* FindInput(UMaterialExpression* Expression, const FString& Name)
    {
        const auto Pins = Expression->GetInputsView();
        for (int32 I = 0; I < Pins.Num(); ++I)
        {
            const FName Label = Expression->GetInputName(I);
            if (!Label.IsNone() && Flat(Label.ToString()) == Flat(Name)) { return Pins[I]; }
        }
        if (const FMaterialNodeKind* Kind = MaterialNodeKind(Expression))
        {
            TArray<FString> Links;
            FString(Kind->Links).ParseIntoArray(Links, TEXT(","));
            for (const FString& Link : Links)
            {
                FString Field, Property;
                Link.Split(TEXT("="), &Field, &Property);
                if (Flat(Field) == Flat(Name)) { return InputProperty(Expression, Property); }
            }
        }
        if (FExpressionInput* Input = InputProperty(Expression, Name)) { return Input; }
        if (Name.IsNumeric() && Pins.IsValidIndex(FCString::Atoi(*Name))) { return Pins[FCString::Atoi(*Name)]; }
        TArray<FString> Names;
        for (int32 I = 0; I < Pins.Num(); ++I) { Names.Add(Expression->GetInputName(I).ToString()); }
        Require(Name == TEXT("input") && Pins.Num() == 1, FString::Printf(TEXT("%s has no input %s. Inputs: "), *Expression->GetName(), *Name) +
            FString::Join(Names, TEXT(", ")));
        return Pins[0];
    }

    static int32 OutputIndex(UMaterialExpression* Source, const FString& Name)
    {
        const TArray<FExpressionOutput>& Outputs = Source->GetOutputs();
        for (int32 I = 0; I < Outputs.Num(); ++I)
        { if (!Outputs[I].OutputName.IsNone() && Outputs[I].OutputName.ToString().Equals(Name, ESearchCase::IgnoreCase)) { return I; } }
        const FString Wanted = Name.ToLower();
        for (int32 I = 0; I < Outputs.Num(); ++I)
        {
            const FExpressionOutput& Output = Outputs[I];
            if (!Output.Mask) { continue; }
            const FString Mask = FString(Output.MaskR ? TEXT("r") : TEXT("")) + (Output.MaskG ? TEXT("g") : TEXT("")) +
                (Output.MaskB ? TEXT("b") : TEXT("")) + (Output.MaskA ? TEXT("a") : TEXT(""));
            if (Mask == Wanted) { return I; }
        }
        TArray<FString> Names;
        for (const FExpressionOutput& Output : Outputs) { Names.Add(Output.OutputName.ToString()); }
        throw FFailure{FString::Printf(TEXT("%s has no output %s. Outputs: "), *Source->GetName(), *Name) + FString::Join(Names, TEXT(", "))};
    }

    // Accept "Node", "Node.r" and the {node, output_index} form returned by inspection.
    void Connect(FExpressionInput& Input, const TSharedPtr<FJsonValue>& Link, const UMaterialExpression* Target)
    {
        if (!Link || Link->IsNull()) { Input = ClearedInput(Input); return; }
        UMaterialExpression* Source = nullptr;
        int32 Index = 0;
        if (Link->Type == EJson::Object)
        {
            const FJson Item = AsObject(Link);
            Source = Find(String(Item, TEXT("node")));
            Index = Item->HasField(TEXT("output")) ? OutputIndex(Source, String(Item, TEXT("output"))) : Integer(Item, TEXT("output_index"));
            Require(Source->GetOutputs().IsValidIndex(Index), TEXT("Invalid output_index on ") + Source->GetName());
        }
        else
        {
            FString Text, Id, Channel;
            Require(Link->Type == EJson::String && Link->TryGetString(Text) && !Text.IsEmpty(), TEXT("Expected a node connection"));
            if (Text.Split(TEXT("."), &Id, &Channel)) { Source = Find(Id); Index = OutputIndex(Source, Channel); }
            else { Source = Find(Text); }
        }
        Require(Source != Target, TEXT("A node cannot feed itself: ") + Source->GetName());
        Input.Connect(Index, Source);
        Column = FMath::Max(Column, Source->MaterialExpressionEditorX + 320);
    }

    // FMaterialInput constants live outside the FExpressionInput slice and remain intact.
    static FExpressionInput ClearedInput(const FExpressionInput& Old)
    {
        FExpressionInput Empty;
        Empty.InputName = Old.InputName;
        return Empty;
    }

    void SetProperty(UMaterialExpression* Expression, const FString& Name, const FString& Value) const
    {
        const FProperty* Field = FindFProperty<FProperty>(Expression->GetClass(), *Name);
        Require(!Field || !ContainsExpressionInput(Field), TEXT("Use connections for node inputs: ") + Name);
        TGuardValue<bool> NoRecompile(GIsImportingT3D, true);
        SetNestedDefault(Expression, Name, Value);
    }

    void SetNumber(UMaterialExpression* Expression, const FString& Name, const TSharedPtr<FJsonValue>& Value) const
    { SetProperty(Expression, Name, FString::SanitizeFloat(MaterialNumber(Value))); }

    void CheckParameterName(const UMaterialExpression* Owner, FName Name) const
    {
        for (const UMaterialExpression* Other : Material->GetExpressions())
        { Require(!Other || Other == Owner || Other->GetParameterName() != Name, TEXT("Invalid or duplicate parameter: ") + Name.ToString()); }
    }

    void SetCustomOutputs(UMaterialExpressionCustom* Custom, const FJson& Types)
    {
        TArray<FName> Old;
        for (const FExpressionOutput& Output : Custom->GetOutputs()) { Old.Add(Output.OutputName); }
        Custom->AdditionalOutputs.Reset();
        for (const auto& Pair : Types->Values)
        {
            ValidName(Pair.Key);
            FCustomOutput& Output = Custom->AdditionalOutputs.AddDefaulted_GetRef();
            Output.OutputName = FName(*Pair.Key);
            Output.OutputType = static_cast<ECustomMaterialOutputType>(EnumValue(StaticEnum<ECustomMaterialOutputType>(), Types, *Pair.Key));
        }
        RefreshCustom(Custom);
        // Consumers address outputs by index, so follow each name to its new position.
        ForEachInput([&](FExpressionInput& Input, const FString& Where)
        {
            if (Input.Expression != Custom || Input.OutputIndex == 0) { return; }
            const FName Name = Old.IsValidIndex(Input.OutputIndex) ? Old[Input.OutputIndex] : NAME_None;
            const int32 Index = Custom->GetOutputs().IndexOfByPredicate([&](const FExpressionOutput& Output) { return Output.OutputName == Name; });
            Require(Index > 0, FString::Printf(TEXT("Output %s is still connected to %s"), *Name.ToString(), *Where));
            Input.Connect(Index, Custom);
        });
    }

    static void RefreshCustom(UMaterialExpressionCustom* Custom)
    {
        // RebuildOutputs is not exported. The property notification calls it.
        TGuardValue<bool> NoRecompile(GIsImportingT3D, true);
        FPropertyChangedEvent Changed(FindFProperty<FProperty>(UMaterialExpressionCustom::StaticClass(), TEXT("AdditionalOutputs")));
        Custom->PostEditChangeProperty(Changed);
    }

    void ForEachInput(TFunctionRef<void(FExpressionInput&, const FString&)> Visit) const
    {
        for (UMaterialExpression* Expression : Material->GetExpressions())
        {
            if (!Expression) { continue; }
            const auto Pins = Expression->GetInputsView();
            for (int32 I = 0; I < Pins.Num(); ++I)
            { if (Pins[I]) { Visit(*Pins[I], Expression->GetName() + TEXT(".") + Expression->GetInputName(I).ToString()); } }
        }
        for (int32 I = 0; I < MP_MAX; ++I)
        {
            const auto Property = static_cast<EMaterialProperty>(I);
            if (FExpressionInput* Input = Material->GetExpressionInputForProperty(Property))
            {
                const FString* Name = SurfaceOutputs.FindKey(Property);
                Visit(*Input, TEXT("output ") + (Name ? *Name : StaticEnum<EMaterialProperty>()->GetNameStringByValue(I)));
            }
        }
    }

public:
    explicit FMaterialGraph(UMaterial* Target) : Material(Target)
    {
        for (const UMaterialExpression* Expression : Material->GetExpressions())
        { if (Expression) { Top = FMath::Max(Top, Expression->MaterialExpressionEditorY + 400); } }
    }

    UMaterialExpression* Find(const FString& Id) const
    {
        if (UMaterialExpression* const* Alias = Aliases.Find(Id.ToLower())) { return *Alias; }
        for (UMaterialExpression* Expression : Material->GetExpressions())
        {
            if (Expression && (Expression->GetName().Equals(Id, ESearchCase::IgnoreCase) ||
                Expression->GetName().Equals(TEXT("MaterialExpression") + Id, ESearchCase::IgnoreCase))) { return Expression; }
        }
        throw FFailure{TEXT("Unknown or forward node reference: ") + Id};
    }

    void SetFields(UMaterialExpression* Expression, const FJson& Node, TSet<FString> Fields, bool New)
    {
        const FMaterialNodeKind* Kind = MaterialNodeKind(Expression);
        Fields.Append({TEXT("x"), TEXT("y"), TEXT("desc"), TEXT("properties"), TEXT("inputs")});
        Expression->Modify();
        if (Node->HasField(TEXT("properties")))
        {
            const FJson Properties = Object(Node, TEXT("properties"));
            for (const auto& Pair : Properties->Values)
            {
                SetProperty(Expression, Pair.Key, ValueString(Properties, *Pair.Key));
                if (Pair.Key == TEXT("ParameterName")) { CheckParameterName(Expression, Expression->GetParameterName()); }
            }
        }
        if (Node->HasField(TEXT("desc"))) { Expression->Desc = ValueString(Node, TEXT("desc")); }
        const FString Type = Kind ? Kind->Type : TEXT("");
        const auto* NameField = FindFProperty<FNameProperty>(Expression->GetClass(), TEXT("ParameterName"));
        if (NameField)
        {
            Fields.Add(TEXT("name"));
            if (Node->HasField(TEXT("name")) || (New && Expression->GetParameterName() == Expression->GetClass()->GetDefaultObject<UMaterialExpression>()->GetParameterName()))
            {
                const FString Name = String(Node, TEXT("name"), New ? String(Node, TEXT("id")) : FString(), false);
                Require(!Name.TrimStartAndEnd().IsEmpty() && Name.Len() <= 128 && !FName(*Name).IsNone(), TEXT("Invalid parameter name"));
                CheckParameterName(Expression, FName(*Name));
                NameField->SetPropertyValue_InContainer(Expression, FName(*Name));
            }
        }
        const bool HasValue = Node->HasField(TEXT("value"));
        const TSharedPtr<FJsonValue> Value = Node->TryGetField(TEXT("value"));
        if (auto* Scalar = Cast<UMaterialExpressionScalarParameter>(Expression))
        {
            Fields.Add(TEXT("value"));
            if (New || HasValue) { Scalar->DefaultValue = MaterialNumber(Value); }
        }
        else if (auto* Vector = Cast<UMaterialExpressionVectorParameter>(Expression))
        {
            Fields.Add(TEXT("value"));
            if (New || HasValue)
            {
                const auto RGBA = Array(Node, TEXT("value"), true);
                Require(RGBA.Num() == 4, TEXT("Vector requires [r, g, b, a]"));
                Vector->DefaultValue = FLinearColor(MaterialNumber(RGBA[0]), MaterialNumber(RGBA[1]), MaterialNumber(RGBA[2]), MaterialNumber(RGBA[3]));
            }
        }
        else if (auto* Switch = Cast<UMaterialExpressionStaticSwitchParameter>(Expression))
        {
            Fields.Add(TEXT("value"));
            if (New || HasValue)
            {
                Require(Node->HasTypedField<EJson::Boolean>(TEXT("value")), TEXT("Static switch requires a boolean value"));
                Switch->DefaultValue = Boolean(Node, TEXT("value"));
            }
        }
        else if (Type == TEXT("constant"))
        {
            Fields.Add(TEXT("value"));
            if (HasValue)
            {
                TArray<TSharedPtr<FJsonValue>> Values{Value};
                if (Value->Type == EJson::Array) { Values = Value->AsArray(); }
                const int32 Count = ConstantSize(Expression);
                Require(Values.Num() == Count, FString::Printf(TEXT("%s holds %d numbers"), *Expression->GetName(), Count));
                if (Count <= 2)
                {
                    SetNumber(Expression, TEXT("R"), Values[0]);
                    if (Count == 2) { SetNumber(Expression, TEXT("G"), Values[1]); }
                }
                else
                {
                    auto* Field = FindFProperty<FStructProperty>(Expression->GetClass(), TEXT("Constant"));
                    *Field->ContainerPtrToValuePtr<FLinearColor>(Expression) = FLinearColor(MaterialNumber(Values[0]), MaterialNumber(Values[1]),
                        MaterialNumber(Values[2]), Count == 4 ? MaterialNumber(Values[3]) : 0.0f);
                }
            }
            else { Require(!New, TEXT("constant requires a value")); }
        }
        else if (Type == TEXT("component_mask"))
        {
            Fields.Add(TEXT("channels"));
            if (New || Node->HasField(TEXT("channels")))
            {
                const FString Channels = String(Node, TEXT("channels")).ToLower();
                int32 Matched = 0;
                for (const TCHAR* Channel : {TEXT("r"), TEXT("g"), TEXT("b"), TEXT("a")})
                {
                    const bool Enabled = Channels.Contains(Channel);
                    Matched += Enabled;
                    FindFProperty<FBoolProperty>(Expression->GetClass(), Channel)->SetPropertyValue_InContainer(Expression, Enabled);
                }
                Require(Matched && Matched == Channels.Len(), TEXT("channels must combine r, g, b and a"));
            }
        }
        else if (Type == TEXT("texture_coordinate"))
        {
            Fields.Append({TEXT("index"), TEXT("tiling")});
            if (Node->HasField(TEXT("index")))
            {
                const int32 Index = Integer(Node, TEXT("index"));
                Require(Index >= 0 && Index < 8, TEXT("Texture coordinate index must be 0 to 7"));
                SetProperty(Expression, TEXT("CoordinateIndex"), FString::FromInt(Index));
            }
            if (Node->HasField(TEXT("tiling")))
            {
                const auto Tiling = Array(Node, TEXT("tiling"), true);
                Require(Tiling.Num() == 2, TEXT("tiling requires [u, v]"));
                SetNumber(Expression, TEXT("UTiling"), Tiling[0]);
                SetNumber(Expression, TEXT("VTiling"), Tiling[1]);
            }
        }
        if (auto* Base = Cast<UMaterialExpressionTextureBase>(Expression))
        {
            Fields.Append({TEXT("texture"), TEXT("sampler_type")});
            if (Node->HasField(TEXT("texture")) || (New && Type != TEXT("texture_sample")))
            {
                const FString Path = String(Node, TEXT("texture"));
                Require(IsProjectContentPath(Path) || (Path.StartsWith(TEXT("/Engine/")) && FPackageName::IsValidLongPackageName(Path)),
                    TEXT("Expected a texture package"));
                UTexture* Texture = Cast<UTexture>(LoadExactAsset(Path));
                Require(Texture && (Type != TEXT("texture") || Texture->IsA<UTexture2D>()), TEXT("Expected a Texture2D: ") + Path);
                Base->Texture = Texture;
                if (!Node->HasField(TEXT("sampler_type"))) { Base->AutoSetSampleType(); }
            }
            if (Node->HasField(TEXT("sampler_type")))
            { Base->SamplerType = static_cast<EMaterialSamplerType>(EnumValue(StaticEnum<EMaterialSamplerType>(), Node, TEXT("sampler_type"))); }
        }
        if (auto* Sample = Cast<UMaterialExpressionTextureSample>(Expression))
        {
            Fields.Add(TEXT("sampler_source"));
            if (Node->HasField(TEXT("sampler_source")))
            { Sample->SamplerSource = static_cast<ESamplerSourceMode>(EnumValue(StaticEnum<ESamplerSourceMode>(), Node, TEXT("sampler_source"))); }
        }
        if (auto* Custom = Cast<UMaterialExpressionCustom>(Expression))
        {
            Fields.Append({TEXT("code"), TEXT("description"), TEXT("output_type"), TEXT("outputs")});
            if (New || Node->HasField(TEXT("code"))) { Custom->Code = String(Node, TEXT("code")); }
            if (Node->HasField(TEXT("description"))) { Custom->Description = ValueString(Node, TEXT("description")); }
            if (New) { Custom->Inputs.Reset(); }
            if (New || Node->HasField(TEXT("output_type")))
            { Custom->OutputType = static_cast<ECustomMaterialOutputType>(EnumValue(StaticEnum<ECustomMaterialOutputType>(), Node, TEXT("output_type"))); }
            if (Node->HasField(TEXT("outputs"))) { SetCustomOutputs(Custom, Object(Node, TEXT("outputs"))); }
            else if (New) { RefreshCustom(Custom); }
        }
        if (Kind)
        {
            TArray<FString> Links;
            FString(Kind->Links).ParseIntoArray(Links, TEXT(","));
            for (const FString& Entry : Links)
            {
                FString Field, Property;
                Entry.Split(TEXT("="), &Field, &Property);
                Fields.Add(Field);
                const bool Optional = Field == TEXT("uv") || Field == TEXT("texture_object");
                if (!Node->HasField(Field))
                { Require(!New || Optional, FString::Printf(TEXT("%s requires %s"), *Type, *Field)); continue; }
                const TSharedPtr<FJsonValue> Link = Node->TryGetField(Field);
                FExpressionInput* Input = InputProperty(Expression, Property);
                Require(Input != nullptr, TEXT("Missing material input"));
                if (Link->Type == EJson::Number)
                {
                    Require(FindFProperty<FFloatProperty>(Expression->GetClass(), *(TEXT("Const") + Property)) != nullptr,
                        FString::Printf(TEXT("%s.%s needs a node. Use a constant node for numbers"), *Type, *Field));
                    SetNumber(Expression, TEXT("Const") + Property, Link);
                    *Input = ClearedInput(*Input);
                }
                else { Connect(*Input, Link, Expression); }
            }
        }
        if (Node->HasField(TEXT("inputs")))
        {
            const FJson Inputs = Object(Node, TEXT("inputs"));
            if (auto* Custom = Cast<UMaterialExpressionCustom>(Expression))
            {
                // Add every pin first. Growing the array moves existing inputs.
                for (const auto& Pair : Inputs->Values)
                {
                    ValidName(Pair.Key);
                    if (!Custom->Inputs.ContainsByPredicate([&](const FCustomInput& Input) { return Input.InputName == FName(*Pair.Key); }))
                    { Custom->Inputs.AddDefaulted_GetRef().InputName = FName(*Pair.Key); }
                }
            }
            for (const auto& Pair : Inputs->Values) { Connect(*FindInput(Expression, Pair.Key), Pair.Value, Expression); }
        }
        if (Node->HasField(TEXT("x"))) { Expression->MaterialExpressionEditorX = Integer(Node, TEXT("x")); }
        if (Node->HasField(TEXT("y"))) { Expression->MaterialExpressionEditorY = Integer(Node, TEXT("y")); }
        Known(Node, Fields);
    }

    static int32 ConstantSize(const UMaterialExpression* Expression)
    {
        const FString Class = Expression->GetClass()->GetName().RightChop(18);
        return Class == TEXT("Constant2Vector") ? 2 : Class == TEXT("Constant3Vector") ? 3 : Class == TEXT("Constant4Vector") ? 4 : 1;
    }

    UMaterialExpression* Add(const FJson& Node, TSet<FString> Fields = {})
    {
        const FString Id = String(Node, TEXT("id"));
        ValidName(Id);
        const FName ObjectName(*(TEXT("Node_") + Id));
        Require(!Aliases.Contains(Id.ToLower()) && !StaticFindObjectFast(nullptr, Material, ObjectName), TEXT("Duplicate node id: ") + Id);
        const FString Type = String(Node, TEXT("type"));
        Fields.Append({TEXT("id"), TEXT("type")});
        FString ClassName;
        if (Type == TEXT("expression"))
        {
            Fields.Add(TEXT("class"));
            ClassName = String(Node, TEXT("class"));
            ClassName.RemoveFromStart(TEXT("/Script/Engine."));
            ClassName.RemoveFromStart(TEXT("MaterialExpression"));
        }
        else if (Type == TEXT("constant"))
        {
            const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
            const int32 Count = Node->TryGetArrayField(TEXT("value"), Values) ? Values->Num() : 1;
            Require(Count >= 1 && Count <= 4, TEXT("constant requires a number or 2 to 4 numbers"));
            ClassName = Count == 1 ? FString(TEXT("Constant")) : FString::Printf(TEXT("Constant%dVector"), Count);
        }
        else
        {
            const FMaterialNodeKind* Kind = Algo::FindByPredicate(MaterialNodeKinds, [&](const FMaterialNodeKind& Entry) { return Type == Entry.Type; });
            Require(Kind != nullptr, TEXT("Unsupported material node: ") + Type);
            ClassName = Kind->Class;
        }
        UClass* Class = FindObject<UClass>(nullptr, *(TEXT("/Script/Engine.MaterialExpression") + ClassName));
        Require(Class && Class->IsChildOf(UMaterialExpression::StaticClass()) && !Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated),
            TEXT("Unknown material expression class: ") + ClassName);
        Column = 0;
        auto* Expression = NewObject<UMaterialExpression>(Material, Class, ObjectName, RF_Transactional);
        Expression->Material = Material;
        SetFields(Expression, Node, Fields, true);
        if (!Node->HasField(TEXT("x"))) { Expression->MaterialExpressionEditorX = Column; }
        if (!Node->HasField(TEXT("y"))) { Expression->MaterialExpressionEditorY = Top + Rows.FindOrAdd(Column)++ * 320; }
        Expression->UpdateMaterialExpressionGuid(true, false);
        Expression->UpdateParameterGuid(true, false);
        Material->GetExpressionCollection().AddExpression(Expression);
        Aliases.Add(Id.ToLower(), Expression);
        return Expression;
    }

    void ConnectOutput(const FString& Name, const TSharedPtr<FJsonValue>& Link)
    {
        const auto* Property = SurfaceOutputs.Find(Name);
        Require(Property != nullptr, TEXT("Unknown or inactive material output: ") + Name);
        const bool Disconnect = !Link || Link->IsNull();
        Require(Disconnect || Material->IsPropertyActiveInEditor(*Property), FString::Printf(
            TEXT("Unknown or inactive material output: %s. Check domain, blend_mode, shading_model and translucency_lighting (now %s, %s, %s)"), *Name,
            *EnumName(StaticEnum<EMaterialDomain>(), Material->MaterialDomain), *EnumName(StaticEnum<EBlendMode>(), Material->BlendMode),
            *EnumName(StaticEnum<ETranslucencyLightingMode>(), Material->TranslucencyLightingMode)));
        FExpressionInput* Input = Material->GetExpressionInputForProperty(*Property);
        Require(Input != nullptr, TEXT("Missing material input"));
        Connect(*Input, Link, nullptr);
    }

    void Settings(const FJson& J, const TSet<FString>& Other)
    {
        TSet<FString> Fields = Other;
        Fields.Append({TEXT("domain"), TEXT("blend_mode"), TEXT("shading_model"), TEXT("translucency_lighting"), TEXT("two_sided"),
            TEXT("opacity_mask_clip_value"), TEXT("use_material_attributes"), TEXT("usage")});
        for (const auto& Pair : J->Values) { Require(Fields.Contains(Pair.Key), TEXT("Unknown material setting: ") + Pair.Key); }
        if (J->HasField(TEXT("domain")))
        { Material->MaterialDomain = static_cast<EMaterialDomain>(EnumValue(StaticEnum<EMaterialDomain>(), J, TEXT("domain"))); }
        if (J->HasField(TEXT("blend_mode")))
        { Material->BlendMode = static_cast<EBlendMode>(EnumValue(StaticEnum<EBlendMode>(), J, TEXT("blend_mode"))); }
        if (J->HasField(TEXT("shading_model")))
        { Material->SetShadingModel(static_cast<EMaterialShadingModel>(EnumValue(StaticEnum<EMaterialShadingModel>(), J, TEXT("shading_model")))); }
        if (J->HasField(TEXT("translucency_lighting")))
        {
            Material->TranslucencyLightingMode = static_cast<ETranslucencyLightingMode>(
                EnumValue(StaticEnum<ETranslucencyLightingMode>(), J, TEXT("translucency_lighting")));
        }
        if (J->HasField(TEXT("two_sided"))) { Material->TwoSided = Boolean(J, TEXT("two_sided")); }
        if (J->HasField(TEXT("use_material_attributes"))) { Material->bUseMaterialAttributes = Boolean(J, TEXT("use_material_attributes")); }
        if (J->HasField(TEXT("opacity_mask_clip_value")))
        { Material->OpacityMaskClipValue = MaterialNumber(J->TryGetField(TEXT("opacity_mask_clip_value"))); }
        if (J->HasField(TEXT("usage")))
        {
            const FJson Usage = Object(J, TEXT("usage"));
            TSet<FString> Pending;
            for (const auto& Pair : Usage->Values) { Pending.Add(Pair.Key); }
            TArray<FString> Names;
            ForEachUsage([&](const FString& Name, FBoolProperty* Property)
            {
                Names.Add(Name);
                if (Pending.Remove(Name)) { Property->SetPropertyValue_InContainer(Material, Boolean(Usage, *Name)); }
            });
            Require(Pending.IsEmpty(), TEXT("Unknown usage flag. Expected ") + FString::Join(Names, TEXT(", ")));
        }
    }

    void Delete(UMaterialExpression* Expression, const FJson& Result)
    {
        TArray<TSharedPtr<FJsonValue>> Broken;
        ForEachInput([&](FExpressionInput& Input, const FString& Where)
        {
            if (Input.Expression != Expression) { return; }
            Input = ClearedInput(Input);
            Broken.Add(MakeShared<FJsonValueString>(Where));
        });
        for (UMaterialExpression* Other : Material->GetExpressions())
        {
            const auto* Usage = Cast<UMaterialExpressionNamedRerouteUsage>(Other);
            Require(!Usage || Usage->Declaration != Expression, TEXT("Delete the reroute usages of this declaration first"));
        }
        Material->RemoveExpressionParameter(Expression);
        Material->GetExpressionCollection().RemoveExpression(Expression);
        for (auto It = Aliases.CreateIterator(); It; ++It) { if (It->Value == Expression) { It.RemoveCurrent(); } }
        // Free the object name, so a rebuilt graph can use the same ids.
        Expression->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional | REN_ForceNoResetLoaders);
        Expression->MarkAsGarbage();
        if (Result) { Result->SetArrayField(TEXT("disconnected"), Broken); }
    }

    void Apply(const FJson& Op, const FJson& Result)
    {
        const FString Kind = String(Op, TEXT("op"));
        if (Kind == TEXT("add_node")) { Result->SetStringField(TEXT("node"), Add(Op, {TEXT("op")})->GetName()); }
        else if (Kind == TEXT("set_node"))
        {
            UMaterialExpression* Expression = Find(String(Op, TEXT("node")));
            SetFields(Expression, Op, {TEXT("op"), TEXT("node")}, false);
            Expression->UpdateMaterialExpressionGuid(true, false);
        }
        else if (Kind == TEXT("connect") || Kind == TEXT("disconnect"))
        {
            const bool Join = Kind == TEXT("connect");
            TSet<FString> Fields{TEXT("op"), TEXT("node"), TEXT("input")};
            if (Join) { Fields.Add(TEXT("from")); Require(Op->HasField(TEXT("from")), TEXT("connect requires from")); }
            Known(Op, Fields);
            UMaterialExpression* Target = Find(String(Op, TEXT("node")));
            Connect(*FindInput(Target, String(Op, TEXT("input"), TEXT("input"), false)), Join ? Op->TryGetField(TEXT("from")) : nullptr, Target);
        }
        else if (Kind == TEXT("connect_output") || Kind == TEXT("disconnect_output"))
        {
            const bool Join = Kind == TEXT("connect_output");
            TSet<FString> Fields{TEXT("op"), TEXT("output")};
            if (Join) { Fields.Add(TEXT("from")); Require(Op->HasField(TEXT("from")), TEXT("connect_output requires from")); }
            Known(Op, Fields);
            ConnectOutput(String(Op, TEXT("output")), Join ? Op->TryGetField(TEXT("from")) : nullptr);
        }
        else if (Kind == TEXT("delete_node")) { Known(Op, {TEXT("op"), TEXT("node")}); Delete(Find(String(Op, TEXT("node"))), Result); }
        else if (Kind == TEXT("clear_graph"))
        {
            Known(Op, {TEXT("op")});
            ForEachInput([](FExpressionInput& Input, const FString&) { Input = ClearedInput(Input); });
            TArray<UMaterialExpression*> All;
            // Usages precede their declarations here, so declarations never look referenced.
            for (UMaterialExpression* Expression : Material->GetExpressions())
            { if (Expression) { All.Insert(Expression, Expression->IsA<UMaterialExpressionNamedRerouteUsage>() ? 0 : All.Num()); } }
            for (UMaterialExpression* Expression : All) { Delete(Expression, nullptr); }
            Result->SetNumberField(TEXT("deleted"), All.Num());
            Rows.Reset();
            Top = 0;
        }
        else
        {
            Require(Kind == TEXT("set_material"), TEXT("Unsupported master material operation: ") + Kind);
            Settings(Op, {TEXT("op")});
        }
    }

    // Shader translation reports a loop only as a generic error. Name a node on it instead.
    void CheckCycles() const
    {
        TMap<UMaterialExpression*, bool> Visited;
        TFunction<void(UMaterialExpression*)> Visit = [&](UMaterialExpression* Expression)
        {
            if (const bool* Done = Visited.Find(Expression))
            { Require(*Done, TEXT("Connection loop through ") + Expression->GetName()); return; }
            Visited.Add(Expression, false);
            for (const FExpressionInput* Input : Expression->GetInputsView()) { if (Input && Input->Expression) { Visit(Input->Expression); } }
            Visited[Expression] = true;
        };
        for (UMaterialExpression* Expression : Material->GetExpressions()) { if (Expression) { Visit(Expression); } }
    }
};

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
    auto* Material = NewObject<UMaterial>(CreatePackage(*Package), *FPackageName::GetLongPackageAssetName(Package),
        RF_Public | RF_Standalone | RF_Transactional);
    FMaterialGraph Graph(Material);
    Graph.Settings(Request, {TEXT("action"), TEXT("asset"), TEXT("dry_run"), TEXT("nodes"), TEXT("outputs"), TEXT("skeletal_mesh")});
    if (Material->MaterialDomain == MD_Surface || Request->HasField(TEXT("skeletal_mesh")))
    { Material->bUsedWithSkeletalMesh = Boolean(Request, TEXT("skeletal_mesh"), true); }

    // Inputs can reference earlier nodes only. This rules out cycles before compilation.
    TArray<UMaterialExpression*> Built;
    for (int32 I = 0; I < Nodes.Num(); ++I)
    {
        Response->SetNumberField(TEXT("node_index"), I);
        Built.Add(Graph.Add(AsObject(Nodes[I])));
    }
    Response->RemoveField(TEXT("node_index"));
    for (const auto& Pair : Outputs->Values) { Graph.ConnectOutput(Pair.Key, Pair.Value); }
    int32 Right = 0;
    for (const UMaterialExpression* Expression : Built) { Right = FMath::Max(Right, Expression->MaterialExpressionEditorX + 360); }
    for (int32 I = 0; I < Built.Num(); ++I)
    { if (!AsObject(Nodes[I])->HasField(TEXT("x"))) { Built[I]->MaterialExpressionEditorX -= Right; } }
    Material->PostEditChange();
    ValidateMaterialShaders(Material, nullptr, Response);
    DescribeMaterialGraph(Material, Response);
    if (!Dry) { SaveStandaloneAsset(Material, Package, Filename, FString(), Response); }
}

static void EditMaterialGraph(UMaterial* Material, const FJson& Request, const FJson& Response,
    const FString& Package, const FString& Filename, const FString& Before)
{
    const bool Dry = Boolean(Request, TEXT("dry_run"), true);
    Response->SetBoolField(TEXT("dry_run"), Dry);
    const auto Operations = Array(Request, TEXT("operations"), true);
    Require(!Operations.IsEmpty() && Operations.Num() <= 1000, TEXT("Supply 1 to 1000 material operations"));
    Material->Modify();
    Material->PreEditChange(nullptr);
    FMaterialGraph Graph(Material);
    TArray<TSharedPtr<FJsonValue>> Results;
    for (int32 I = 0; I < Operations.Num(); ++I)
    {
        Response->SetNumberField(TEXT("operation_index"), I);
        const FJson Op = AsObject(Operations[I]);
        FJson Result = MakeShared<FJsonObject>();
        Result->SetStringField(TEXT("op"), String(Op, TEXT("op")));
        Graph.Apply(Op, Result);
        Results.Add(JsonValue(Result));
    }
    Response->RemoveField(TEXT("operation_index"));
    Response->SetArrayField(TEXT("operations"), Results);
    Graph.CheckCycles();
    Material->BuildEditorParameterList();
    Material->PostEditChange();
    ValidateMaterialShaders(Material, nullptr, Response);
    DescribeMaterialGraph(Material, Response);
    if (!Dry) { SaveStandaloneAsset(Material, Package, Filename, Before, Response); }
}
