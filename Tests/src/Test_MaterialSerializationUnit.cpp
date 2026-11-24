#include "MaterialTestHarness.hpp"
#include "ScopedAssetTestRoot.hpp"
#include <Axle/Material.hpp>
#include <Axle/MaterialComponentCodec.hpp>
#include <Axle/MaterialGraph.hpp>
#include <Axle/MaterialGraphSession.hpp>
#include <Axle/SceneExtraction.hpp>
#include <Axle/Components.hpp>
#include <Axle/Scene.hpp>
#include <Axle/Entity.hpp>
#include <Axle/SceneSerializer.hpp>
#include <Axle/AssemblySerializer.hpp>
#include <Axle/ShaderPropertyPersistence.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/MaterialCache.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <sstream>
#include <fstream>
#include <unordered_set>

using namespace Axle;
using namespace Axle::MaterialTests;

namespace {

    bool TestSandboxStarterMaterials() {
        struct Preset { const char* File; float Metallic, Roughness; bool Glass; };
        const Preset presets[]{
            {"Metal_SteelPolished",1,.16f,false}, {"Metal_AluminumSatin",1,.4f,false},
            {"Metal_Gold",1,.22f,false}, {"Rubber_Black",0,.85f,false},
            {"Rubber_Gray",0,.75f,false}, {"Glass_Clear",0,.04f,true}, {"Glass_Tinted",0,.09f,true}};
        std::unordered_set<uint64_t> identities;
        for(const auto& preset:presets) {
            const auto path=std::filesystem::path(AXLE_TEST_SOURCE_DIR)/"Samples/Sandbox/assets/materials"/(std::string(preset.File)+".axleasset");
            const auto before=FileSystem::ReadBinaryFile(path);
            uint64_t id=0;
            MAT_TEST_CHECK(FileSystem::ReadFileIdentity(path,id)&&id&&identities.insert(id).second,"Unique embedded Sandbox material identity");
            Material material;RHI::RHIMaterial native;
            MAT_TEST_CHECK(material.Load(path,false)&&native.Load(path),"Both production loaders accept Sandbox material");
            MAT_TEST_CHECK(uint64_t(material.GetHandle())==id,"Material uses authored identity");
            MAT_TEST_CHECK(material.GetName()==native.GetName()&&!material.GetUseCustomShader(),"Built-in named PBR material");
            MAT_TEST_APPROX_EQUAL(material.GetMetallic(),preset.Metallic,1e-6f,"Sandbox metallic");
            MAT_TEST_APPROX_EQUAL(material.GetRoughness(),preset.Roughness,1e-6f,"Sandbox roughness");
            MAT_TEST_APPROX_EQUAL(native.GetMetallic(),material.GetMetallic(),1e-6f,"Native metallic parity");
            MAT_TEST_APPROX_EQUAL(native.GetRoughness(),material.GetRoughness(),1e-6f,"Native roughness parity");
            MAT_TEST_CHECK(material.GetAlbedoColor()==native.GetDesc().BaseColor,"Native color and alpha parity");
            const auto surface=preset.Glass?SurfaceType::Transparent:SurfaceType::Opaque;
            MAT_TEST_CHECK(material.GetSurfaceType()==surface&&native.GetSurfaceType()==surface,"Correct surface");
            MAT_TEST_CHECK(material.GetDepthWrite()==!preset.Glass&&native.GetDepthWrite()==!preset.Glass,"Correct depth writes");
            MAT_TEST_CHECK(material.GetRenderQueue()==(preset.Glass?3000:2000)&&native.GetDesc().RenderQueue==material.GetRenderQueue(),"Correct render queue");
            MAT_TEST_CHECK(material.GetRefractionEnabled()==preset.Glass&&native.GetDesc().RefractionEnabled==preset.Glass,"Glass refraction policy");
            if(preset.Glass) {
                MAT_TEST_APPROX_EQUAL(material.GetRefractionIOR(),1.5f,1e-6f,"Glass IOR");
                MAT_TEST_APPROX_EQUAL(native.GetDesc().RefractionIOR,material.GetRefractionIOR(),1e-6f,"Native IOR parity");
                MAT_TEST_CHECK(material.GetRefractionTint()==native.GetDesc().RefractionTint,"Native glass tint parity");
            }
            MAT_TEST_CHECK(material.GetEmissionIntensity()==0&&native.GetDesc().EmissiveIntensity==0,"No implicit emission");
            for(uint32_t slot=0;slot<uint32_t(RHI::RHITextureSlot::Count);++slot)
                MAT_TEST_CHECK(native.GetTexturePath(RHI::RHITextureSlot(slot)).empty(),"No external texture dependency");
            MAT_TEST_CHECK(FileSystem::ReadBinaryFile(path)==before,"Read-only validation preserves authored assets");
        }
        return true;
    }

    bool TestGraphDocumentsCannotBeFlattened() {
        ScopedTempDir temp;
        const auto source = FileSystem::ReadTextFile(std::filesystem::path(AXLE_TEST_SOURCE_DIR) /
            "Tests/Fixtures/MaterialGraph/M_RustMetal.axleasset");
        MAT_TEST_CHECK(!source.empty(), "Approved graph fixture missing");
        const auto path = temp.Path / "Graph.axleasset";
        MAT_TEST_CHECK(FileSystem::WriteTextFileAtomically(path, source), "Cannot stage graph");
        const auto before = FileSystem::ReadBinaryFile(path);
        Material flat("Live", Axle::UUID(1234567890123456789ULL)); flat.SetRoughness(0.123f);
        MAT_TEST_CHECK(!flat.Load(path, false), "Flat material loader accepted graph");
        MAT_TEST_CHECK(flat.GetName() == "Live" && flat.GetRoughness() == 0.123f && flat.GetFilePath().empty(), "Rejected load changed live material");
        MAT_TEST_CHECK(!flat.Save(path), "Flat material writer overwrote graph with matching identity");
        RHI::RHIMaterial rhi("Live RHI"); rhi.SetRoughness(0.456f);
        MAT_TEST_CHECK(!rhi.Load(path), "RHI material loader accepted graph");
        MAT_TEST_CHECK(rhi.GetName() == "Live RHI" && rhi.GetRoughness() == 0.456f, "Rejected load changed live RHI material");
        MAT_TEST_CHECK(!rhi.Save(path), "RHI material writer overwrote graph");
        MAT_TEST_CHECK(!MaterialCache::GetMaterial(path), "Graph published as a flat material");
        MAT_TEST_CHECK(!MaterialCache::GetRHIMaterial(path), "Graph published as a flat RHI material");
        MAT_TEST_CHECK(FileSystem::ReadBinaryFile(path) == before, "Graph bytes changed");
        // Guard malformed native candidates too, before a partial parse can mutate state.
        const auto broken = source.substr(0, source.rfind('}'));
        MAT_TEST_CHECK(FileSystem::WriteTextFileAtomically(path, broken), "Cannot stage malformed graph");
        MAT_TEST_CHECK(!flat.Load(path, false) && !rhi.Load(path), "Malformed graph accepted");
        MAT_TEST_CHECK(!flat.Save(path) && !rhi.Save(path), "Malformed graph overwritten");
        MAT_TEST_CHECK(FileSystem::ReadTextFile(path) == broken, "Malformed graph bytes changed");
        MAT_TEST_CHECK(flat.GetRoughness() == 0.123f && rhi.GetRoughness() == 0.456f, "Malformed graph changed live state");
        return true;
    }

    bool TestStandardMaterialPersistence() {
        ScopedTempDir temp;
        auto assetPath = temp.Path / "StandardMaterial.axleasset";

        auto mat = std::make_shared<Material>("TestStandard");
        mat->SetAlbedoColor(glm::vec4(1.25f, 0.8f, 0.5f, 0.75f)); // HDR + alpha
        mat->SetMetallic(0.85f);
        mat->SetRoughness(0.35f);
        mat->SetAO(0.92f);
        mat->SetNormalStrength(1.4f);
        mat->SetEmissionColor(glm::vec3(4.5f, 2.0f, 0.5f)); // HDR emission
        mat->SetEmissionIntensity(3.0f);
        mat->SetUVScale(glm::vec2(2.5f, 5.0f));  // Asymmetric UV scale
        mat->SetUVOffset(glm::vec2(-0.25f, 0.75f));

        mat->SetAlbedoTexture(nullptr, "textures/albedo.png");
        mat->SetNormalTexture(nullptr, "textures/normal.png");
        mat->SetRoughnessTexture(nullptr, "textures/roughness.png");
        mat->SetMetallicTexture(nullptr, "textures/metallic.png");
        mat->SetAOTexture(nullptr, "textures/ao.png");
        mat->SetEmissiveTexture(nullptr, "textures/emissive.png");

        mat->SetSurfaceType(SurfaceType::Cutout);
        mat->SetCullMode(CullMode::None);
        mat->SetAlphaCutoff(0.33f);
        mat->SetDepthWrite(true);
        mat->SetEnableSpecularHighlights(false);
        mat->SetEnableEnvironmentReflections(true);
        mat->SetRenderQueue(2450);

        MAT_TEST_CHECK(mat->Save(assetPath), "Failed to save standard material asset");

        auto loaded = std::make_shared<Material>("LoadedStandard");
        MAT_TEST_CHECK(loaded->Load(assetPath), "Failed to load standard material asset");

        MAT_TEST_APPROX_EQUAL(loaded->GetAlbedoColor().r, 1.25f, 1e-4f, "Albedo red HDR mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetAlbedoColor().g, 0.80f, 1e-4f, "Albedo green mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetAlbedoColor().b, 0.50f, 1e-4f, "Albedo blue mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetAlbedoColor().a, 0.75f, 1e-4f, "Albedo alpha mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetMetallic(), 0.85f, 1e-4f, "Metallic mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetRoughness(), 0.35f, 1e-4f, "Roughness mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetAO(), 0.92f, 1e-4f, "AO mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetNormalStrength(), 1.4f, 1e-4f, "Normal strength mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetEmissionColor().r, 4.5f, 1e-4f, "Emission red HDR mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetEmissionIntensity(), 3.0f, 1e-4f, "Emission intensity mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetUVScale().x, 2.5f, 1e-4f, "UV scale X mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetUVScale().y, 5.0f, 1e-4f, "UV scale Y mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetUVOffset().x, -0.25f, 1e-4f, "UV offset X mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetUVOffset().y, 0.75f, 1e-4f, "UV offset Y mismatch");

        MAT_TEST_CHECK(loaded->GetAlbedoPath() == "textures/albedo.png", "Albedo path mismatch");
        MAT_TEST_CHECK(loaded->GetNormalPath() == "textures/normal.png", "Normal path mismatch");
        MAT_TEST_CHECK(loaded->GetRoughnessPath() == "textures/roughness.png", "Roughness path mismatch");
        MAT_TEST_CHECK(loaded->GetMetallicPath() == "textures/metallic.png", "Metallic path mismatch");
        MAT_TEST_CHECK(loaded->GetAOPath() == "textures/ao.png", "AO path mismatch");
        MAT_TEST_CHECK(loaded->GetEmissivePath() == "textures/emissive.png", "Emissive path mismatch");

        MAT_TEST_CHECK(loaded->GetSurfaceType() == SurfaceType::Cutout, "Surface type mismatch");
        MAT_TEST_CHECK(loaded->GetCullMode() == CullMode::None, "Cull mode mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetAlphaCutoff(), 0.33f, 1e-4f, "Alpha cutoff mismatch");
        MAT_TEST_CHECK(loaded->GetDepthWrite() == true, "Depth write mismatch");
        MAT_TEST_CHECK(loaded->GetEnableSpecularHighlights() == false, "Specular highlights mismatch");
        MAT_TEST_CHECK(loaded->GetEnableEnvironmentReflections() == true, "Environment reflections mismatch");
        MAT_TEST_CHECK(loaded->GetRenderQueue() == 2450, "Render queue mismatch");

        return true;
    }

    bool TestAutomotiveMaterialPersistence() {
        ScopedTempDir temp;
        auto assetPath = temp.Path / "AutomotiveMaterial.axleasset";

        auto mat = std::make_shared<Material>("TestAutomotive");
        mat->SetClearcoatStrength(0.85f);
        mat->SetClearcoatRoughness(0.08f);
        mat->SetClearcoatTexture(nullptr, "textures/car_coat.png");

        mat->SetAnisotropyStrength(0.72f);
        mat->SetAnisotropyRotation(0.39f);
        mat->SetAnisotropyFlowTexture(nullptr, "textures/brush_flow.png");

        mat->SetDetailNormalStrength(1.5f);
        mat->SetDetailUVScale(glm::vec2(10.0f, 12.0f));
        mat->SetDetailUVOffset(glm::vec2(0.1f, 0.2f));
        mat->SetDetailNormalTexture(nullptr, "textures/leather_detail.png");
        mat->SetDetailMaskTexture(nullptr, "textures/leather_mask.png");

        mat->SetRefractionEnabled(true);
        mat->SetRefractionStrength(0.95f);
        mat->SetRefractionIOR(1.52f);
        mat->SetRefractionThickness(0.25f);
        mat->SetRefractionTint(glm::vec3(0.8f, 0.95f, 1.0f));

        MAT_TEST_CHECK(mat->Save(assetPath), "Failed to save automotive material asset");

        auto loaded = std::make_shared<Material>("LoadedAutomotive");
        MAT_TEST_CHECK(loaded->Load(assetPath), "Failed to load automotive material asset");

        MAT_TEST_APPROX_EQUAL(loaded->GetClearcoatStrength(), 0.85f, 1e-4f, "Clearcoat strength mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetClearcoatRoughness(), 0.08f, 1e-4f, "Clearcoat roughness mismatch");
        MAT_TEST_CHECK(loaded->GetClearcoatPath() == "textures/car_coat.png", "Clearcoat path mismatch");
        MAT_TEST_CHECK(loaded->IsClearcoatMapEnabled() == true, "Clearcoat enable mismatch");

        MAT_TEST_APPROX_EQUAL(loaded->GetAnisotropyStrength(), 0.72f, 1e-4f, "Anisotropy strength mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetAnisotropyRotation(), 0.39f, 1e-4f, "Anisotropy rotation mismatch");
        MAT_TEST_CHECK(loaded->GetAnisotropyFlowPath() == "textures/brush_flow.png", "Anisotropy flow path mismatch");
        MAT_TEST_CHECK(loaded->IsAnisotropyFlowMapEnabled() == true, "Anisotropy enable mismatch");

        MAT_TEST_APPROX_EQUAL(loaded->GetDetailNormalStrength(), 1.5f, 1e-4f, "Detail normal strength mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetDetailUVScale().x, 10.0f, 1e-4f, "Detail UV scale X mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetDetailUVScale().y, 12.0f, 1e-4f, "Detail UV scale Y mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetDetailUVOffset().x, 0.1f, 1e-4f, "Detail UV offset X mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetDetailUVOffset().y, 0.2f, 1e-4f, "Detail UV offset Y mismatch");
        MAT_TEST_CHECK(loaded->GetDetailNormalPath() == "textures/leather_detail.png", "Detail normal path mismatch");
        MAT_TEST_CHECK(loaded->GetDetailMaskPath() == "textures/leather_mask.png", "Detail mask path mismatch");
        MAT_TEST_CHECK(loaded->IsDetailNormalMapEnabled() == true, "Detail normal enable mismatch");
        MAT_TEST_CHECK(loaded->IsDetailMaskMapEnabled() == true, "Detail mask enable mismatch");

        MAT_TEST_CHECK(loaded->GetRefractionEnabled() == true, "Refraction enable mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetRefractionStrength(), 0.95f, 1e-4f, "Refraction strength mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetRefractionIOR(), 1.52f, 1e-4f, "Refraction IOR mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetRefractionThickness(), 0.25f, 1e-4f, "Refraction thickness mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetRefractionTint().r, 0.8f, 1e-4f, "Refraction tint R mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetRefractionTint().g, 0.95f, 1e-4f, "Refraction tint G mismatch");
        MAT_TEST_APPROX_EQUAL(loaded->GetRefractionTint().b, 1.0f, 1e-4f, "Refraction tint B mismatch");

        return true;
    }

    bool TestOmittedFieldsResetOnReload() {
        ScopedTempDir temp;
        auto assetPath = temp.Path / "Minimal.axleasset";

        // Current-format native asset with optional material fields omitted.
        {
            std::ofstream f(assetPath);
            f << "Material {\n"
              << "    name: \"Minimal\"\n"
              << "    albedoColor: [1, 1, 1, 1]\n"
              << "    roughness: 0.5\n"
              << "    metallic: 0.0\n"
              << "}\n";
        }

        auto loaded = std::make_shared<Material>("Minimal");
        loaded->SetClearcoatStrength(0.8f);
        loaded->SetAnisotropyStrength(0.7f);
        loaded->SetRefractionEnabled(true);
        MAT_TEST_CHECK(loaded->Load(assetPath), "Failed to load minimal current-format material");

        // Reload must reset previously populated fields that are absent in the replacement.
        MAT_TEST_APPROX_EQUAL(loaded->GetClearcoatStrength(), 0.0f, 1e-4f, "Default clearcoat strength must be 0");
        MAT_TEST_APPROX_EQUAL(loaded->GetAnisotropyStrength(), 0.0f, 1e-4f, "Default anisotropy strength must be 0");
        MAT_TEST_CHECK(loaded->GetRefractionEnabled() == false, "Default refraction must be false");
        MAT_TEST_CHECK(loaded->GetDetailNormalPath().empty(), "Default detail normal path must be empty");
        MAT_TEST_CHECK(loaded->IsClearcoatMapEnabled() == false, "Default clearcoat map must be disabled");

        return true;
    }

    bool TestTypedCustomPersistence() {
        std::vector<ShaderPropertyInstance> properties;

        ShaderPropertyInstance pFloat;
        pFloat.Desc.Name = "u_Dissolve";
        pFloat.Desc.Type = ShaderPropertyType::Float;
        pFloat.FloatVal = 0.65f;
        pFloat.Desc.HasRange = true;
        pFloat.Desc.MinValue = 0.0f;
        pFloat.Desc.MaxValue = 1.0f;
        properties.push_back(pFloat);

        ShaderPropertyInstance pInt;
        pInt.Desc.Name = "u_LayerCount";
        pInt.Desc.Type = ShaderPropertyType::Int;
        pInt.IntVal = 5;
        properties.push_back(pInt);

        ShaderPropertyInstance pBool;
        pBool.Desc.Name = "u_EnableStripe";
        pBool.Desc.Type = ShaderPropertyType::Bool;
        pBool.BoolVal = true;
        properties.push_back(pBool);

        ShaderPropertyInstance pVec3;
        pVec3.Desc.Name = "u_LightOffset";
        pVec3.Desc.Type = ShaderPropertyType::Float3;
        pVec3.Vec4Val = glm::vec4(1.5f, -2.0f, 3.5f, 0.0f);
        properties.push_back(pVec3);

        ShaderPropertyInstance pColor;
        pColor.Desc.Name = "u_Tint";
        pColor.Desc.Type = ShaderPropertyType::Color;
        pColor.Vec4Val = glm::vec4(2.5f, 1.0f, 0.5f, 0.9f); // HDR color + alpha
        properties.push_back(pColor);

        ShaderPropertyInstance pTex;
        pTex.Desc.Name = "u_NoiseMap";
        pTex.Desc.Type = ShaderPropertyType::Texture2D;
        pTex.TexturePath = "textures/noise_perlin.png";
        properties.push_back(pTex);

        std::ostringstream ss;
        WriteShaderProperties(ss, properties);
        std::string serialized = ss.str();

        std::vector<ShaderPropertyInstance> reloaded;
        std::istringstream iss(serialized);
        std::string line;
        while (std::getline(iss, line)) {
            ReadShaderPropertyLine(line, reloaded);
        }

        MAT_TEST_CHECK(reloaded.size() == 6, "Expected 6 reloaded custom properties");

        auto findProp = [&](const std::string& name) -> const ShaderPropertyInstance* {
            for (const auto& p : reloaded) {
                if (p.Desc.Name == name) return &p;
            }
            return nullptr;
        };

        const auto* rFloat = findProp("u_Dissolve");
        MAT_TEST_CHECK(rFloat != nullptr, "Missing u_Dissolve");
        MAT_TEST_APPROX_EQUAL(rFloat->FloatVal, 0.65f, 1e-4f, "u_Dissolve float value mismatch");
        MAT_TEST_CHECK(rFloat->Desc.HasRange, "u_Dissolve range flag missing");
        MAT_TEST_APPROX_EQUAL(rFloat->Desc.MinValue, 0.0f, 1e-4f, "u_Dissolve min mismatch");
        MAT_TEST_APPROX_EQUAL(rFloat->Desc.MaxValue, 1.0f, 1e-4f, "u_Dissolve max mismatch");

        const auto* rInt = findProp("u_LayerCount");
        MAT_TEST_CHECK(rInt != nullptr, "Missing u_LayerCount");
        MAT_TEST_CHECK(rInt->IntVal == 5, "u_LayerCount int value mismatch");

        const auto* rBool = findProp("u_EnableStripe");
        MAT_TEST_CHECK(rBool != nullptr, "Missing u_EnableStripe");
        MAT_TEST_CHECK(rBool->BoolVal == true, "u_EnableStripe bool value mismatch");

        const auto* rVec3 = findProp("u_LightOffset");
        MAT_TEST_CHECK(rVec3 != nullptr, "Missing u_LightOffset");
        MAT_TEST_APPROX_EQUAL(rVec3->Vec4Val.x, 1.5f, 1e-4f, "u_LightOffset X mismatch");
        MAT_TEST_APPROX_EQUAL(rVec3->Vec4Val.y, -2.0f, 1e-4f, "u_LightOffset Y mismatch");
        MAT_TEST_APPROX_EQUAL(rVec3->Vec4Val.z, 3.5f, 1e-4f, "u_LightOffset Z mismatch");

        const auto* rColor = findProp("u_Tint");
        MAT_TEST_CHECK(rColor != nullptr, "Missing u_Tint");
        MAT_TEST_APPROX_EQUAL(rColor->Vec4Val.r, 2.5f, 1e-4f, "u_Tint R HDR mismatch");
        MAT_TEST_APPROX_EQUAL(rColor->Vec4Val.a, 0.9f, 1e-4f, "u_Tint alpha mismatch");

        const auto* rTex = findProp("u_NoiseMap");
        MAT_TEST_CHECK(rTex != nullptr, "Missing u_NoiseMap");
        MAT_TEST_CHECK(rTex->TexturePath == "textures/noise_perlin.png", "u_NoiseMap path mismatch");

        return true;
    }

    bool TestMaterialSynchronization() {
        auto asset = std::make_shared<Material>("SharedAsset");
        asset->SetAlbedoColor(glm::vec4(0.2f, 0.4f, 0.6f, 1.0f));
        asset->SetRoughness(0.45f);
        asset->SetMetallic(0.9f);

        MaterialComponent compA(1001, asset);
        MaterialComponent compB(1001, asset);

        MAT_TEST_APPROX_EQUAL(compA.GetRoughness(), 0.45f, 1e-4f, "compA roughness mismatch");
        MAT_TEST_APPROX_EQUAL(compB.GetRoughness(), 0.45f, 1e-4f, "compB roughness mismatch");

        // Mutate shared asset: both should sync
        asset->SetRoughness(0.12f);
        compA.SyncFromAsset();
        compB.SyncFromAsset();
        MAT_TEST_APPROX_EQUAL(compA.GetRoughness(), 0.12f, 1e-4f, "compA sync after asset change");
        MAT_TEST_APPROX_EQUAL(compB.GetRoughness(), 0.12f, 1e-4f, "compB sync after asset change");

        // MakeUnique on compA detaches it
        compA.MakeUnique();
        MAT_TEST_CHECK(compA.MaterialHandle == 0, "MakeUnique must clear MaterialHandle");
        MAT_TEST_CHECK(!compA.HasAsset(), "MakeUnique must clear HasAsset");

        // Modifying compA must not affect asset or compB
        compA.Roughness = 0.88f;
        MAT_TEST_APPROX_EQUAL(compA.GetRoughness(), 0.88f, 1e-4f, "compA local roughness");
        MAT_TEST_APPROX_EQUAL(compB.GetRoughness(), 0.12f, 1e-4f, "compB must remain linked to asset");
        MAT_TEST_APPROX_EQUAL(asset->GetRoughness(), 0.12f, 1e-4f, "asset must be unmodified by compA");

        return true;
    }

    bool TestCompleteM15MaterialAssetAndCodecRoundTrip() {
        ScopedTempDir temp;
        const auto prevAssets = FileSystem::GetAssetDirectory();
        struct AssetDirGuard {
            std::filesystem::path Prev;
            ~AssetDirGuard() { FileSystem::SetAssetDirectory(Prev); }
        } guard{prevAssets};
        FileSystem::SetAssetDirectory(temp.Path);

        const auto matPath = temp.Path / "FullM15Material.axleasset";
        auto mat = std::make_shared<Material>("FullM15");
        mat->SetSurfaceType(SurfaceType::Transparent);
        mat->SetCullMode(CullMode::None);
        mat->SetDepthWrite(false);
        mat->SetRenderQueue(3100);
        mat->SetAlbedoColor({0.25f, 0.55f, 0.85f, 0.42f});
        mat->SetMetallic(0.15f);
        mat->SetRoughness(0.18f);
        mat->SetAO(0.77f);
        mat->SetClearcoatStrength(0.91f);
        mat->SetClearcoatRoughness(0.06f);
        mat->SetAnisotropyStrength(-0.62f);
        mat->SetAnisotropyRotation(0.28f);
        mat->SetSheenEnabled(true);
        mat->SetSheenColor({0.88f, 0.34f, 0.51f});
        mat->SetSheenRoughness(0.37f);
        mat->SetSubsurfaceEnabled(true);
        mat->SetSubsurfaceColor({0.95f, 0.45f, 0.35f});
        mat->SetSubsurfaceRadius(2.75f);
        mat->SetAbsorptionEnabled(true);
        mat->SetAbsorptionColor({0.40f, 0.12f, 0.05f});
        mat->SetDispersion(0.22f);
        mat->SetRefractionEnabled(true);
        mat->SetRefractionStrength(0.84f);
        mat->SetRefractionIOR(1.48f);
        mat->SetRefractionThickness(0.65f);
        mat->SetRefractionTint({0.72f, 0.89f, 0.96f});
        mat->SetDetailNormalStrength(1.75f);
        mat->SetDetailUVScale({4.0f, 6.0f});
        mat->SetDetailUVOffset({0.15f, -0.25f});
        MAT_TEST_CHECK(mat->Save(matPath), "Save FullM15.axleasset");

        RHI::RHIMaterial native;
        MAT_TEST_CHECK(native.Load(matPath), "RHIMaterial::Load FullM15.axleasset");
        const auto& nd = native.GetDesc();
        MAT_TEST_CHECK(nd.SheenEnabled && nd.SubsurfaceEnabled && nd.AbsorptionEnabled && nd.RefractionEnabled, "RHIMaterial flags");
        MAT_TEST_APPROX_EQUAL(nd.SheenColor.r, 0.88f, 1e-4f, "SheenColor R");
        MAT_TEST_APPROX_EQUAL(nd.SheenRoughness, 0.37f, 1e-4f, "SheenRoughness");
        MAT_TEST_APPROX_EQUAL(nd.SubsurfaceRadius, 2.75f, 1e-4f, "SubsurfaceRadius");
        MAT_TEST_APPROX_EQUAL(nd.AbsorptionColor.r, 0.40f, 1e-4f, "AbsorptionColor R");
        MAT_TEST_APPROX_EQUAL(nd.Dispersion, 0.22f, 1e-4f, "Dispersion");
        MAT_TEST_APPROX_EQUAL(nd.ClearcoatStrength, 0.91f, 1e-4f, "ClearcoatStrength");
        MAT_TEST_APPROX_EQUAL(nd.AnisotropyStrength, -0.62f, 1e-4f, "AnisotropyStrength");

        const auto nativePath = temp.Path / "FullM15NativeResaved.axleasset";
        MAT_TEST_CHECK(native.Save(nativePath), "RHIMaterial::Save FullM15NativeResaved.axleasset");
        Material reloaded;
        MAT_TEST_CHECK(reloaded.Load(nativePath, false), "Material::Load after RHIMaterial::Save");
        MAT_TEST_CHECK(reloaded.GetSheenEnabled() && reloaded.GetSubsurfaceEnabled() && reloaded.GetAbsorptionEnabled(), "Round-trip advanced flags");
        MAT_TEST_APPROX_EQUAL(reloaded.GetDispersion(), 0.22f, 1e-4f, "Round-trip Dispersion");
        MAT_TEST_APPROX_EQUAL(reloaded.GetSubsurfaceRadius(), 2.75f, 1e-4f, "Round-trip SubsurfaceRadius");

        Scene scene;
        auto e = scene.CreateEntity("M15MatEntity");
        auto& mc = e.AddComponent<MaterialComponent>();
        mc.AlbedoColor = mat->GetAlbedoColor();
        mc.SheenEnabled = true; mc.SheenColor = mat->GetSheenColor(); mc.SheenRoughness = 0.37f;
        mc.SubsurfaceEnabled = true; mc.SubsurfaceColor = mat->GetSubsurfaceColor(); mc.SubsurfaceRadius = 2.75f;
        mc.AbsorptionEnabled = true; mc.AbsorptionColor = mat->GetAbsorptionColor(); mc.Dispersion = 0.22f;
        mc.ClearcoatStrength = 0.91f; mc.ClearcoatRoughness = 0.06f;
        mc.AnisotropyStrength = -0.62f; mc.AnisotropyRotation = 0.28f;

        auto dup = scene.DuplicateEntity(e);
        MAT_TEST_CHECK(dup && dup.HasComponent<MaterialComponent>(), "RuntimeComponentCodec duplicated MaterialComponent");
        const auto& dm = dup.GetComponent<MaterialComponent>();
        MAT_TEST_CHECK(dm.SheenEnabled && dm.SubsurfaceEnabled && dm.AbsorptionEnabled, "Duplicate M15 flags");
        MAT_TEST_APPROX_EQUAL(dm.Dispersion, 0.22f, 1e-4f, "Duplicate Dispersion");
        MAT_TEST_APPROX_EQUAL(dm.AnisotropyStrength, -0.62f, 1e-4f, "Duplicate AnisotropyStrength");

        const auto scenePath = temp.Path / "M15MatScene.axlescene";
        MAT_TEST_CHECK(SceneSerializer(&scene).Serialize(scenePath), "SceneSerializer save M15 material");
        Scene scene2;
        MAT_TEST_CHECK(SceneSerializer(&scene2).Deserialize(scenePath), "SceneSerializer load M15 material");
        auto view2 = scene2.GetRegistry().view<TagComponent, MaterialComponent>();
        bool found = false;
        for (auto id : view2) {
            if (view2.get<TagComponent>(id).Tag == "M15MatEntity") {
                const auto& sm = view2.get<MaterialComponent>(id);
                MAT_TEST_CHECK(sm.SheenEnabled && sm.SubsurfaceEnabled && sm.AbsorptionEnabled, "Scene load M15 flags");
                MAT_TEST_APPROX_EQUAL(sm.Dispersion, 0.22f, 1e-4f, "Scene load Dispersion");
                MAT_TEST_APPROX_EQUAL(sm.SubsurfaceRadius, 2.75f, 1e-4f, "Scene load SubsurfaceRadius");
                found = true;
            }
        }
        MAT_TEST_CHECK(found, "Reloaded M15MatEntity found");
        return true;
    }

    bool TestMaterialGraphComponentSceneAndAssemblyRoundTrip() {
        ScopedTempDir temp;
        const auto matDir = temp.Path / "materials";
        std::filesystem::create_directories(matDir);

        // 1. Author a valid type: "Graph" material asset with exposed parameters of each supported type.
        MaterialGraphDocument graphDoc = MaterialGraph::Create("M_SharedGraphRoundTrip");
        graphDoc.Identity = 98765432101234567ULL;
        graphDoc.SurfaceType = "Opaque";
        graphDoc.CullMode = "None";
        graphDoc.DepthWrite = false;
        graphDoc.Parameters.push_back({"Strength", {MaterialValueType::Float, {0.5f}}, {}});
        graphDoc.Parameters.push_back({"Gain UV", {MaterialValueType::Float2, {1.0f, 2.0f}}, {}});
        graphDoc.Parameters.push_back({"Glow Color", {MaterialValueType::Float3, {0.1f, 0.2f, 0.3f}}, {}});
        graphDoc.Parameters.push_back({"Tint RGBA", {MaterialValueType::Float4, {0.4f, 0.5f, 0.6f, 0.8f}}, {}});

        MaterialGraphNode refNode;
        refNode.ID = 2;
        refNode.Type = "ParameterRef";
        refNode.Attributes = {{"parameter", std::string("Glow Color"), {}}};
        refNode.Outputs = {{"value", MaterialValueType::Float3, {}, {}}};
        graphDoc.Nodes.push_back(refNode);
        graphDoc.Connections.push_back({{2, "value"}, {1, "Emission"}, {}});

        const auto graphPath = matDir / "M_SharedGraphRoundTrip.axleasset";
        MAT_TEST_CHECK(MaterialGraph::Save(graphPath, graphDoc), "Save shared graph asset");
        MAT_TEST_CHECK(MaterialGraphSession::InspectMaterialAssetFile(graphPath) == MaterialAssetFormat::Graph,
                       "Inspect must report MaterialAssetFormat::Graph");

        // 2. Also stage a legacy flat Sandbox material inside the indexed project asset root.
        const auto sandboxGlassPath = std::filesystem::path(AXLE_TEST_SOURCE_DIR) /
            "Samples/Sandbox/assets/materials/Glass_Tinted.axleasset";
        const auto glassPath = matDir / "Glass_Tinted.axleasset";
        std::filesystem::copy_file(sandboxGlassPath, glassPath, std::filesystem::copy_options::overwrite_existing);

        Axle::Tests::ScopedAssetTestRoot ownedAssets(temp.Path);
        auto glassAsset = std::make_shared<Material>("Glass_Tinted");
        MAT_TEST_CHECK(glassAsset->Load(glassPath, false), "Load flat Glass_Tinted.axleasset");

        // 3. Build Scene with two graph consumers having independent overrides + one flat consumer.
        Scene scene;
        auto eA = scene.CreateEntity("GraphConsumerA");
        auto& mcA = eA.AddComponent<MaterialComponent>();
        mcA.SetMaterialGraphAsset(UUID(graphDoc.Identity), graphPath.string());
        mcA.GraphInstance.Overrides["Strength"] = {MaterialValueType::Float, {0.75f}};
        mcA.GraphInstance.Overrides["Gain UV"] = {MaterialValueType::Float2, {3.5f, -1.25f}};
        mcA.GraphInstance.Overrides["Glow Color"] = {MaterialValueType::Float3, {0.25f, 0.50f, 0.85f}};
        mcA.GraphInstance.Overrides["Tint RGBA"] = {MaterialValueType::Float4, {0.9f, 0.4f, 0.2f, 0.7f}};

        auto eB = scene.CreateEntity("GraphConsumerB");
        auto& mcB = eB.AddComponent<MaterialComponent>();
        mcB.SetMaterialGraphAsset(UUID(graphDoc.Identity), graphPath.string());
        mcB.GraphInstance.Overrides["Strength"] = {MaterialValueType::Float, {0.15f}};

        auto eFlat = scene.CreateEntity("FlatGlassConsumer");
        auto& mcFlat = eFlat.AddComponent<MaterialComponent>();
        mcFlat.AssetPath = glassPath.string();
        mcFlat.SetAsset(glassAsset->GetHandle(), glassAsset);

        // Verify SceneSerializer persistence & additive schema without polluting flat materials.
        const auto scenePath = temp.Path / "GraphAndFlatScene.axlescene";
        MAT_TEST_CHECK(SceneSerializer(&scene).Serialize(scenePath), "Serialize mixed graph/flat scene");
        const std::string sceneText = FileSystem::ReadTextFile(scenePath);
        MAT_TEST_CHECK(sceneText.find("UseMaterialGraph: true") != std::string::npos, "UseMaterialGraph serialized");
        MAT_TEST_CHECK(sceneText.find("UseMaterialGraph: false") == std::string::npos, "Legacy flat materials must omit UseMaterialGraph: false");
        MAT_TEST_CHECK(sceneText.find("GraphOverride: \"Glow Color\" Float3") != std::string::npos, "Quoted GraphOverride serialized");

        // Verify malformed GraphOverride lines are rejected cleanly by ReadMaterialComponentLine.
        {
            MaterialComponent probe;
            MAT_TEST_CHECK(!ReadMaterialComponentLine(probe, "GraphOverride: \"Bad\" Vec99 1.0"), "Reject unknown override type");
            MAT_TEST_CHECK(!ReadMaterialComponentLine(probe, "GraphOverride: \"Bad\" Float3 1.0 2.0"), "Reject truncated override components");
            MAT_TEST_CHECK(!ReadMaterialComponentLine(probe, "GraphOverride: \"Bad\" Float nan"), "Reject non-finite override");
            MAT_TEST_CHECK(!ReadMaterialComponentLine(probe, "GraphOverride: \"Bad\" Float 1.0 trailing"), "Reject trailing garbage");
            MAT_TEST_CHECK(probe.GraphInstance.Overrides.empty(), "Rejected lines must not mutate Overrides");
        }

        // 4. Reload scene: graph materials must NEVER populate flat MaterialAsset via Material::Load.
        Scene scene2;
        MAT_TEST_CHECK(SceneSerializer(&scene2).Deserialize(scenePath), "Deserialize mixed graph/flat scene");
        Entity reA{}, reB{}, reFlat{};
        auto view = scene2.GetRegistry().view<TagComponent, MaterialComponent>();
        for (auto id : view) {
            const auto& tag = view.get<TagComponent>(id).Tag;
            if (tag == "GraphConsumerA") reA = {id, &scene2};
            else if (tag == "GraphConsumerB") reB = {id, &scene2};
            else if (tag == "FlatGlassConsumer") reFlat = {id, &scene2};
        }
        MAT_TEST_CHECK(reA && reB && reFlat, "All reloaded consumers must exist");
        const auto& rMcA = reA.GetComponent<MaterialComponent>();
        const auto& rMcB = reB.GetComponent<MaterialComponent>();
        const auto& rMcFlat = reFlat.GetComponent<MaterialComponent>();

        MAT_TEST_CHECK(rMcA.UseMaterialGraph && rMcA.MaterialAsset == nullptr && rMcA.MaterialHandle == UUID(graphDoc.Identity),
                       "GraphConsumerA must load cleanly without Material::Load");
        MAT_TEST_CHECK(rMcB.UseMaterialGraph && rMcB.MaterialAsset == nullptr && rMcB.MaterialHandle == UUID(graphDoc.Identity),
                       "GraphConsumerB must load cleanly without Material::Load");
        MAT_TEST_CHECK(!rMcFlat.UseMaterialGraph && rMcFlat.MaterialAsset != nullptr && rMcFlat.MaterialAsset->GetRefractionEnabled(),
                       "FlatGlassConsumer must preserve legacy Glass_Tinted behavior");

        MAT_TEST_CHECK(rMcA.GraphInstance.Overrides.size() == 4, "ConsumerA override count");
        MAT_TEST_APPROX_EQUAL(rMcA.GraphInstance.Overrides.at("Strength").Components[0], 0.75f, 1e-6f, "ConsumerA Strength");
        MAT_TEST_APPROX_EQUAL(rMcA.GraphInstance.Overrides.at("Glow Color").Components[2], 0.85f, 1e-6f, "ConsumerA Glow Color B");
        MAT_TEST_APPROX_EQUAL(rMcA.GraphInstance.Overrides.at("Tint RGBA").Components[3], 0.7f, 1e-6f, "ConsumerA Tint RGBA A");
        MAT_TEST_CHECK(rMcB.GraphInstance.Overrides.size() == 1 && !rMcB.GraphInstance.Overrides.contains("Glow Color"),
                       "ConsumerB independent overrides preserved");
        MAT_TEST_APPROX_EQUAL(rMcB.GraphInstance.Overrides.at("Strength").Components[0], 0.15f, 1e-6f, "ConsumerB Strength");

        // 5. Duplication, single-parameter reset, and ResetGraphOverridesToDefault isolation.
        auto dupA = scene2.DuplicateEntity(reA);
        MAT_TEST_CHECK(dupA && dupA.HasComponent<MaterialComponent>(), "Duplicate Graph entity");
        dupA.GetComponent<MaterialComponent>().ResetGraphOverridesToDefault();
        MAT_TEST_CHECK(dupA.GetComponent<MaterialComponent>().GraphInstance.Overrides.empty(), "Duplicate reset clears overrides");
        MAT_TEST_CHECK(reA.GetComponent<MaterialComponent>().GraphInstance.Overrides.size() == 4,
                       "Resetting duplicate must not affect ConsumerA");

        // 6. Assembly (.axle) serialize & instantiate round-trip preserving Graph + Overrides.
        eA.GetComponent<TransformComponent>().Translation = {1.0f, 0.0f, 0.0f};
        const auto asmPath = temp.Path / "GraphConsumer.axle";
        MAT_TEST_CHECK(AssemblySerializer::Serialize(asmPath, eA), "Serialize Assembly with MaterialGraph");
        const auto asmData = AssemblySerializer::LoadAssemblyData(asmPath);
        MAT_TEST_CHECK(asmData.IsValid && asmData.RootNode.HasMaterial && asmData.RootNode.Material.UseMaterialGraph &&
                       asmData.RootNode.Material.MaterialAsset == nullptr,
                       "AssemblyData preserves UseMaterialGraph without flat load");
        MAT_TEST_CHECK(asmData.RootNode.Material.GraphInstance.Overrides.size() == 4, "AssemblyData override count");
        Scene asmScene;
        auto spawned = AssemblySerializer::Deserialize(asmPath, &asmScene);
        MAT_TEST_CHECK(spawned && spawned.HasComponent<MaterialComponent>(), "Instantiate assembly with graph material");
        const auto& spawnedMat = spawned.GetComponent<MaterialComponent>();
        MAT_TEST_CHECK(spawnedMat.UseMaterialGraph && spawnedMat.MaterialAsset == nullptr &&
                       spawnedMat.GraphInstance.Overrides.size() == 4,
                       "Instantiated entity preserves UseMaterialGraph and overrides");

        // 7. ExtractRenderWorld extraction & hash invalidation on override mutation.
        reA.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
        reB.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
        RenderWorld rw1 = ExtractRenderWorld(scene2);
        MAT_TEST_CHECK(rw1.Meshes.size() == 2, "Extracted two graph meshes");
        auto findMesh = [&](const std::string& tag) -> const RenderMeshInstance* {
            for (const auto& m : rw1.Meshes) if (m.Tag == tag) return &m;
            return nullptr;
        };
        const auto* rmA1 = findMesh("GraphConsumerA");
        const auto* rmB1 = findMesh("GraphConsumerB");
        MAT_TEST_CHECK(rmA1 && rmB1, "Extracted mesh entries present");
        MAT_TEST_CHECK(rmA1->Material.UseMaterialGraph && !rmA1->Material.UseCustomShader &&
                       rmA1->Material.MaterialAsset == nullptr && rmA1->Material.RHIMaterialAsset != nullptr,
                       "Extracted Graph material metadata valid without flat MaterialAsset");
        MAT_TEST_CHECK(rmA1->Material.GraphOverrides.size() == 4 && rmB1->Material.GraphOverrides.size() == 1,
                       "Extracted independent GraphOverrides per consumer");

        // Reset one parameter on A and re-extract: hash must invalidate and reflect override removal.
        reA.GetComponent<MaterialComponent>().GraphInstance.Overrides.erase("Strength");
        RenderWorld rw2 = ExtractRenderWorld(scene2);
        const auto* rmA2 = [&]() -> const RenderMeshInstance* {
            for (const auto& m : rw2.Meshes) if (m.Tag == "GraphConsumerA") return &m;
            return nullptr;
        }();
        MAT_TEST_CHECK(rmA2 && rmA2->Material.GraphOverrides.size() == 3,
                       "Override removal must invalidate SceneExtraction cache on next extract");
        return true;
    }

} // namespace

bool RunMaterialSerializationUnitTests() {
    std::cout << "  - Running TestSandboxStarterMaterials ...\n";
    if (!TestSandboxStarterMaterials()) return false;
    std::cout << "  - Running TestGraphDocumentsCannotBeFlattened ...\n";
    if (!TestGraphDocumentsCannotBeFlattened()) return false;

    std::cout << "  - Running TestStandardMaterialPersistence ...\n";
    if (!TestStandardMaterialPersistence()) return false;

    std::cout << "  - Running TestAutomotiveMaterialPersistence ...\n";
    if (!TestAutomotiveMaterialPersistence()) return false;

    std::cout << "  - Running TestOmittedFieldsResetOnReload ...\n";
    if (!TestOmittedFieldsResetOnReload()) return false;

    std::cout << "  - Running TestTypedCustomPersistence ...\n";
    if (!TestTypedCustomPersistence()) return false;

    std::cout << "  - Running TestMaterialSynchronization ...\n";
    if (!TestMaterialSynchronization()) return false;

    std::cout << "  - Running TestCompleteM15MaterialAssetAndCodecRoundTrip ...\n";
    if (!TestCompleteM15MaterialAssetAndCodecRoundTrip()) return false;

    std::cout << "  - Running TestMaterialGraphComponentSceneAndAssemblyRoundTrip ...\n";
    if (!TestMaterialGraphComponentSceneAndAssemblyRoundTrip()) return false;

    return true;
}

