#include <Kite/MaterialGraph.hpp>
#include "MaterialGraphInternal.hpp"
#include <stdexcept>

namespace Kite {
namespace {
    using Type = MaterialValueType;
    MaterialNodePinDefinition Input(std::string name, Type type, float value) {
        return {std::move(name), type, MaterialValue{type, std::vector<float>(MaterialGraphInternal::Width(type), value)}};
    }

    MaterialNodePropertyDefinition StringProperty(std::string name, std::vector<std::string> choices = {}) {
        MaterialNodePropertyDefinition property;
        property.Name = std::move(name); property.AllowedStrings = std::move(choices);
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

    void RegisterArithmetic(MaterialNodeRegistry& registry) {
        const std::vector<Type> types{Type::Float, Type::Float2, Type::Float3, Type::Float4};
        RegisterBinaryArithmetic(registry, "Multiply", 0.0f, 1.0f);
        RegisterBinaryArithmetic(registry, "Add", 0.0f, 0.0f);
        RegisterBinaryArithmetic(registry, "Subtract", 0.0f, 0.0f);

        MaterialNodeDefinition oneMinus; oneMinus.Type = "OneMinus";
        for (auto type : types)
            oneMinus.Signatures.push_back({{Input("x", type, 0.0f)}, {{"result", type, {}}}});
        Add(registry, std::move(oneMinus));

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

        MaterialNodeDefinition sinNode; sinNode.Type = "Sin";
        for (auto type : types)
            sinNode.Signatures.push_back({{Input("x", type, 0.0f)}, {{"result", type, {}}}});
        Add(registry, std::move(sinNode));

        MaterialNodeDefinition cosNode; cosNode.Type = "Cos";
        for (auto type : types)
            cosNode.Signatures.push_back({{Input("x", type, 0.0f)}, {{"result", type, {}}}});
        Add(registry, std::move(cosNode));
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
        auto pathLod = StringProperty("texturePath"); pathLod.AssetPath = true; pathLod.DiagnosticCode = "MG_RESOURCE_PATH";
        auto spaceLod = StringProperty("colorSpace", {"sRGB", "Linear"}); spaceLod.DiagnosticCode = "MG_RESOURCE";
        auto samplerLod = StringProperty("sampler", {"LinearRepeat", "LinearClamp", "PointRepeat", "PointClamp"}); samplerLod.DiagnosticCode = "MG_RESOURCE";
        auto fallbackLod = StringProperty("fallback", {"Error", "White", "FlatNormal", "Magenta"});
        fallbackLod.Required = false; fallbackLod.Default = std::string("Error"); fallbackLod.DiagnosticCode = "MG_RESOURCE";
        textureLod.Properties = {std::move(pathLod), std::move(spaceLod), std::move(samplerLod), std::move(fallbackLod)};
        textureLod.Signatures = {{{Input("uv", Type::Float2, 0.0f), Input("lod", Type::Float, 0.0f)}, {{"rgba", Type::Float4, {}}, {"rgb", Type::Float3, {}}, {"a", Type::Float, {}}}}};
        Add(registry, std::move(textureLod));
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
        terrainSplat.Signatures = {{
            {
                Input("uv", Type::Float2, 0.0f),
                Input("chunkSlice", Type::Float, 0.0f),
                Input("layerCount", Type::Float, 4.0f),
                Input("tilingScale", Type::Float, 0.25f),
                Input("farTilingScale", Type::Float, 0.05f),
                Input("farBlendStart", Type::Float, 40.0f),
                Input("farBlendEnd", Type::Float, 140.0f),
                Input("heightContrast", Type::Float, 0.25f),
                Input("triplanarThreshold", Type::Float, 0.55f)
            },
            {
                {"baseColor", Type::Float3, {}},
                {"normal", Type::Float3, {}},
                {"roughness", Type::Float, {}},
                {"metallic", Type::Float, {}},
                {"ao", Type::Float, {}}
            }
        }};
        Add(registry, std::move(terrainSplat));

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

        auto sigCoreWPO = withWPO(sigCore);
        auto sigSheenOpticalWPO = withWPO(sigSheenOptical);
        auto sigCoatAnisoWPO = withWPO(sigCoatAniso);
        auto sigExtendedWPO = withWPO(sigExtended);
        auto sigOpticalRefractionWPO = withWPO(sigOpticalRefraction);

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
            {std::move(sigOpticalRefractionWPO), {}}
        };
        Add(registry, std::move(surface));
    }
}

    const MaterialNodeRegistry& MaterialNodeRegistry::Builtins() {
        static const MaterialNodeRegistry registry = [] {
            MaterialNodeRegistry result;
            RegisterInputs(result); RegisterArithmetic(result); RegisterChannels(result); RegisterTexture(result); RegisterParticle(result); RegisterSurface(result);
            return result;
        }();
        return registry;
    }
}
