#include <Kite/MaterialGraph.hpp>
#include "MaterialGraphInternal.hpp"
#include <stdexcept>

namespace Kite {
namespace {
    using Type = MaterialValueType;
    MaterialNodePinDefinition Input(std::string name, Type type, float value) {
        if (type == Type::MaterialAttributes) {
            return {std::move(name), type, MaterialValue{Type::MaterialAttributes, {}}};
        }
        return {std::move(name), type, MaterialValue{type, std::vector<float>(MaterialGraphInternal::Width(type), value)}};
    }

    MaterialNodePropertyDefinition StringProperty(std::string name, std::vector<std::string> choices = {}) {
        MaterialNodePropertyDefinition property;
        property.Name = std::move(name); property.AllowedStrings = std::move(choices);
        return property;
    }

    MaterialNodePropertyDefinition BoolProperty(std::string name, bool defaultVal = false) {
        MaterialNodePropertyDefinition property;
        property.Name = std::move(name);
        property.Kind = MaterialPropertyKind::Boolean;
        property.Required = false;
        property.Default = defaultVal;
        return property;
    }

    MaterialNodePropertyDefinition NumberProperty(std::string name, float defaultVal, bool required = false) {
        MaterialNodePropertyDefinition property;
        property.Name = std::move(name);
        property.Kind = MaterialPropertyKind::Number;
        property.NumberType = Type::Float;
        property.Required = required;
        property.Default = MaterialValue{Type::Float, {defaultVal}};
        return property;
    }

    void Add(MaterialNodeRegistry& registry, MaterialNodeDefinition definition) {
        MaterialGraphDiagnostic error;
        if (!registry.Register(std::move(definition), &error)) throw std::logic_error(error.Message);
    }

    void RegisterInputs(MaterialNodeRegistry& registry) {
        MaterialNodeDefinition uv; uv.Type = "InputUV";
        uv.Signatures = {{{}, {{"uv", Type::Float2, {}}}}};
        Add(registry, std::move(uv));

        MaterialNodeDefinition inputTime; inputTime.Type = "InputTime";
        inputTime.Signatures = {{{}, {{"time", Type::Float, {}}}}};
        Add(registry, std::move(inputTime));

        MaterialNodeDefinition inputWorldPos; inputWorldPos.Type = "InputWorldPosition";
        inputWorldPos.Signatures = {{{}, {{"position", Type::Float3, {}}}}};
        Add(registry, std::move(inputWorldPos));

        MaterialNodeDefinition sceneWind; sceneWind.Type = "SceneWind";
        sceneWind.Signatures = {{{}, {
            {"windDirection", Type::Float3, {}},
            {"windSpeed", Type::Float, {}},
            {"windVector", Type::Float3, {}}
        }}};
        Add(registry, std::move(sceneWind));

        MaterialNodeDefinition shorelineWetness; shorelineWetness.Type = "ShorelineWetness";
        shorelineWetness.Signatures = {{{}, {
            {"wetness", Type::Float, {}},
            {"waterHeight", Type::Float, {}},
            {"depthBelowWater", Type::Float, {}}
        }}};
        Add(registry, std::move(shorelineWetness));

        MaterialNodeDefinition vertexColor; vertexColor.Type = "VertexColor";
        vertexColor.Signatures = {{{}, {
            {"rgba", Type::Float4, {}},
            {"rgb", Type::Float3, {}},
            {"r", Type::Float, {}},
            {"g", Type::Float, {}},
            {"b", Type::Float, {}},
            {"a", Type::Float, {}}
        }}};
        Add(registry, std::move(vertexColor));

        MaterialNodeDefinition uv1; uv1.Type = "UV1";
        uv1.Signatures = {{{}, {{"uv", Type::Float2, {}}}}};
        Add(registry, std::move(uv1));

        MaterialNodeDefinition worldNormal; worldNormal.Type = "WorldNormal";
        worldNormal.Signatures = {{{}, {{"normal", Type::Float3, {}}}}};
        Add(registry, std::move(worldNormal));

        MaterialNodeDefinition worldTangent; worldTangent.Type = "WorldTangent";
        worldTangent.Signatures = {{{}, {{"tangent", Type::Float3, {}}, {"sign", Type::Float, {}}}}};
        Add(registry, std::move(worldTangent));

        MaterialNodeDefinition viewDir; viewDir.Type = "ViewDirection";
        viewDir.Signatures = {{{}, {{"direction", Type::Float3, {}}}}};
        Add(registry, std::move(viewDir));

        MaterialNodeDefinition camPos; camPos.Type = "CameraPosition";
        camPos.Signatures = {{{}, {{"position", Type::Float3, {}}}}};
        Add(registry, std::move(camPos));

        MaterialNodeDefinition objPos; objPos.Type = "ObjectPosition";
        objPos.Signatures = {{{}, {{"position", Type::Float3, {}}}}};
        Add(registry, std::move(objPos));

        MaterialNodeDefinition objBounds; objBounds.Type = "ObjectBounds";
        objBounds.Signatures = {{{}, {{"center", Type::Float3, {}}, {"extent", Type::Float3, {}}, {"radius", Type::Float, {}}}}};
        Add(registry, std::move(objBounds));

        MaterialNodeDefinition instRandom; instRandom.Type = "InstanceRandom";
        instRandom.Signatures = {{{}, {{"value", Type::Float, {}}}}};
        Add(registry, std::move(instRandom));

        MaterialNodeDefinition screenPos; screenPos.Type = "ScreenPosition";
        screenPos.Signatures = {{{}, {{"uv", Type::Float2, {}}, {"pixel", Type::Float2, {}}, {"xyzw", Type::Float4, {}}}}};
        Add(registry, std::move(screenPos));

        MaterialNodeDefinition sceneDepth; sceneDepth.Type = "SceneDepth";
        sceneDepth.Signatures = {{{}, {{"depth", Type::Float, {}}}}};
        Add(registry, std::move(sceneDepth));

        MaterialNodeDefinition pixelDepth; pixelDepth.Type = "PixelDepth";
        pixelDepth.Signatures = {{{}, {{"depth", Type::Float, {}}}}};
        Add(registry, std::move(pixelDepth));

        MaterialNodeDefinition frontFace; frontFace.Type = "IsFrontFace";
        frontFace.Signatures = {{{}, {{"isFrontFace", Type::Float, {}}}}};
        Add(registry, std::move(frontFace));

        MaterialNodeDefinition parameter; parameter.Type = "ParameterRef";
        parameter.ParameterAttribute = "parameter";
        parameter.Attributes = {StringProperty("parameter")};
        parameter.Signatures = {{{}, {{"value", std::nullopt, {}}}}};
        Add(registry, std::move(parameter));

        MaterialNodeDefinition constant; constant.Type = "Constant";
        MaterialNodePropertyDefinition valueProp;
        valueProp.Name = "value";
        valueProp.Kind = MaterialPropertyKind::Number;
        valueProp.AllowAnyNumberType = true;
        valueProp.Required = true;
        constant.Properties = {std::move(valueProp)};
        for (auto type : {Type::Float, Type::Float2, Type::Float3, Type::Float4}) {
            constant.Signatures.push_back({{}, {{"value", type, {}}}});
        }
        Add(registry, std::move(constant));

        MaterialNodeDefinition collectionParam; collectionParam.Type = "CollectionParameter";
        MaterialNodePropertyDefinition collPathProp = StringProperty("collectionPath");
        collPathProp.Required = false;
        collPathProp.Default = std::string("");
        MaterialNodePropertyDefinition collParamNameProp = StringProperty("parameterName");
        collParamNameProp.Required = false;
        collParamNameProp.Default = std::string("");
        MaterialNodePropertyDefinition collParamKindProp = StringProperty("parameterKind", {"Scalar", "Vector"});
        collParamKindProp.Required = false;
        collParamKindProp.Default = std::string("Scalar");
        collectionParam.Properties = {
            std::move(collPathProp),
            std::move(collParamNameProp),
            std::move(collParamKindProp),
            NumberProperty("slotIndex", 0.0f, false),
            NumberProperty("parameterIndex", 0.0f, false)
        };
        collectionParam.Signatures = {{{}, {
            {"value", Type::Float, {}},
            {"rgb", Type::Float3, {}},
            {"rgba", Type::Float4, {}}
        }}};
        Add(registry, std::move(collectionParam));
    }

    void RegisterBinaryArithmetic(MaterialNodeRegistry& registry, std::string nodeType, float defaultA, float defaultB) {
        const std::vector<Type> types{Type::Float, Type::Float2, Type::Float3, Type::Float4};
        MaterialNodeDefinition node; node.Type = std::move(nodeType);
        for (auto a : types) for (auto b : types) {
            if (a != b && a != Type::Float && b != Type::Float) continue;
            const auto result = MaterialGraphInternal::Width(a) >= MaterialGraphInternal::Width(b) ? a : b;
            node.Signatures.push_back({{Input("a", a, defaultA), Input("b", b, defaultB)}, {{"result", result, {}}}});
        }
        Add(registry, std::move(node));
    }

    void RegisterUnary(MaterialNodeRegistry& registry, std::string nodeType, float defaultX = 0.0f) {
        const std::vector<Type> types{Type::Float, Type::Float2, Type::Float3, Type::Float4};
        MaterialNodeDefinition node; node.Type = std::move(nodeType);
        for (auto type : types)
            node.Signatures.push_back({{Input("x", type, defaultX)}, {{"result", type, {}}}});
        Add(registry, std::move(node));
    }

    void RegisterArithmetic(MaterialNodeRegistry& registry) {
        const std::vector<Type> types{Type::Float, Type::Float2, Type::Float3, Type::Float4};
        const std::vector<Type> vecTypes{Type::Float2, Type::Float3, Type::Float4};
        RegisterBinaryArithmetic(registry, "Multiply", 0.0f, 1.0f);
        RegisterBinaryArithmetic(registry, "Add", 0.0f, 0.0f);
        RegisterBinaryArithmetic(registry, "Subtract", 0.0f, 0.0f);
        RegisterBinaryArithmetic(registry, "Divide", 1.0f, 1.0f);
        RegisterBinaryArithmetic(registry, "Modulo", 0.0f, 1.0f);
        RegisterBinaryArithmetic(registry, "Min", 0.0f, 0.0f);
        RegisterBinaryArithmetic(registry, "Max", 0.0f, 0.0f);

        RegisterUnary(registry, "OneMinus", 0.0f);
        RegisterUnary(registry, "Abs", 0.0f);
        RegisterUnary(registry, "Sign", 0.0f);
        RegisterUnary(registry, "Floor", 0.0f);
        RegisterUnary(registry, "Ceil", 0.0f);
        RegisterUnary(registry, "Round", 0.0f);
        RegisterUnary(registry, "Frac", 0.0f);
        RegisterUnary(registry, "Saturate", 0.0f);
        RegisterUnary(registry, "Sin", 0.0f);
        RegisterUnary(registry, "Cos", 0.0f);
        RegisterUnary(registry, "Sqrt", 1.0f);
        RegisterUnary(registry, "Exp", 0.0f);
        RegisterUnary(registry, "Log", 1.0f);

        MaterialNodeDefinition atan2Node; atan2Node.Type = "Atan2";
        for (auto type : types)
            atan2Node.Signatures.push_back({{Input("y", type, 0.0f), Input("x", type, 1.0f)}, {{"result", type, {}}}});
        Add(registry, std::move(atan2Node));

        MaterialNodeDefinition clampNode; clampNode.Type = "Clamp";
        for (auto type : types)
            clampNode.Signatures.push_back({{Input("x", type, 0.0f), Input("min", type, 0.0f), Input("max", type, 1.0f)}, {{"result", type, {}}}});
        Add(registry, std::move(clampNode));

        MaterialNodeDefinition power; power.Type = "Power";
        for (auto type : types)
            power.Signatures.push_back({{Input("base", type, 1.0f), Input("exponent", type, 1.0f)}, {{"result", type, {}}}});
        Add(registry, std::move(power));

        MaterialNodeDefinition lerp; lerp.Type = "Lerp";
        for (auto type : types)
            lerp.Signatures.push_back({{Input("a", type, 0), Input("b", type, 1), Input("alpha", Type::Float, 0)}, {{"result", type, {}}}});
        Add(registry, std::move(lerp));

        MaterialNodeDefinition stepNode; stepNode.Type = "Step";
        for (auto x : types) {
            stepNode.Signatures.push_back({{Input("edge", x, 0.5f), Input("x", x, 0.0f)}, {{"result", x, {}}}});
            if (x != Type::Float)
                stepNode.Signatures.push_back({{Input("edge", Type::Float, 0.5f), Input("x", x, 0.0f)}, {{"result", x, {}}}});
        }
        Add(registry, std::move(stepNode));

        MaterialNodeDefinition smoothstepNode; smoothstepNode.Type = "Smoothstep";
        for (auto x : types) {
            smoothstepNode.Signatures.push_back({{Input("min", x, 0.0f), Input("max", x, 1.0f), Input("x", x, 0.5f)}, {{"result", x, {}}}});
            if (x != Type::Float)
                smoothstepNode.Signatures.push_back({{Input("min", Type::Float, 0.0f), Input("max", Type::Float, 1.0f), Input("x", x, 0.5f)}, {{"result", x, {}}}});
        }
        Add(registry, std::move(smoothstepNode));

        MaterialNodeDefinition remapNode; remapNode.Type = "Remap";
        for (auto x : types) {
            remapNode.Signatures.push_back({{Input("x", x, 0.5f), Input("inMin", x, 0.0f), Input("inMax", x, 1.0f), Input("outMin", x, 0.0f), Input("outMax", x, 1.0f)}, {{"result", x, {}}}});
            if (x != Type::Float)
                remapNode.Signatures.push_back({{Input("x", x, 0.5f), Input("inMin", Type::Float, 0.0f), Input("inMax", Type::Float, 1.0f), Input("outMin", Type::Float, 0.0f), Input("outMax", Type::Float, 1.0f)}, {{"result", x, {}}}});
        }
        Add(registry, std::move(remapNode));

        // Vector Math
        MaterialNodeDefinition dotNode; dotNode.Type = "Dot";
        for (auto type : vecTypes)
            dotNode.Signatures.push_back({{Input("a", type, 0.0f), Input("b", type, 0.0f)}, {{"result", Type::Float, {}}}});
        Add(registry, std::move(dotNode));

        MaterialNodeDefinition crossNode; crossNode.Type = "Cross";
        crossNode.Signatures.push_back({{Input("a", Type::Float3, 0.0f), Input("b", Type::Float3, 0.0f)}, {{"result", Type::Float3, {}}}});
        Add(registry, std::move(crossNode));

        MaterialNodeDefinition normalizeNode; normalizeNode.Type = "Normalize";
        for (auto type : vecTypes)
            normalizeNode.Signatures.push_back({{Input("x", type, 0.0f)}, {{"result", type, {}}}});
        Add(registry, std::move(normalizeNode));

        MaterialNodeDefinition lengthNode; lengthNode.Type = "Length";
        for (auto type : vecTypes)
            lengthNode.Signatures.push_back({{Input("x", type, 0.0f)}, {{"result", Type::Float, {}}}});
        Add(registry, std::move(lengthNode));

        MaterialNodeDefinition distNode; distNode.Type = "Distance";
        for (auto type : vecTypes)
            distNode.Signatures.push_back({{Input("a", type, 0.0f), Input("b", type, 0.0f)}, {{"result", Type::Float, {}}}});
        Add(registry, std::move(distNode));

        MaterialNodeDefinition reflectNode; reflectNode.Type = "Reflect";
        for (auto type : {Type::Float2, Type::Float3})
            reflectNode.Signatures.push_back({{Input("incident", type, 0.0f), Input("normal", type, 0.0f)}, {{"result", type, {}}}});
        Add(registry, std::move(reflectNode));

        MaterialNodeDefinition refractNode; refractNode.Type = "Refract";
        refractNode.Signatures.push_back({{Input("incident", Type::Float3, 0.0f), Input("normal", Type::Float3, 0.0f), Input("ior", Type::Float, 1.5f)}, {{"result", Type::Float3, {}}}});
        Add(registry, std::move(refractNode));

        MaterialNodeDefinition transformVec; transformVec.Type = "TransformVector";
        auto fromSp = StringProperty("fromSpace", {"Object", "World", "Tangent"});
        fromSp.Required = false; fromSp.Default = std::string("Object");
        auto toSp = StringProperty("toSpace", {"Object", "World", "Tangent"});
        toSp.Required = false; toSp.Default = std::string("World");
        transformVec.Properties = {std::move(fromSp), std::move(toSp)};
        transformVec.Signatures.push_back({{Input("vector", Type::Float3, 0.0f)}, {{"result", Type::Float3, {}}}});
        Add(registry, std::move(transformVec));

        // Control Flow & Screen Dither
        MaterialNodeDefinition branchNode; branchNode.Type = "Branch";
        for (auto type : types)
            branchNode.Signatures.push_back({{Input("condition", Type::Float, 0.0f), Input("true", type, 1.0f), Input("false", type, 0.0f)}, {{"result", type, {}}}});
        branchNode.Signatures.push_back({{Input("condition", Type::Float, 0.0f), Input("true", Type::MaterialAttributes, 0.0f), Input("false", Type::MaterialAttributes, 0.0f)}, {{"result", Type::MaterialAttributes, {}}}});
        Add(registry, std::move(branchNode));

        MaterialNodeDefinition staticSwitch; staticSwitch.Type = "StaticSwitch";
        auto switchName = StringProperty("name"); switchName.Required = true; switchName.DiagnosticCode = "MG_PROPERTY";
        staticSwitch.Properties = {std::move(switchName), BoolProperty("defaultValue", false)};
        for (auto type : types)
            staticSwitch.Signatures.push_back({{Input("true", type, 1.0f), Input("false", type, 0.0f)}, {{"result", type, {}}}});
        staticSwitch.Signatures.push_back({{Input("true", Type::MaterialAttributes, 0.0f), Input("false", Type::MaterialAttributes, 0.0f)}, {{"result", Type::MaterialAttributes, {}}}});
        Add(registry, std::move(staticSwitch));

        MaterialNodeDefinition ditherTAA; ditherTAA.Type = "DitherTemporalAA";
        ditherTAA.Signatures.push_back({{Input("alpha", Type::Float, 1.0f), Input("offset", Type::Float, 0.0f)}, {{"result", Type::Float, {}}}});
        Add(registry, std::move(ditherTAA));

        MaterialNodeDefinition fnInput; fnInput.Type = "FunctionInput";
        auto fnInName = StringProperty("name"); fnInName.Required = true; fnInName.DiagnosticCode = "MG_PROPERTY";
        MaterialNodePropertyDefinition fnInDefault;
        fnInDefault.Name = "defaultValue";
        fnInDefault.Kind = MaterialPropertyKind::Number;
        fnInDefault.AllowAnyNumberType = true;
        fnInDefault.Required = false;
        fnInput.Properties = {std::move(fnInName), std::move(fnInDefault)};
        for (auto type : types)
            fnInput.Signatures.push_back({{}, {{"value", type, {}}}});
        Add(registry, std::move(fnInput));

        MaterialNodeDefinition fnOutput; fnOutput.Type = "FunctionOutput";
        auto fnOutName = StringProperty("name"); fnOutName.Required = true; fnOutName.DiagnosticCode = "MG_PROPERTY";
        fnOutput.Properties = {std::move(fnOutName)};
        for (auto type : types)
            fnOutput.Signatures.push_back({{Input("value", type, 0.0f)}, {}});
        Add(registry, std::move(fnOutput));

        MaterialNodeDefinition fnCall; fnCall.Type = "MaterialFunctionCall";
        auto fnCallPath = StringProperty("functionPath"); fnCallPath.Required = true; fnCallPath.DiagnosticCode = "MG_FUNCTION_MISSING";
        fnCall.Properties = {std::move(fnCallPath)};
        fnCall.Signatures = { { {}, {} } };
        Add(registry, std::move(fnCall));

        MaterialNodeDefinition layerBlend; layerBlend.Type = "MaterialLayerBlend";
        auto normDefA = Input("normalA", Type::Float3, 0.0f); normDefA.Default->Components = {0.0f, 0.0f, 1.0f};
        auto normDefB = Input("normalB", Type::Float3, 0.0f); normDefB.Default->Components = {0.0f, 0.0f, 1.0f};
        layerBlend.Signatures = {{
            {
                Input("baseColorA", Type::Float3, 0.5f),
                std::move(normDefA),
                Input("roughnessA", Type::Float, 0.5f),
                Input("metallicA", Type::Float, 0.0f),
                Input("baseColorB", Type::Float3, 0.5f),
                std::move(normDefB),
                Input("roughnessB", Type::Float, 0.5f),
                Input("metallicB", Type::Float, 0.0f),
                Input("alpha", Type::Float, 0.5f)
            },
            {
                {"baseColor", Type::Float3, {}},
                {"normal", Type::Float3, {}},
                {"roughness", Type::Float, {}},
                {"metallic", Type::Float, {}}
            }
        }};
        Add(registry, std::move(layerBlend));
    }

    void RegisterChannels(MaterialNodeRegistry& registry) {
        MaterialNodeDefinition split; split.Type = "Split";
        split.Signatures = {
            {{Input("in", Type::Float2, 0.0f)}, {{"r", Type::Float, {}}, {"g", Type::Float, {}}}},
            {{Input("in", Type::Float3, 0.0f)}, {{"r", Type::Float, {}}, {"g", Type::Float, {}}, {"b", Type::Float, {}}}},
            {{Input("in", Type::Float4, 0.0f)}, {{"r", Type::Float, {}}, {"g", Type::Float, {}}, {"b", Type::Float, {}}, {"a", Type::Float, {}}}}
        };
        Add(registry, std::move(split));

        MaterialNodeDefinition combine; combine.Type = "Combine";
        combine.Signatures = {
            {{Input("r", Type::Float, 0.0f), Input("g", Type::Float, 0.0f), Input("b", Type::Float, 0.0f), Input("a", Type::Float, 0.0f)},
             {{"rgba", Type::Float4, {}}, {"rgb", Type::Float3, {}}, {"rg", Type::Float2, {}}}}
        };
        Add(registry, std::move(combine));

        MaterialNodeDefinition swizzle; swizzle.Type = "Swizzle";
        auto maskProp = StringProperty("mask"); maskProp.Required = false; maskProp.Default = std::string("xyz");
        swizzle.Properties = {std::move(maskProp)};
        const std::vector<Type> swizzleTypes{Type::Float, Type::Float2, Type::Float3, Type::Float4};
        for (auto inT : swizzleTypes) {
            for (auto outT : swizzleTypes) {
                swizzle.Signatures.push_back({{Input("in", inT, 0.0f)}, {{"out", outT, {}}}});
            }
        }
        Add(registry, std::move(swizzle));
    }

    void RegisterTexture(MaterialNodeRegistry& registry) {
        MaterialNodeDefinition texture; texture.Type = "SampleTexture2D"; texture.Revision = 2;
        auto path = StringProperty("texturePath"); path.AssetPath = true; path.DiagnosticCode = "MG_RESOURCE_PATH";
        auto space = StringProperty("colorSpace", {"sRGB", "Linear"}); space.DiagnosticCode = "MG_RESOURCE";
        auto sampler = StringProperty("sampler", {"LinearRepeat", "LinearClamp", "PointRepeat", "PointClamp"}); sampler.DiagnosticCode = "MG_RESOURCE";
        auto fallback = StringProperty("fallback", {"Error", "White", "FlatNormal", "Magenta"});
        fallback.Required = false; fallback.Default = std::string("Error"); fallback.DiagnosticCode = "MG_RESOURCE";
        texture.Properties = {std::move(path), std::move(space), std::move(sampler), std::move(fallback)};
        texture.Signatures = {{{Input("uv", Type::Float2, 0)}, {{"rgba", Type::Float4, {}}, {"rgb", Type::Float3, {}}, {"a", Type::Float, {}}}}};
        Add(registry, std::move(texture));

        MaterialNodeDefinition textureLod; textureLod.Type = "SampleTexture2DLOD"; textureLod.Revision = 1;
        auto lodParamName = StringProperty("parameterName"); lodParamName.Required = false; lodParamName.Default = std::string("");
        auto pathLod = StringProperty("texturePath"); pathLod.AssetPath = true; pathLod.DiagnosticCode = "MG_RESOURCE_PATH";
        auto spaceLod = StringProperty("colorSpace", {"sRGB", "Linear"}); spaceLod.DiagnosticCode = "MG_RESOURCE";
        auto samplerLod = StringProperty("sampler", {"LinearRepeat", "LinearClamp", "PointRepeat", "PointClamp"}); samplerLod.DiagnosticCode = "MG_RESOURCE";
        auto fallbackLod = StringProperty("fallback", {"Error", "White", "FlatNormal", "Magenta"});
        fallbackLod.Required = false; fallbackLod.Default = std::string("Error"); fallbackLod.DiagnosticCode = "MG_RESOURCE";
        textureLod.Properties = {std::move(lodParamName), std::move(pathLod), std::move(spaceLod), std::move(samplerLod), std::move(fallbackLod)};
        textureLod.Signatures = {{{Input("uv", Type::Float2, 0.0f), Input("lod", Type::Float, 0.0f)}, {{"rgba", Type::Float4, {}}, {"rgb", Type::Float3, {}}, {"a", Type::Float, {}}}}};
        Add(registry, std::move(textureLod));

        MaterialNodeDefinition texParam; texParam.Type = "TextureParameter2D"; texParam.Revision = 1;
        auto paramNameProp = StringProperty("parameterName"); paramNameProp.Required = true; paramNameProp.DiagnosticCode = "MG_PARAMETER";
        auto pathParam = StringProperty("texturePath"); pathParam.AssetPath = true; pathParam.DiagnosticCode = "MG_RESOURCE_PATH";
        auto spaceParam = StringProperty("colorSpace", {"sRGB", "Linear"}); spaceParam.DiagnosticCode = "MG_RESOURCE";
        auto samplerParam = StringProperty("sampler", {"LinearRepeat", "LinearClamp", "PointRepeat", "PointClamp"}); samplerParam.DiagnosticCode = "MG_RESOURCE";
        auto fallbackParam = StringProperty("fallback", {"Error", "White", "FlatNormal", "Magenta"});
        fallbackParam.Required = false; fallbackParam.Default = std::string("Error"); fallbackParam.DiagnosticCode = "MG_RESOURCE";
        texParam.Properties = {std::move(paramNameProp), std::move(pathParam), std::move(spaceParam), std::move(samplerParam), std::move(fallbackParam)};
        texParam.Signatures = {{{Input("uv", Type::Float2, 0)}, {{"rgba", Type::Float4, {}}, {"rgb", Type::Float3, {}}, {"a", Type::Float, {}}}}};
        Add(registry, std::move(texParam));

        MaterialNodeDefinition triplanar; triplanar.Type = "TriplanarSample"; triplanar.Revision = 1;
        auto triParamName = StringProperty("parameterName"); triParamName.Required = false; triParamName.Default = std::string("");
        auto triPath = StringProperty("texturePath"); triPath.AssetPath = true; triPath.DiagnosticCode = "MG_RESOURCE_PATH";
        auto triSpace = StringProperty("colorSpace", {"sRGB", "Linear"}); triSpace.DiagnosticCode = "MG_RESOURCE";
        auto triSampler = StringProperty("sampler", {"LinearRepeat", "LinearClamp", "PointRepeat", "PointClamp"}); triSampler.DiagnosticCode = "MG_RESOURCE";
        auto triFallback = StringProperty("fallback", {"Error", "White", "FlatNormal", "Magenta"});
        triFallback.Required = false; triFallback.Default = std::string("Error"); triFallback.DiagnosticCode = "MG_RESOURCE";
        triplanar.Properties = {
            std::move(triParamName), std::move(triPath), std::move(triSpace), std::move(triSampler),
            std::move(triFallback), BoolProperty("isNormalMap", false), BoolProperty("useWorldContext", true)
        };
        triplanar.Signatures = {{{
            Input("position", Type::Float3, 0.0f),
            Input("normal", Type::Float3, 0.0f),
            Input("tiling", Type::Float, 1.0f),
            Input("blendSharpness", Type::Float, 4.0f)
        }, {{"rgba", Type::Float4, {}}, {"rgb", Type::Float3, {}}, {"normalWS", Type::Float3, {}}}}};
        Add(registry, std::move(triplanar));

        MaterialNodeDefinition pom; pom.Type = "ParallaxOcclusionMapping"; pom.Revision = 1;
        auto pomParamName = StringProperty("parameterName"); pomParamName.Required = false; pomParamName.Default = std::string("");
        auto pomPath = StringProperty("texturePath"); pomPath.AssetPath = true; pomPath.DiagnosticCode = "MG_RESOURCE_PATH";
        auto pomSpace = StringProperty("colorSpace", {"Linear", "sRGB"}); pomSpace.Required = false; pomSpace.Default = std::string("Linear"); pomSpace.DiagnosticCode = "MG_RESOURCE";
        auto pomSampler = StringProperty("sampler", {"LinearRepeat", "LinearClamp", "PointRepeat", "PointClamp"}); pomSampler.Required = false; pomSampler.Default = std::string("LinearRepeat"); pomSampler.DiagnosticCode = "MG_RESOURCE";
        auto pomFallback = StringProperty("fallback", {"Error", "White", "FlatNormal", "Magenta"});
        pomFallback.Required = false; pomFallback.Default = std::string("White"); pomFallback.DiagnosticCode = "MG_RESOURCE";
        pom.Properties = {std::move(pomParamName), std::move(pomPath), std::move(pomSpace), std::move(pomSampler), std::move(pomFallback)};
        pom.Signatures = {
            {{
                Input("uv", Type::Float2, 0.0f),
                Input("heightScale", Type::Float, 0.05f),
                Input("minSteps", Type::Float, 4.0f),
                Input("maxSteps", Type::Float, 16.0f),
                Input("referencePlane", Type::Float, 0.5f),
                Input("selfShadowStrength", Type::Float, 0.65f)
            }, {{"uv", Type::Float2, {}}, {"parallaxDepth", Type::Float, {}}, {"shadowFactor", Type::Float, {}}, {"worldDepthOffset", Type::Float, {}}}},
            {{
                Input("uv", Type::Float2, 0.0f),
                Input("heightScale", Type::Float, 0.05f),
                Input("minSteps", Type::Float, 4.0f),
                Input("maxSteps", Type::Float, 16.0f),
                Input("referencePlane", Type::Float, 0.5f),
                Input("selfShadowStrength", Type::Float, 0.65f)
            }, {{"uv", Type::Float2, {}}, {"parallaxDepth", Type::Float, {}}, {"shadowFactor", Type::Float, {}}}},
            {{
                Input("uv", Type::Float2, 0.0f),
                Input("heightScale", Type::Float, 0.05f),
                Input("minSteps", Type::Float, 4.0f),
                Input("maxSteps", Type::Float, 16.0f),
                Input("referencePlane", Type::Float, 0.5f)
            }, {{"uv", Type::Float2, {}}, {"parallaxDepth", Type::Float, {}}, {"shadowFactor", Type::Float, {}}}},
            {{
                Input("uv", Type::Float2, 0.0f),
                Input("heightScale", Type::Float, 0.05f),
                Input("minSteps", Type::Float, 4.0f),
                Input("maxSteps", Type::Float, 16.0f),
                Input("referencePlane", Type::Float, 0.5f)
            }, {{"uv", Type::Float2, {}}, {"parallaxDepth", Type::Float, {}}}}
        };
        Add(registry, std::move(pom));

        MaterialNodeDefinition rotateUV; rotateUV.Type = "RotateUV";
        rotateUV.Signatures = {{
            {Input("uv", Type::Float2, 0.0f), Input("center", Type::Float2, 0.5f), Input("angle", Type::Float, 0.0f)},
            {{"uv", Type::Float2, {}}}
        }};
        Add(registry, std::move(rotateUV));

        MaterialNodeDefinition panner; panner.Type = "Panner";
        panner.Properties = {BoolProperty("useEngineTime", true)};
        panner.Signatures = {{
            {Input("uv", Type::Float2, 0.0f), Input("speed", Type::Float2, 0.0f), Input("time", Type::Float, 0.0f)},
            {{"uv", Type::Float2, {}}}
        }};
        Add(registry, std::move(panner));

        MaterialNodeDefinition simplex; simplex.Type = "SimplexNoise";
        simplex.Signatures = {
            {{Input("position", Type::Float2, 0.0f), Input("scale", Type::Float, 1.0f)}, {{"value", Type::Float, {}}}},
            {{Input("position", Type::Float3, 0.0f), Input("scale", Type::Float, 1.0f)}, {{"value", Type::Float, {}}}}
        };
        Add(registry, std::move(simplex));

        MaterialNodeDefinition voronoi; voronoi.Type = "VoronoiNoise";
        voronoi.Signatures = {
            {{Input("position", Type::Float2, 0.0f), Input("scale", Type::Float, 1.0f), Input("jitter", Type::Float, 1.0f)}, {{"distance", Type::Float, {}}, {"cellId", Type::Float, {}}}},
            {{Input("position", Type::Float3, 0.0f), Input("scale", Type::Float, 1.0f), Input("jitter", Type::Float, 1.0f)}, {{"distance", Type::Float, {}}, {"cellId", Type::Float, {}}}}
        };
        Add(registry, std::move(voronoi));

        MaterialNodeDefinition fbm; fbm.Type = "FBM";
        fbm.Properties = {NumberProperty("octaves", 4.0f, false)};
        fbm.Signatures = {
            {{Input("position", Type::Float2, 0.0f), Input("scale", Type::Float, 1.0f), Input("lacunarity", Type::Float, 2.0f), Input("gain", Type::Float, 0.5f)}, {{"value", Type::Float, {}}}},
            {{Input("position", Type::Float3, 0.0f), Input("scale", Type::Float, 1.0f), Input("lacunarity", Type::Float, 2.0f), Input("gain", Type::Float, 0.5f)}, {{"value", Type::Float, {}}}}
        };
        Add(registry, std::move(fbm));
        MaterialNodeDefinition unpack; unpack.Type = "UnpackNormal";
        auto rgb = Input("rgb", Type::Float3, 0); rgb.Default->Components = {0.5f,0.5f,1};
        unpack.Signatures = {{{std::move(rgb)}, {{"normal",Type::Float3,{}}}}};
        Add(registry, std::move(unpack));

        MaterialNodeDefinition tilingAndOffset; tilingAndOffset.Type = "TilingAndOffset";
        tilingAndOffset.Signatures = {{
            {Input("uv", Type::Float2, 0.0f), Input("tiling", Type::Float2, 1.0f), Input("offset", Type::Float2, 0.0f)},
            {{"uv", Type::Float2, {}}}
        }};
        Add(registry, std::move(tilingAndOffset));

        MaterialNodeDefinition blendNormal; blendNormal.Type = "BlendNormal";
        auto baseNormal = Input("base", Type::Float3, 0.0f); baseNormal.Default->Components = {0.0f, 0.0f, 1.0f};
        auto detailNormal = Input("detail", Type::Float3, 0.0f); detailNormal.Default->Components = {0.0f, 0.0f, 1.0f};
        blendNormal.Signatures = {{
            {std::move(baseNormal), std::move(detailNormal), Input("strength", Type::Float, 1.0f)},
            {{"normal", Type::Float3, {}}}
        }};
        Add(registry, std::move(blendNormal));

        MaterialNodeDefinition fresnel; fresnel.Type = "Fresnel";
        auto fresnelNormal = Input("normal", Type::Float3, 0.0f); fresnelNormal.Default->Components = {0.0f, 0.0f, 1.0f};
        fresnel.Signatures = {{
            {std::move(fresnelNormal), Input("power", Type::Float, 5.0f)},
            {{"result", Type::Float, {}}}
        }};
        Add(registry, std::move(fresnel));

        MaterialNodeDefinition terrainSplat; terrainSplat.Type = "TerrainSplatBlend"; terrainSplat.Revision = 1;
        auto makeTerrainSplatInputs = []() {
            return std::vector<MaterialNodePinDefinition>{
                Input("uv", Type::Float2, 0.0f),
                Input("chunkSlice", Type::Float, 0.0f),
                Input("layerCount", Type::Float, 4.0f),
                Input("tilingScale", Type::Float, 0.25f),
                Input("farTilingScale", Type::Float, 0.05f),
                Input("farBlendStart", Type::Float, 40.0f),
                Input("farBlendEnd", Type::Float, 140.0f),
                Input("heightContrast", Type::Float, 0.25f),
                Input("triplanarThreshold", Type::Float, 0.55f)
            };
        };
        terrainSplat.Signatures = {
            {
                makeTerrainSplatInputs(),
                {
                    {"baseColor", Type::Float3, {}},
                    {"normal", Type::Float3, {}},
                    {"roughness", Type::Float, {}},
                    {"metallic", Type::Float, {}},
                    {"ao", Type::Float, {}},
                    {"height", Type::Float, {}}
                }
            },
            {
                makeTerrainSplatInputs(),
                {
                    {"baseColor", Type::Float3, {}},
                    {"normal", Type::Float3, {}},
                    {"roughness", Type::Float, {}},
                    {"metallic", Type::Float, {}},
                    {"ao", Type::Float, {}}
                }
            }
        };
        Add(registry, std::move(terrainSplat));

        MaterialNodeDefinition terrainVirtualSplat; terrainVirtualSplat.Type = "TerrainVirtualSplatBlend"; terrainVirtualSplat.Revision = 1;
        auto makeTerrainVirtualInputs = []() {
            auto tvIndirSize = Input("indirectionSize", Type::Float2, 0.0f); tvIndirSize.Default->Components = {64.0f, 64.0f};
            auto tvAtlasParams = Input("atlasParams", Type::Float4, 0.0f); tvAtlasParams.Default->Components = {16.0f, 16.0f, 32.0f, 1.0f};
            auto tvTile0 = Input("layerTiling0", Type::Float4, 0.25f);
            auto tvTile1 = Input("layerTiling1", Type::Float4, 0.25f);
            auto tvRgh0 = Input("layerRoughness0", Type::Float4, 1.0f);
            auto tvRgh1 = Input("layerRoughness1", Type::Float4, 1.0f);
            auto tvMet0 = Input("layerMetallic0", Type::Float4, 0.0f);
            auto tvMet1 = Input("layerMetallic1", Type::Float4, 0.0f);
            return std::vector<MaterialNodePinDefinition>{
                Input("uv", Type::Float2, 0.0f),
                Input("tileCoord", Type::Float2, 0.0f),
                std::move(tvIndirSize),
                std::move(tvAtlasParams),
                Input("layerCount", Type::Float, 4.0f),
                std::move(tvTile0),
                std::move(tvTile1),
                std::move(tvRgh0),
                std::move(tvRgh1),
                std::move(tvMet0),
                std::move(tvMet1),
                Input("farTilingScale", Type::Float, 0.05f),
                Input("farBlendStart", Type::Float, 40.0f),
                Input("farBlendEnd", Type::Float, 140.0f),
                Input("heightContrast", Type::Float, 0.25f),
                Input("triplanarThreshold", Type::Float, 0.55f),
                Input("worldOriginXZ", Type::Float2, 0.0f)
            };
        };
        terrainVirtualSplat.Signatures = {
            {
                makeTerrainVirtualInputs(),
                {
                    {"baseColor", Type::Float3, {}},
                    {"normal", Type::Float3, {}},
                    {"roughness", Type::Float, {}},
                    {"metallic", Type::Float, {}},
                    {"ao", Type::Float, {}},
                    {"groundTint", Type::Float3, {}},
                    {"height", Type::Float, {}}
                }
            },
            {
                makeTerrainVirtualInputs(),
                {
                    {"baseColor", Type::Float3, {}},
                    {"normal", Type::Float3, {}},
                    {"roughness", Type::Float, {}},
                    {"metallic", Type::Float, {}},
                    {"ao", Type::Float, {}},
                    {"groundTint", Type::Float3, {}}
                }
            }
        };
        Add(registry, std::move(terrainVirtualSplat));

        MaterialNodeDefinition waterRibbon; waterRibbon.Type = "WaterRibbonSurface"; waterRibbon.Revision = 1;
        auto shallowIn = Input("shallowColor", Type::Float3, 0.0f); shallowIn.Default->Components = {0.12f, 0.58f, 0.62f};
        auto deepIn = Input("deepColor", Type::Float3, 0.0f); deepIn.Default->Components = {0.02f, 0.14f, 0.28f};
        waterRibbon.Signatures = {{
            {
                Input("uv", Type::Float2, 0.0f),
                Input("flowSpeed", Type::Float, 1.2f),
                Input("depth", Type::Float, 1.5f),
                std::move(shallowIn),
                std::move(deepIn),
                Input("absorption", Type::Float, 0.85f),
                Input("foamThreshold", Type::Float, 0.35f),
                Input("rippleStrength", Type::Float, 0.35f)
            },
            {
                {"baseColor", Type::Float3, {}},
                {"normal", Type::Float3, {}},
                {"roughness", Type::Float, {}},
                {"opacity", Type::Float, {}},
                {"foamMask", Type::Float, {}}
            }
        }};
        Add(registry, std::move(waterRibbon));

        MaterialNodeDefinition foliageWind; foliageWind.Type = "FoliageWindBend"; foliageWind.Revision = 1;
        auto folBaseIn = Input("baseColor", Type::Float3, 0.0f); folBaseIn.Default->Components = {0.22f, 0.44f, 0.16f};
        auto folGroundIn = Input("groundColorTint", Type::Float3, 0.0f); folGroundIn.Default->Components = {0.35f, 0.30f, 0.18f};
        auto folWeightsIn = Input("vertexWeights", Type::Float3, 0.0f); folWeightsIn.Default->Components = {0.25f, 0.50f, 0.80f};
        auto folBendDirIn = Input("grassBendDir", Type::Float3, 0.0f); folBendDirIn.Default->Components = {0.0f, 0.0f, 0.0f};
        auto folSubTintIn = Input("subsurfaceTint", Type::Float3, 0.0f); folSubTintIn.Default->Components = {0.45f, 0.72f, 0.18f};
        foliageWind.Signatures = {{
            {
                std::move(folBaseIn),
                std::move(folGroundIn),
                Input("rootTintBlend", Type::Float, 0.35f),
                std::move(folWeightsIn),
                Input("windStrength", Type::Float, 1.0f),
                Input("windFrequency", Type::Float, 1.5f),
                Input("grassMode", Type::Float, 0.0f),
                std::move(folBendDirIn),
                std::move(folSubTintIn),
                Input("backlightStrength", Type::Float, 0.6f)
            },
            {
                {"worldPositionOffset", Type::Float3, {}},
                {"baseColor", Type::Float3, {}},
                {"subsurfaceColor", Type::Float3, {}},
                {"bendMask", Type::Float, {}}
            }
        }};
        Add(registry, std::move(foliageWind));
    }

    void RegisterParticle(MaterialNodeRegistry& registry) {
        {
            MaterialNodeDefinition n; n.Type = "ParticleColor";
            n.Signatures = {{{}, {{"rgba", Type::Float4, {}}, {"rgb", Type::Float3, {}}, {"a", Type::Float, {}}}}};
            Add(registry, std::move(n));
        }
        {
            MaterialNodeDefinition n; n.Type = "ParticleAge";
            n.Signatures = {{{}, {{"age", Type::Float2, {}}, {"normalized", Type::Float, {}}, {"seconds", Type::Float, {}}}}};
            Add(registry, std::move(n));
        }
        {
            MaterialNodeDefinition n; n.Type = "ParticleVelocity";
            n.Signatures = {{{}, {{"velocity", Type::Float4, {}}, {"xyz", Type::Float3, {}}, {"speed", Type::Float, {}}}}};
            Add(registry, std::move(n));
        }
        {
            MaterialNodeDefinition n; n.Type = "ParticleRandom";
            n.Signatures = {{{}, {{"random", Type::Float4, {}}}}};
            Add(registry, std::move(n));
        }
        {
            MaterialNodeDefinition n; n.Type = "ParticleCustomData";
            n.Signatures = {{{}, {{"data", Type::Float4, {}}}}};
            Add(registry, std::move(n));
        }
        {
            MaterialNodeDefinition n; n.Type = "FlipbookUV";
            n.Signatures = {{{}, {{"uv0", Type::Float2, {}}, {"uv1", Type::Float2, {}}, {"blend", Type::Float, {}}}}};
            Add(registry, std::move(n));
        }
        {
            MaterialNodeDefinition n; n.Type = "SoftParticleFade";
            n.Signatures = {{{Input("depthDistance", Type::Float, 0.5f)}, {{"fade", Type::Float, {}}}}};
            Add(registry, std::move(n));
        }
        {
            MaterialNodeDefinition n; n.Type = "CameraDistanceFade";
            n.Signatures = {{
                {Input("nearStart", Type::Float, 0.2f), Input("nearEnd", Type::Float, 1.0f),
                 Input("farStart", Type::Float, 100.0f), Input("farEnd", Type::Float, 200.0f)},
                {{"fade", Type::Float, {}}}
            }};
            Add(registry, std::move(n));
        }
    }

    void RegisterSurface(MaterialNodeRegistry& registry) {
        MaterialNodeDefinition surface; surface.Type = "PBRMasterOutput"; surface.Role = MaterialNodeRole::SurfaceOutput;
        auto makeCoreInputs = []() {
            auto normal = Input("Normal", Type::Float3, 0); normal.Default->Components = {0,0,1};
            return std::vector<MaterialNodePinDefinition>{
                Input("BaseColor", Type::Float3, 1),
                Input("Metallic", Type::Float, 0),
                Input("Roughness", Type::Float, 0.5f),
                std::move(normal),
                Input("Emission", Type::Float3, 0),
                Input("AO", Type::Float, 1)
            };
        };
        auto appendCoatAniso = [](std::vector<MaterialNodePinDefinition>& pins) {
            pins.push_back(Input("Clearcoat", Type::Float, 0.0f));
            pins.push_back(Input("ClearcoatRoughness", Type::Float, 0.04f));
            pins.push_back(Input("Anisotropy", Type::Float, 0.0f));
            pins.push_back(Input("AnisotropyRotation", Type::Float, 0.0f));
        };
        auto appendSheenSSSOptical = [](std::vector<MaterialNodePinDefinition>& pins) {
            pins.push_back(Input("SheenColor", Type::Float3, 0));
            pins.push_back(Input("SheenRoughness", Type::Float, -1.0f));
            pins.push_back(Input("SubsurfaceColor", Type::Float3, 0));
            pins.push_back(Input("SubsurfaceRadius", Type::Float, 0.0f));
            pins.push_back(Input("AbsorptionColor", Type::Float3, 0));
            pins.push_back(Input("IOR", Type::Float, 1.5f));
            pins.push_back(Input("Dispersion", Type::Float, 0.0f));
        };

        auto appendOpticalTranslucent = [](std::vector<MaterialNodePinDefinition>& pins) {
            pins.push_back(Input("Opacity", Type::Float, 1.0f));
            pins.push_back(Input("RefractionStrength", Type::Float, 0.0f));
            pins.push_back(Input("Thickness", Type::Float, 0.1f));
            auto tint = Input("RefractionTint", Type::Float3, 1.0f); tint.Default->Components = {1.0f, 1.0f, 1.0f};
            pins.push_back(std::move(tint));
        };

        auto sigCore = makeCoreInputs();
        auto sigCoreCutout = makeCoreInputs();
        sigCoreCutout.push_back(Input("Opacity", Type::Float, 1.0f));
        auto sigSheenOptical = makeCoreInputs();
        appendSheenSSSOptical(sigSheenOptical);
        auto sigCoatAniso = makeCoreInputs();
        appendCoatAniso(sigCoatAniso);
        auto sigExtended = makeCoreInputs();
        appendCoatAniso(sigExtended);
        appendSheenSSSOptical(sigExtended);
        auto sigOpticalRefraction = makeCoreInputs();
        appendCoatAniso(sigOpticalRefraction);
        appendSheenSSSOptical(sigOpticalRefraction);
        appendOpticalTranslucent(sigOpticalRefraction);

        auto withWPO = [](std::vector<MaterialNodePinDefinition> pins) {
            pins.push_back(Input("WorldPositionOffset", Type::Float3, 0.0f));
            return pins;
        };
        auto withDisplacement = [](std::vector<MaterialNodePinDefinition> pins) {
            pins.push_back(Input("Displacement", Type::Float, 0.0f));
            pins.push_back(Input("DisplacementMagnitude", Type::Float, 0.0f));
            pins.push_back(Input("DisplacementCenter", Type::Float, 0.5f));
            return pins;
        };
        auto withPDO = [](std::vector<MaterialNodePinDefinition> pins) {
            pins.push_back(Input("PixelDepthOffset", Type::Float, 0.0f));
            return pins;
        };

        auto sigCoreWPO = withWPO(sigCore);
        auto sigCoreCutoutWPO = withWPO(sigCoreCutout);
        auto sigSheenOpticalWPO = withWPO(sigSheenOptical);
        auto sigCoatAnisoWPO = withWPO(sigCoatAniso);
        auto sigExtendedWPO = withWPO(sigExtended);
        auto sigOpticalRefractionWPO = withWPO(sigOpticalRefraction);

        auto sigCoreDisplacement = withDisplacement(sigCore);
        auto sigCoreCutoutDisplacement = withDisplacement(sigCoreCutout);
        auto sigCoreWPODisplacement = withDisplacement(sigCoreWPO);
        auto sigCoreCutoutWPODisplacement = withDisplacement(sigCoreCutoutWPO);
        auto sigExtendedWPODisplacement = withDisplacement(sigExtendedWPO);
        auto sigOpticalRefractionWPODisplacement = withDisplacement(sigOpticalRefractionWPO);

        auto sigCorePDO = withPDO(sigCore);
        auto sigCoreCutoutPDO = withPDO(sigCoreCutout);
        auto sigSheenOpticalPDO = withPDO(sigSheenOptical);
        auto sigCoatAnisoPDO = withPDO(sigCoatAniso);
        auto sigExtendedPDO = withPDO(sigExtended);
        auto sigCoreWPOPDO = withPDO(sigCoreWPO);
        auto sigCoreCutoutWPOPDO = withPDO(sigCoreCutoutWPO);
        auto sigExtendedWPOPDO = withPDO(sigExtendedWPO);
        auto sigCoreDisplacementPDO = withPDO(sigCoreDisplacement);
        auto sigCoreCutoutDisplacementPDO = withPDO(sigCoreCutoutDisplacement);
        auto sigCoreWPODisplacementPDO = withPDO(sigCoreWPODisplacement);
        auto sigExtendedWPODisplacementPDO = withPDO(sigExtendedWPODisplacement);
        auto sigOpticalRefractionWPODisplacementPDO = withPDO(sigOpticalRefractionWPODisplacement);
        auto sigSheenOpticalCutoutWPO = withWPO(sigSheenOptical);
        sigSheenOpticalCutoutWPO.push_back(Input("Opacity", Type::Float, 1.0f));
        // Append variants so persisted signature indices retain their meaning.
        auto withFidelity = [](auto pins) {
            pins.push_back(Input("Specular", Type::Float, 0.5f));
            pins.push_back(Input("MicroShadowStrength", Type::Float, 0.0f));
            pins.push_back(Input("SpecularAAStrength", Type::Float, 0.25f));
            return pins;
        };
        auto standard = withFidelity(sigCoreCutoutDisplacementPDO);
        auto extended = withFidelity(sigExtendedWPODisplacementPDO);
        auto foliage = sigSheenOpticalCutoutWPO;
        foliage.push_back(Input("TwoSidedFoliage", Type::Float, 0.0f));
        std::vector<MaterialNodePinDefinition> sigMaterialAttributes{
            Input("MaterialAttributes", Type::MaterialAttributes, 0.0f)
        };

        surface.Signatures = {
            {std::move(sigCore), {}},
            {std::move(sigSheenOptical), {}},
            {std::move(sigCoatAniso), {}},
            {std::move(sigExtended), {}},
            {std::move(sigOpticalRefraction), {}},
            {std::move(sigCoreWPO), {}},
            {std::move(sigSheenOpticalWPO), {}},
            {std::move(sigCoatAnisoWPO), {}},
            {std::move(sigExtendedWPO), {}},
            {std::move(sigOpticalRefractionWPO), {}},
            {std::move(sigCoreCutout), {}},
            {std::move(sigCoreCutoutWPO), {}},
            {std::move(sigCoreDisplacement), {}},
            {std::move(sigCoreCutoutDisplacement), {}},
            {std::move(sigCoreWPODisplacement), {}},
            {std::move(sigCoreCutoutWPODisplacement), {}},
            {std::move(sigExtendedWPODisplacement), {}},
            {std::move(sigOpticalRefractionWPODisplacement), {}},
            {std::move(sigCorePDO), {}},
            {std::move(sigCoreCutoutPDO), {}},
            {std::move(sigSheenOpticalPDO), {}},
            {std::move(sigCoatAnisoPDO), {}},
            {std::move(sigExtendedPDO), {}},
            {std::move(sigCoreWPOPDO), {}},
            {std::move(sigCoreCutoutWPOPDO), {}},
            {std::move(sigExtendedWPOPDO), {}},
            {std::move(sigCoreDisplacementPDO), {}},
            {std::move(sigCoreWPODisplacementPDO), {}},
            {std::move(sigExtendedWPODisplacementPDO), {}},
            {std::move(sigOpticalRefractionWPODisplacementPDO), {}},
            {std::move(sigCoreCutoutDisplacementPDO), {}},
            {std::move(sigSheenOpticalCutoutWPO), {}},
            {std::move(sigMaterialAttributes), {}},
            {std::move(standard), {}},
            {std::move(extended), {}},
            {std::move(foliage), {}}
        };
        Add(registry, std::move(surface));
    }

    MaterialNodePinDefinition MakeAttrVec3(std::string name, float x, float y, float z) {
        auto pin = Input(std::move(name), Type::Float3, 0.0f);
        pin.Default->Components = {x, y, z};
        return pin;
    }

    std::vector<MaterialNodePinDefinition> CoreMaterialAttributePins() {
        return {
            MakeAttrVec3("BaseColor", 1.0f, 1.0f, 1.0f),
            Input("Metallic", Type::Float, 0.0f),
            Input("Roughness", Type::Float, 0.5f),
            MakeAttrVec3("Normal", 0.0f, 0.0f, 1.0f),
            MakeAttrVec3("Emission", 0.0f, 0.0f, 0.0f),
            Input("AO", Type::Float, 1.0f),
            Input("Opacity", Type::Float, 1.0f),
            MakeAttrVec3("WorldPositionOffset", 0.0f, 0.0f, 0.0f),
            Input("Displacement", Type::Float, 0.0f),
            Input("PixelDepthOffset", Type::Float, 0.0f)
        };
    }

    std::vector<MaterialNodePinDefinition> ExtendedMaterialAttributePins() {
        auto pins = CoreMaterialAttributePins();
        pins.push_back(Input("Specular", Type::Float, 0.5f));
        pins.push_back(Input("Clearcoat", Type::Float, 0.0f));
        pins.push_back(Input("ClearcoatRoughness", Type::Float, 0.04f));
        pins.push_back(MakeAttrVec3("SubsurfaceColor", 0.0f, 0.0f, 0.0f));
        pins.push_back(Input("SubsurfaceRadius", Type::Float, 0.0f));
        pins.push_back(Input("Anisotropy", Type::Float, 0.0f));
        pins.push_back(Input("AnisotropyRotation", Type::Float, 0.0f));
        pins.push_back(MakeAttrVec3("SheenColor", 0.0f, 0.0f, 0.0f));
        pins.push_back(Input("SheenRoughness", Type::Float, -1.0f));
        pins.push_back(MakeAttrVec3("AbsorptionColor", 0.0f, 0.0f, 0.0f));
        pins.push_back(Input("IOR", Type::Float, 1.5f));
        pins.push_back(Input("Dispersion", Type::Float, 0.0f));
        pins.push_back(Input("RefractionStrength", Type::Float, 0.0f));
        pins.push_back(Input("Thickness", Type::Float, 0.1f));
        pins.push_back(MakeAttrVec3("RefractionTint", 1.0f, 1.0f, 1.0f));
        pins.push_back(Input("MicroShadowStrength", Type::Float, 0.0f));
        pins.push_back(Input("DisplacementMagnitude", Type::Float, 0.0f));
        pins.push_back(Input("DisplacementCenter", Type::Float, 0.5f));
        return pins;
    }

    void RegisterMaterialAttributes(MaterialNodeRegistry& registry) {
        const auto corePins = CoreMaterialAttributePins();
        const auto extPins = ExtendedMaterialAttributePins();
        auto toOutputs = [](const std::vector<MaterialNodePinDefinition>& in) {
            std::vector<MaterialNodePinDefinition> out;
            out.reserve(in.size());
            for (const auto& p : in) out.push_back({p.Name, p.Type, {}});
            return out;
        };

        MaterialNodeDefinition makeAttr; makeAttr.Type = "MakeMaterialAttributes"; makeAttr.Revision = 1;
        makeAttr.Signatures = {
            {corePins, {{"attributes", Type::MaterialAttributes, {}}}},
            {extPins, {{"attributes", Type::MaterialAttributes, {}}}}
        };
        Add(registry, std::move(makeAttr));

        MaterialNodeDefinition breakAttr; breakAttr.Type = "BreakMaterialAttributes"; breakAttr.Revision = 1;
        breakAttr.Signatures = {
            {{Input("attributes", Type::MaterialAttributes, 0.0f)}, toOutputs(corePins)},
            {{Input("attributes", Type::MaterialAttributes, 0.0f)}, toOutputs(extPins)}
        };
        Add(registry, std::move(breakAttr));

        MaterialNodeDefinition setAttr; setAttr.Type = "SetMaterialAttributes"; setAttr.Revision = 1;
        auto attrProp = StringProperty("attribute", {
            "BaseColor", "Metallic", "Roughness", "Normal", "Emission", "AO",
            "Specular", "Opacity", "Clearcoat", "ClearcoatRoughness",
            "SubsurfaceColor", "SubsurfaceRadius", "Anisotropy", "AnisotropyRotation",
            "SheenColor", "SheenRoughness", "AbsorptionColor", "IOR", "Dispersion",
            "RefractionStrength", "Thickness", "RefractionTint", "MicroShadowStrength",
            "WorldPositionOffset", "Displacement", "DisplacementMagnitude", "DisplacementCenter",
            "PixelDepthOffset"
        });
        attrProp.Required = false;
        attrProp.Default = std::string("BaseColor");
        setAttr.Properties = {std::move(attrProp)};
        setAttr.Signatures = {
            {{Input("attributes", Type::MaterialAttributes, 0.0f), Input("value", Type::Float3, 0.0f)},
             {{"attributes", Type::MaterialAttributes, {}}}},
            {{Input("attributes", Type::MaterialAttributes, 0.0f), Input("value", Type::Float, 0.0f)},
             {{"attributes", Type::MaterialAttributes, {}}}}
        };
        Add(registry, std::move(setAttr));

        MaterialNodeDefinition blendAttr; blendAttr.Type = "BlendMaterialAttributes"; blendAttr.Revision = 1;
        auto modeProp = StringProperty("blendMode", {"Linear", "HeightLerp"});
        modeProp.Required = false;
        modeProp.Default = std::string("Linear");
        blendAttr.Properties = {std::move(modeProp), BoolProperty("blendNormalsRNM", false)};
        blendAttr.Signatures = {
            {{Input("a", Type::MaterialAttributes, 0.0f),
              Input("b", Type::MaterialAttributes, 0.0f),
              Input("alpha", Type::Float, 0.5f)},
             {{"result", Type::MaterialAttributes, {}}}},
            {{Input("a", Type::MaterialAttributes, 0.0f),
              Input("b", Type::MaterialAttributes, 0.0f),
              Input("alpha", Type::Float, 0.5f),
              Input("height", Type::Float, 0.5f),
              Input("contrast", Type::Float, 0.2f)},
             {{"result", Type::MaterialAttributes, {}}}}
        };
        Add(registry, std::move(blendAttr));

        // Studio documentation & graph organization nodes
        MaterialNodeDefinition commentBox; commentBox.Type = "CommentBox"; commentBox.Revision = 1;
        auto titleProp = StringProperty("title");
        titleProp.Required = false;
        titleProp.Default = std::string("Comment");
        MaterialNodePropertyDefinition sizeProp;
        sizeProp.Name = "size";
        sizeProp.Kind = MaterialPropertyKind::Number;
        sizeProp.NumberType = Type::Float2;
        sizeProp.Required = false;
        sizeProp.Default = MaterialValue{Type::Float2, {320.0f, 200.0f}};
        MaterialNodePropertyDefinition colorProp;
        colorProp.Name = "color";
        colorProp.Kind = MaterialPropertyKind::Number;
        colorProp.NumberType = Type::Float4;
        colorProp.Required = false;
        colorProp.Default = MaterialValue{Type::Float4, {0.22f, 0.30f, 0.42f, 0.25f}};
        commentBox.Properties = {std::move(titleProp), std::move(sizeProp), std::move(colorProp)};
        commentBox.Signatures = {{{}, {}}};
        Add(registry, std::move(commentBox));

        const std::vector<Type> rerouteTypes{Type::Float, Type::Float2, Type::Float3, Type::Float4, Type::MaterialAttributes};
        MaterialNodeDefinition rerouteDecl; rerouteDecl.Type = "NamedRerouteDeclaration"; rerouteDecl.Revision = 1;
        auto declNameProp = StringProperty("name");
        declNameProp.Required = false;
        declNameProp.Default = std::string("Reroute");
        declNameProp.DiagnosticCode = "MG_REROUTE";
        rerouteDecl.Properties = {std::move(declNameProp)};
        for (auto t : rerouteTypes) {
            rerouteDecl.Signatures.push_back({{Input("in", t, 0.0f)}, {{"out", t, {}}}});
        }
        Add(registry, std::move(rerouteDecl));

        MaterialNodeDefinition rerouteUsage; rerouteUsage.Type = "NamedRerouteUsage"; rerouteUsage.Revision = 1;
        auto usageNameProp = StringProperty("name");
        usageNameProp.Required = false;
        usageNameProp.Default = std::string("Reroute");
        usageNameProp.DiagnosticCode = "MG_REROUTE";
        rerouteUsage.Properties = {std::move(usageNameProp)};
        for (auto t : rerouteTypes) {
            rerouteUsage.Signatures.push_back({{}, {{"out", t, {}}}});
        }
        Add(registry, std::move(rerouteUsage));
    }
}

    const MaterialNodeRegistry& MaterialNodeRegistry::Builtins() {
        static const MaterialNodeRegistry registry = [] {
            MaterialNodeRegistry result;
            RegisterInputs(result); RegisterArithmetic(result); RegisterChannels(result); RegisterTexture(result); RegisterParticle(result); RegisterSurface(result); RegisterMaterialAttributes(result);
            return result;
        }();
        return registry;
    }
}
