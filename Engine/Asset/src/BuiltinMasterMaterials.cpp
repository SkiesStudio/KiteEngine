#include <Kite/BuiltinMasterMaterials.hpp>
#include <Kite/UUID.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace Kite {
namespace {

    MaterialValue MakeVal(MaterialValueType t, std::initializer_list<float> vals) {
        MaterialValue v{};
        v.Type = t;
        v.Components.assign(vals.begin(), vals.end());
        return v;
    }

    MaterialGraphNode MakeParamRef(uint64_t id, const std::string& paramName, MaterialValueType type) {
        MaterialGraphNode n{};
        n.ID = id;
        n.Type = "ParameterRef";
        n.Attributes.push_back({ "parameter", paramName, {} });
        n.Outputs.push_back({ "value", type, {} });
        return n;
    }

    MaterialGraphNode MakeBuiltinNode(uint64_t id, const std::string& type, size_t signatureIndex = 0u) {
        MaterialGraphNode out{};
        out.ID = id;
        out.Type = type;
        if (const auto* def = MaterialNodeRegistry::Builtins().Find(type);
            def && signatureIndex < def->Signatures.size()) {
            const auto& sig = def->Signatures[signatureIndex];
            for (const auto& pin : sig.Inputs) {
                out.Inputs.push_back({ pin.Name, pin.Type.value_or(MaterialValueType::Float), pin.Default, {} });
            }
            for (const auto& pin : sig.Outputs) {
                out.Outputs.push_back({ pin.Name, pin.Type.value_or(MaterialValueType::Float), pin.Default, {} });
            }
        }
        return out;
    }

    MaterialGraphNode MakePBRMasterNode(size_t signatureIndex) {
        return MakeBuiltinNode(1u, "PBRMasterOutput", signatureIndex);
    }

    void AppendCorePBRNetwork(MaterialGraphDocument& doc) {
        using T = MaterialValueType;
        doc.Parameters.push_back({ "BaseColor", MakeVal(T::Float3, { 0.8f, 0.8f, 0.8f }) });
        doc.Parameters.push_back({ "Roughness", MakeVal(T::Float, { 0.5f }) });
        doc.Parameters.push_back({ "Metallic", MakeVal(T::Float, { 0.0f }) });
        doc.Parameters.push_back({ "EmissiveColor", MakeVal(T::Float3, { 0.0f, 0.0f, 0.0f }) });
        doc.Parameters.push_back({ "NormalStrength", MakeVal(T::Float, { 1.0f }) });

        doc.Nodes.push_back(MakeParamRef(2u, "BaseColor", T::Float3));
        doc.Nodes.push_back(MakeParamRef(3u, "Roughness", T::Float));
        doc.Nodes.push_back(MakeParamRef(4u, "Metallic", T::Float));
        doc.Nodes.push_back(MakeParamRef(5u, "EmissiveColor", T::Float3));

        doc.Connections.push_back({ { 2u, "value" }, { 1u, "BaseColor" } });
        doc.Connections.push_back({ { 3u, "value" }, { 1u, "Roughness" } });
        doc.Connections.push_back({ { 4u, "value" }, { 1u, "Metallic" } });
        doc.Connections.push_back({ { 5u, "value" }, { 1u, "Emission" } });
    }

    void AppendOptionalParallaxNetwork(MaterialGraphDocument& doc) {
        using T = MaterialValueType;
        doc.Parameters.push_back({ "HeightScale", MakeVal(T::Float, { 0.04f }) });
        doc.Parameters.push_back({ "ParallaxMinSteps", MakeVal(T::Float, { 4.0f }) });
        doc.Parameters.push_back({ "ParallaxMaxSteps", MakeVal(T::Float, { 16.0f }) });
        doc.Parameters.push_back({ "ParallaxReferencePlane", MakeVal(T::Float, { 0.5f }) });

        doc.Nodes.push_back(MakeBuiltinNode(20u, "InputUV", 0u));
        doc.Nodes.push_back(MakeParamRef(21u, "HeightScale", T::Float));
        doc.Nodes.push_back(MakeParamRef(22u, "ParallaxMinSteps", T::Float));
        doc.Nodes.push_back(MakeParamRef(23u, "ParallaxMaxSteps", T::Float));
        doc.Nodes.push_back(MakeParamRef(24u, "ParallaxReferencePlane", T::Float));

        MaterialGraphNode pomNode = MakeBuiltinNode(25u, "ParallaxOcclusionMapping", 0u);
        pomNode.Properties = {
            { "parameterName", std::string("HeightMap") },
            { "texturePath", std::string("textures/default_height.png") },
            { "colorSpace", std::string("Linear") },
            { "sampler", std::string("LinearRepeat") },
            { "fallback", std::string("White") }
        };
        doc.Nodes.push_back(std::move(pomNode));

        MaterialGraphNode pomSwitch = MakeBuiltinNode(26u, "StaticSwitch", 0u);
        pomSwitch.Properties = {
            { "name", std::string("EnableParallaxOcclusion") },
            { "defaultValue", false }
        };
        if (pomSwitch.Inputs.size() > 1u) {
            pomSwitch.Inputs[1].Default = MakeVal(T::Float, { 1.0f });
        }
        doc.Nodes.push_back(std::move(pomSwitch));

        doc.Connections.push_back({ { 20u, "uv" }, { 25u, "uv" } });
        doc.Connections.push_back({ { 21u, "value" }, { 25u, "heightScale" } });
        doc.Connections.push_back({ { 22u, "value" }, { 25u, "minSteps" } });
        doc.Connections.push_back({ { 23u, "value" }, { 25u, "maxSteps" } });
        doc.Connections.push_back({ { 24u, "value" }, { 25u, "referencePlane" } });
        doc.Connections.push_back({ { 25u, "shadowFactor" }, { 26u, "true" } });
        doc.Connections.push_back({ { 26u, "result" }, { 1u, "AO" } });
    }

    MaterialGraphDocument BuildM_StandardPBR() {
        MaterialGraphDocument doc{};
        doc.Identity = 360301ull;
        doc.SchemaVersion = 1u;
        doc.Name = "M_StandardPBR";
        doc.ShadingModel = "DefaultLit";
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;
        doc.Nodes.push_back(MakePBRMasterNode(0u));
        AppendCorePBRNetwork(doc);
        AppendOptionalParallaxNetwork(doc);
        return doc;
    }

    MaterialGraphDocument BuildM_Clearcoat() {
        using T = MaterialValueType;
        MaterialGraphDocument doc{};
        doc.Identity = 360302ull;
        doc.SchemaVersion = 1u;
        doc.Name = "M_Clearcoat";
        doc.ShadingModel = "DefaultLit";
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;
        doc.Nodes.push_back(MakePBRMasterNode(2u));
        AppendCorePBRNetwork(doc);
        AppendOptionalParallaxNetwork(doc);

        doc.Parameters.push_back({ "Clearcoat", MakeVal(T::Float, { 0.8f }) });
        doc.Parameters.push_back({ "ClearcoatRoughness", MakeVal(T::Float, { 0.04f }) });
        doc.Nodes.push_back(MakeParamRef(10u, "Clearcoat", T::Float));
        doc.Nodes.push_back(MakeParamRef(11u, "ClearcoatRoughness", T::Float));
        doc.Connections.push_back({ { 10u, "value" }, { 1u, "Clearcoat" } });
        doc.Connections.push_back({ { 11u, "value" }, { 1u, "ClearcoatRoughness" } });
        return doc;
    }

    MaterialGraphDocument BuildM_Subsurface() {
        using T = MaterialValueType;
        MaterialGraphDocument doc{};
        doc.Identity = 360303ull;
        doc.SchemaVersion = 1u;
        doc.Name = "M_Subsurface";
        doc.ShadingModel = "DefaultLit";
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;
        doc.Nodes.push_back(MakePBRMasterNode(1u));
        AppendCorePBRNetwork(doc);
        AppendOptionalParallaxNetwork(doc);

        doc.Parameters.push_back({ "SubsurfaceColor", MakeVal(T::Float3, { 1.0f, 0.72f, 0.62f }) });
        doc.Parameters.push_back({ "SubsurfaceRadius", MakeVal(T::Float, { 0.6f }) });
        doc.Nodes.push_back(MakeParamRef(10u, "SubsurfaceColor", T::Float3));
        doc.Nodes.push_back(MakeParamRef(11u, "SubsurfaceRadius", T::Float));
        doc.Connections.push_back({ { 10u, "value" }, { 1u, "SubsurfaceColor" } });
        doc.Connections.push_back({ { 11u, "value" }, { 1u, "SubsurfaceRadius" } });
        return doc;
    }

    MaterialGraphDocument BuildM_GlassRefraction() {
        using T = MaterialValueType;
        MaterialGraphDocument doc{};
        doc.Identity = 360304ull;
        doc.SchemaVersion = 1u;
        doc.Name = "M_GlassRefraction";
        doc.ShadingModel = "DefaultLit";
        doc.SurfaceType = "Transparent";
        doc.CullMode = "Back";
        doc.DepthWrite = false;
        doc.Nodes.push_back(MakePBRMasterNode(4u));
        AppendCorePBRNetwork(doc);

        doc.Parameters.push_back({ "Opacity", MakeVal(T::Float, { 0.25f }) });
        doc.Parameters.push_back({ "IOR", MakeVal(T::Float, { 1.52f }) });
        doc.Parameters.push_back({ "RefractionStrength", MakeVal(T::Float, { 1.0f }) });
        doc.Parameters.push_back({ "Thickness", MakeVal(T::Float, { 0.12f }) });
        doc.Parameters.push_back({ "AbsorptionColor", MakeVal(T::Float3, { 0.0f, 0.0f, 0.0f }) });
        doc.Parameters.push_back({ "Dispersion", MakeVal(T::Float, { 0.02f }) });

        doc.Nodes.push_back(MakeParamRef(10u, "Opacity", T::Float));
        doc.Nodes.push_back(MakeParamRef(11u, "IOR", T::Float));
        doc.Nodes.push_back(MakeParamRef(12u, "RefractionStrength", T::Float));
        doc.Nodes.push_back(MakeParamRef(13u, "Thickness", T::Float));
        doc.Nodes.push_back(MakeParamRef(14u, "AbsorptionColor", T::Float3));
        doc.Nodes.push_back(MakeParamRef(15u, "Dispersion", T::Float));

        doc.Connections.push_back({ { 10u, "value" }, { 1u, "Opacity" } });
        doc.Connections.push_back({ { 11u, "value" }, { 1u, "IOR" } });
        doc.Connections.push_back({ { 12u, "value" }, { 1u, "RefractionStrength" } });
        doc.Connections.push_back({ { 13u, "value" }, { 1u, "Thickness" } });
        doc.Connections.push_back({ { 14u, "value" }, { 1u, "AbsorptionColor" } });
        doc.Connections.push_back({ { 15u, "value" }, { 1u, "Dispersion" } });
        return doc;
    }

    MaterialGraphDocument BuildM_TerrainSplat() {
        using T = MaterialValueType;
        MaterialGraphDocument doc{};
        doc.Identity = 360305ull;
        doc.SchemaVersion = 1u;
        doc.Name = "M_TerrainSplat";
        doc.ShadingModel = "DefaultLit";
        doc.SurfaceType = "Opaque";
        doc.CullMode = "Back";
        doc.DepthWrite = true;

        doc.Parameters.push_back({ "ChunkSliceIndex", MakeVal(T::Float, { 0.0f }) });
        doc.Parameters.push_back({ "LayerCount", MakeVal(T::Float, { 1.0f }) });
        doc.Parameters.push_back({ "TilingScale", MakeVal(T::Float, { 0.25f }) });
        doc.Parameters.push_back({ "DisplacementMagnitude", MakeVal(T::Float, { 0.0f }) });
        doc.Parameters.push_back({ "DisplacementCenter", MakeVal(T::Float, { 0.5f }) });

        doc.Nodes.push_back(MakePBRMasterNode(12u));
        doc.Nodes.push_back(MakeBuiltinNode(2u, "InputUV", 0u));
        doc.Nodes.push_back(MakeParamRef(3u, "ChunkSliceIndex", T::Float));
        doc.Nodes.push_back(MakeParamRef(4u, "LayerCount", T::Float));
        doc.Nodes.push_back(MakeParamRef(5u, "TilingScale", T::Float));
        doc.Nodes.push_back(MakeBuiltinNode(6u, "TerrainSplatBlend", 0u));
        doc.Nodes.push_back(MakeParamRef(7u, "DisplacementMagnitude", T::Float));
        doc.Nodes.push_back(MakeParamRef(8u, "DisplacementCenter", T::Float));

        doc.Connections.push_back({ { 2u, "uv" }, { 6u, "uv" } });
        doc.Connections.push_back({ { 3u, "value" }, { 6u, "chunkSlice" } });
        doc.Connections.push_back({ { 4u, "value" }, { 6u, "layerCount" } });
        doc.Connections.push_back({ { 5u, "value" }, { 6u, "tilingScale" } });

        doc.Connections.push_back({ { 6u, "baseColor" }, { 1u, "BaseColor" } });
        doc.Connections.push_back({ { 6u, "metallic" }, { 1u, "Metallic" } });
        doc.Connections.push_back({ { 6u, "roughness" }, { 1u, "Roughness" } });
        doc.Connections.push_back({ { 6u, "normal" }, { 1u, "Normal" } });
        doc.Connections.push_back({ { 6u, "ao" }, { 1u, "AO" } });
        doc.Connections.push_back({ { 6u, "height" }, { 1u, "Displacement" } });
        doc.Connections.push_back({ { 7u, "value" }, { 1u, "DisplacementMagnitude" } });
        doc.Connections.push_back({ { 8u, "value" }, { 1u, "DisplacementCenter" } });
        return doc;
    }

    const std::unordered_map<std::string, MaterialGraphDocument>& BuiltinMasterMap() {
        static const std::unordered_map<std::string, MaterialGraphDocument> map = [] {
            std::unordered_map<std::string, MaterialGraphDocument> m;
            m.emplace(BuiltinMasterMaterials::kStandardPBR, BuildM_StandardPBR());
            m.emplace(BuiltinMasterMaterials::kClearcoat, BuildM_Clearcoat());
            m.emplace(BuiltinMasterMaterials::kSubsurface, BuildM_Subsurface());
            m.emplace(BuiltinMasterMaterials::kGlassRefraction, BuildM_GlassRefraction());
            return m;
        }();
        return map;
    }

} // namespace

    bool BuiltinMasterMaterials::IsBuiltinPath(std::string_view path) {
        return path.rfind(kBuiltinPrefix, 0) == 0 || path == kTerrainSplat;
    }

    const MaterialGraphDocument* BuiltinMasterMaterials::FindBuiltin(std::string_view path) {
        if (path == kTerrainSplat) {
            static const MaterialGraphDocument kTerrainDoc = BuildM_TerrainSplat();
            return &kTerrainDoc;
        }
        const auto& m = BuiltinMasterMap();
        auto it = m.find(std::string(path));
        return (it != m.end()) ? &it->second : nullptr;
    }

    std::vector<std::string> BuiltinMasterMaterials::ListBuiltinPaths() {
        std::vector<std::string> out;
        for (const auto& [k, _] : BuiltinMasterMap()) {
            out.push_back(k);
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    bool BuiltinMasterMaterials::MigrateLegacyMaterialToInstance(
        const std::string& instanceName,
        const LegacyMaterialConversionInput& legacy,
        MaterialInstanceDocument& outInstance) {
        std::string masterPath = kStandardPBR;
        if (legacy.RefractionEnabled || legacy.SurfaceType == "Transparent") {
            masterPath = kGlassRefraction;
        } else if (legacy.SubsurfaceEnabled && legacy.SubsurfaceRadius > 1e-4f) {
            masterPath = kSubsurface;
        } else if (legacy.ClearcoatStrength > 1e-4f) {
            masterPath = kClearcoat;
        }

        const auto* masterDoc = FindBuiltin(masterPath);
        if (!masterDoc) return false;

        outInstance = MaterialInstanceCodec::Create(
            instanceName.empty() ? "MigratedMaterial" : instanceName,
            masterPath,
            masterDoc->Identity);
        outInstance.Identity = static_cast<uint64_t>(UUID());
        outInstance.ScalarOverrides["BaseColor"] = MakeVal(
            MaterialValueType::Float3, { legacy.AlbedoColor.r, legacy.AlbedoColor.g, legacy.AlbedoColor.b });
        outInstance.ScalarOverrides["Roughness"] = MakeVal(MaterialValueType::Float, { legacy.Roughness });
        outInstance.ScalarOverrides["Metallic"] = MakeVal(MaterialValueType::Float, { legacy.Metallic });
        outInstance.ScalarOverrides["EmissiveColor"] = MakeVal(
            MaterialValueType::Float3,
            { legacy.EmissionColor.r * legacy.EmissionIntensity,
              legacy.EmissionColor.g * legacy.EmissionIntensity,
              legacy.EmissionColor.b * legacy.EmissionIntensity });

        if (masterPath == kClearcoat) {
            outInstance.ScalarOverrides["Clearcoat"] = MakeVal(MaterialValueType::Float, { legacy.ClearcoatStrength });
            outInstance.ScalarOverrides["ClearcoatRoughness"] = MakeVal(MaterialValueType::Float, { legacy.ClearcoatRoughness });
        } else if (masterPath == kSubsurface) {
            outInstance.ScalarOverrides["SubsurfaceColor"] = MakeVal(
                MaterialValueType::Float3, { legacy.SubsurfaceColor.r, legacy.SubsurfaceColor.g, legacy.SubsurfaceColor.b });
            outInstance.ScalarOverrides["SubsurfaceRadius"] = MakeVal(MaterialValueType::Float, { legacy.SubsurfaceRadius });
        } else if (masterPath == kGlassRefraction) {
            outInstance.ScalarOverrides["Opacity"] = MakeVal(MaterialValueType::Float, { legacy.Opacity });
            outInstance.ScalarOverrides["IOR"] = MakeVal(MaterialValueType::Float, { legacy.RefractionIOR });
            outInstance.ScalarOverrides["RefractionStrength"] = MakeVal(MaterialValueType::Float, { legacy.RefractionStrength });
        }

        if (!legacy.SurfaceType.empty() && legacy.SurfaceType != masterDoc->SurfaceType) {
            outInstance.SurfaceTypeOverride = legacy.SurfaceType;
        }
        if (!legacy.CullMode.empty() && legacy.CullMode != masterDoc->CullMode) {
            outInstance.CullModeOverride = legacy.CullMode;
        }
        if (legacy.DepthWrite != masterDoc->DepthWrite) {
            outInstance.DepthWriteOverride = legacy.DepthWrite;
        }
        return true;
    }

    bool BuiltinMasterMaterials::VerifyLegacyMaterialMigrationParity(
        const LegacyMaterialConversionInput& legacy,
        const MaterialInstanceDocument& migratedInstance,
        std::string* outDiagnostic) {
        ResolvedMaterialInstance resolved{};
        MaterialGraphDiagnostic diag{};
        if (!MaterialInstanceResolver::Resolve(migratedInstance, migratedInstance.Name, nullptr, resolved, &diag)) {
            if (outDiagnostic) *outDiagnostic = diag.Code + ": " + diag.Message;
            return false;
        }
        MaterialGraphIR ir{};
        if (!MaterialGraph::Validate(resolved.EffectiveMasterGraph, ir, &diag)) {
            if (outDiagnostic) *outDiagnostic = diag.Code + ": " + diag.Message;
            return false;
        }
        auto checkVec3 = [&](std::string_view key, const glm::vec3& expected) -> bool {
            auto it = resolved.EffectiveScalarOverrides.find(std::string(key));
            if (it == resolved.EffectiveScalarOverrides.end() || it->second.Components.size() < 3u) return false;
            return std::abs(it->second.Components[0] - expected.r) < 1e-4f &&
                   std::abs(it->second.Components[1] - expected.g) < 1e-4f &&
                   std::abs(it->second.Components[2] - expected.b) < 1e-4f;
        };
        auto checkFloat = [&](std::string_view key, float expected) -> bool {
            auto it = resolved.EffectiveScalarOverrides.find(std::string(key));
            if (it == resolved.EffectiveScalarOverrides.end() || it->second.Components.empty()) return false;
            return std::abs(it->second.Components[0] - expected) < 1e-4f;
        };
        if (!checkVec3("BaseColor", glm::vec3(legacy.AlbedoColor)) ||
            !checkFloat("Roughness", legacy.Roughness) ||
            !checkFloat("Metallic", legacy.Metallic) ||
            !checkVec3("EmissiveColor", legacy.EmissionColor * legacy.EmissionIntensity)) {
            if (outDiagnostic) *outDiagnostic = "Migrated PBR core scalars deviate from legacy input";
            return false;
        }
        return true;
    }

} // namespace Kite
