#include <Kite/AnimationComponents.hpp>
#include <Kite/Bone.hpp>
#include <Kite/ComponentCodec.hpp>
#include <Kite/Components.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/PropertyReflection.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/Types.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    bool Check(bool condition, const char* message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    bool ApproxEq(float a, float b, float eps = 1e-4f) {
        return std::abs(a - b) <= eps;
    }

    bool TestDecalTypesAndGPUPacking() {
        using namespace Kite;
        bool ok = true;

        static_assert(sizeof(GPUDecalVolume) == 160, "GPUDecalVolume must be 160 bytes");
        static_assert(sizeof(DecalPassConstants) == 256, "DecalPassConstants must be 256 bytes");

        ok &= Check(static_cast<uint32_t>(DecalChannelMask::BaseColor) == 1u, "BaseColor bit must be 1");
        ok &= Check(static_cast<uint32_t>(DecalChannelMask::Normal) == 2u, "Normal bit must be 2");
        ok &= Check(static_cast<uint32_t>(DecalChannelMask::Roughness) == 4u, "Roughness bit must be 4");
        ok &= Check(static_cast<uint32_t>(DecalChannelMask::Metallic) == 8u, "Metallic bit must be 8");
        ok &= Check(static_cast<uint32_t>(DecalChannelMask::All) == 15u, "All mask must be 15");

        const DecalChannelMask roughOnly = DecalChannelMask::Roughness;
        ok &= Check(HasDecalChannel(roughOnly, DecalChannelMask::Roughness) &&
                    !HasDecalChannel(roughOnly, DecalChannelMask::Metallic),
                    "Roughness channel must not imply Metallic");
        ok &= Check(DecalChannelMaskToString(DecalChannelMask::Metallic) == "Metallic",
                    "DecalChannelMaskToString(Metallic) mismatch");
        ok &= Check(DecalChannelMaskToString(DecalChannelMask::Roughness | DecalChannelMask::Metallic) == "Roughness|Metallic",
                    "DecalChannelMaskToString(Roughness|Metallic) mismatch");
        ok &= Check(StringToDecalChannelMask("Roughness|Metallic") == (DecalChannelMask::Roughness | DecalChannelMask::Metallic),
                    "StringToDecalChannelMask must round-trip Metallic");
        ok &= Check(StringToDecalChannelMask("All") == DecalChannelMask::All,
                    "StringToDecalChannelMask('All') must equal 0xF");

        // SanitizeDecalVolumeComponent clamping for both Priority and SortOrder
        DecalVolumeComponent dvc{};
        dvc.Priority = 99999;
        dvc.SortOrder = -99999;
        dvc.RoughnessOverride = 0.0f;
        dvc.MetallicOverride = 2.0f;
        SanitizeDecalVolumeComponent(dvc);
        ok &= Check(dvc.Priority == 32767 && dvc.SortOrder == -32768,
                    "SanitizeDecalVolumeComponent must clamp both Priority and SortOrder to [-32768, 32767]");
        ok &= Check(ApproxEq(dvc.RoughnessOverride, 0.04f) && ApproxEq(dvc.MetallicOverride, 1.0f),
                    "SanitizeDecalVolumeComponent must clamp RoughnessOverride and MetallicOverride");

        // Unified EffectiveSortOrder
        ok &= Check(GetEffectiveDecalSortOrder(5, 100) == 5,
                    "Non-zero Priority must override SortOrder");
        ok &= Check(GetEffectiveDecalSortOrder(0, -12) == -12,
                    "Zero Priority must fall back to SortOrder");
        ok &= Check(ComputeEffectiveDecalSortOrder(0, 42) == 42 &&
                    ComputeEffectiveDecalSortOrder(-7, 42) == -7,
                    "ComputeEffectiveDecalSortOrder must match Scene helper");

        // PackDecalGPUFlags bit layout
        const uint32_t packed = PackDecalGPUFlags(
            DecalChannelMask::BaseColor | DecalChannelMask::Metallic,
            DecalNormalBlendMode::LinearBlend,
            -10,
            false,
            true,
            true,
            true);
        ok &= Check((packed & 0xFu) == (1u | 8u), "Packed bits 0..3 must hold 4-bit ChannelMask");
        ok &= Check(((packed >> 4u) & 0x1u) == 1u, "Packed bit 4 must hold NormalBlendMode");
        ok &= Check(((packed >> 5u) & 0x1u) == 0u, "Packed bit 5 must hold AffectStaticMeshes=false");
        ok &= Check(((packed >> 6u) & 0x1u) == 1u, "Packed bit 6 must hold AffectSkeletalMeshes=true");
        ok &= Check(((packed >> 7u) & 0x1u) == 1u, "Packed bit 7 must hold OverrideRoughness=true");
        ok &= Check(((packed >> 8u) & 0x1u) == 1u, "Packed bit 8 must hold OverrideMetallic=true");
        const int32_t unpackedOrder = static_cast<int32_t>((packed >> 16u) & 0xFFFFu) - 32768;
        ok &= Check(unpackedOrder == -10, "Packed bits 16..31 must encode biased EffectiveSortOrder");

        // SelectHighestPriorityViewDecals deterministic retention
        std::vector<DecalViewCandidateRank> cands = {
            { 0u, 1, 10.0f, 100u },
            { 1u, 5, 50.0f, 200u },
            { 2u, 5, 5.0f,  300u },
            { 3u, 5, 5.0f,  150u }
        };
        DecalOverflowTelemetry tele{};
        const auto selected = SelectHighestPriorityViewDecals(cands, 2u, &tele);
        ok &= Check(selected.size() == 2u && selected[0] == 3u && selected[1] == 2u,
                    "SelectHighestPriorityViewDecals must keep highest SortOrder then closest then lowest StableKey");
        ok &= Check(tele.ActiveViewDecals == 2u && tele.OmittedViewDecals == 2u,
                    "SelectHighestPriorityViewDecals must report overflow telemetry");

        return ok;
    }

    bool TestDecalReflectionAndSerialization() {
        using namespace Kite;
        bool ok = true;

        Scene srcScene;
        const TypeDescriptor* desc = ReflectionRegistry::Get().FindType("DecalVolumeComponent");
        ok &= Check(desc != nullptr, "DecalVolumeComponent TypeDescriptor must be registered");
        if (!desc) return false;

        auto hasProp = [&](std::string_view name) {
            return std::any_of(desc->Properties.begin(), desc->Properties.end(),
                [&](const PropertyMeta& p) { return p.Name == name; });
        };
        ok &= Check(hasProp("OverrideRoughness") && hasProp("OverrideMetallic") &&
                    hasProp("RoughnessOverride") && hasProp("MetallicOverride") &&
                    hasProp("ChannelMask") && hasProp("AffectStaticMeshes") && hasProp("AffectSkeletalMeshes"),
                    "DecalVolumeComponent reflection descriptor must expose all M28-D0.1 properties");

        auto e = srcScene.CreateEntity("DecalTest");
        auto& d = e.AddComponent<DecalVolumeComponent>();
        d.MaterialPath = "materials/decal_test.kitemat";
        d.Priority = 12;
        d.SortOrder = -3;
        d.ChannelMask = DecalChannelMask::Roughness | DecalChannelMask::Metallic;
        d.NormalBlendMode = DecalNormalBlendMode::LinearBlend;
        d.OverrideRoughness = true;
        d.RoughnessOverride = 0.82f;
        d.OverrideMetallic = true;
        d.MetallicOverride = 0.91f;
        d.AffectStaticMeshes = false;
        d.AffectSkeletalMeshes = true;
        d.LayerMask = 0x0000000Cu;

        const std::string yaml = SceneSerializer(&srcScene).SerializeToString();
        Scene dstScene;
        ok &= Check(SceneSerializer(&dstScene).DeserializeFromString(yaml),
                    "SceneSerializer must deserialize DecalVolumeComponent");
        auto dstEnt = dstScene.GetEntityByUUID(e.GetUUID());
        ok &= Check(dstEnt && dstEnt.HasComponent<DecalVolumeComponent>(),
                    "Deserialized entity must retain DecalVolumeComponent");
        if (dstEnt && dstEnt.HasComponent<DecalVolumeComponent>()) {
            const auto& rd = dstEnt.GetComponent<DecalVolumeComponent>();
            ok &= Check(rd.ChannelMask == (DecalChannelMask::Roughness | DecalChannelMask::Metallic),
                        "Round-trip must preserve Metallic ChannelMask");
            ok &= Check(rd.OverrideRoughness && ApproxEq(rd.RoughnessOverride, 0.82f) &&
                        rd.OverrideMetallic && ApproxEq(rd.MetallicOverride, 0.91f),
                        "Round-trip must preserve OverrideRoughness and OverrideMetallic");
            ok &= Check(!rd.AffectStaticMeshes && rd.AffectSkeletalMeshes &&
                        rd.Priority == 12 && rd.SortOrder == -3 && rd.LayerMask == 0x0000000Cu,
                        "Round-trip must preserve receiver class toggles, Priority/SortOrder, and LayerMask");
        }

        return ok;
    }

    bool TestSceneExtractionLayerAndSortMasks() {
        using namespace Kite;
        bool ok = true;

        auto skeleton = std::make_shared<Skeleton>("TestSkel");
        Bone rootBone;
        rootBone.ID = 0;
        rootBone.Name = "Root";
        rootBone.ParentID = -1;
        skeleton->AddBone(rootBone);
        skeleton->RebuildDerivedData();

        SkeletalMeshData skelData{};
        skelData.Name = "TriSkel";
        skelData.SkeletonRef = skeleton;
        skelData.Vertices.resize(3);
        skelData.Vertices[0].Position = { 0.0f, 0.0f, 0.0f };
        skelData.Vertices[1].Position = { 1.0f, 0.0f, 0.0f };
        skelData.Vertices[2].Position = { 0.0f, 1.0f, 0.0f };
        for (auto& v : skelData.Vertices) {
            v.JointIndices = { 0u, 0u, 0u, 0u };
            v.JointWeights = { 1.0f, 0.0f, 0.0f, 0.0f };
        }
        skelData.Indices = { 0u, 1u, 2u };
        skelData.Submeshes = { { 0u, 3u, 0u } };
        skelData.MaterialSlots = { { "0", "Default", "" } };
        skelData.BoundsMin = { 0.0f, 0.0f, 0.0f };
        skelData.BoundsMax = { 1.0f, 1.0f, 0.0f };
        std::string skelErr;
        auto skelMesh = SkeletalMesh::Create(std::move(skelData), &skelErr);
        ok &= Check(skelMesh != nullptr, "CPU SkeletalMesh::Create must succeed for SceneExtraction test");
        if (!skelMesh) return false;

        Scene scene;
        auto staticEnt = scene.CreateEntity("StaticLayer3");
        staticEnt.AddComponent<LayerComponent>().Layer = 3u;
        auto& sm = staticEnt.AddComponent<MeshInstance3D>();
        sm.AssetPath = "builtin://cube";
        sm.ReceiveDecals = true;
        sm.DecalReceiverMask = 0xFFFFFFFFu;

        auto staticDisabledEnt = scene.CreateEntity("StaticNoDecals");
        staticDisabledEnt.AddComponent<LayerComponent>().Layer = 3u;
        auto& smOff = staticDisabledEnt.AddComponent<MeshInstance3D>();
        smOff.AssetPath = "builtin://cube";
        smOff.ReceiveDecals = false;
        smOff.DecalReceiverMask = 0xFFFFFFFFu;

        auto skelEnt = scene.CreateEntity("SkinnedLayer5");
        skelEnt.AddComponent<LayerComponent>().Layer = 5u;
        auto& sk = skelEnt.AddComponent<SkeletalMeshComponent>();
        sk.Mesh = skelMesh;
        sk.ReceiveDecals = true;
        sk.DecalReceiverMask = (1u << 5u) | (1u << 1u);

        auto dLow = scene.CreateEntity("DecalLow");
        auto& dl = dLow.AddComponent<DecalVolumeComponent>();
        dl.Priority = 0;
        dl.SortOrder = 20;

        auto dHigh = scene.CreateEntity("DecalHigh");
        auto& dh = dHigh.AddComponent<DecalVolumeComponent>();
        dh.Priority = 10; // EffectiveSortOrder = 10 < 20, so dHigh draws before dLow in ascending order
        dh.SortOrder = 99;
        dh.OverrideRoughness = true;
        dh.OverrideMetallic = true;

        SceneExtractionOptions opts{};
        opts.ResolveResources = false;
        const RenderWorld world = ExtractRenderWorld(scene, opts);

        bool foundStatic3 = false, foundStaticOff = false, foundSkinned5 = false;
        for (const auto& m : world.Meshes) {
            if (m.EntityID == static_cast<uint32_t>(static_cast<entt::entity>(staticEnt))) {
                foundStatic3 = true;
                ok &= Check(m.DecalReceiverMask == (1u << 3u),
                            "Static MeshInstance3D DecalReceiverMask must be masked by M17 LayerComponent bit (1 << 3)");
            } else if (m.EntityID == static_cast<uint32_t>(static_cast<entt::entity>(staticDisabledEnt))) {
                foundStaticOff = true;
                ok &= Check(m.DecalReceiverMask == 0u,
                            "ReceiveDecals=false static mesh must yield DecalReceiverMask=0");
            }
        }
        for (const auto& s : world.Skins) {
            if (s.EntityID == static_cast<uint32_t>(static_cast<entt::entity>(skelEnt))) {
                foundSkinned5 = true;
                ok &= Check(s.DecalReceiverMask == (1u << 5u),
                            "SkeletalMeshComponent DecalReceiverMask must be ANDed with M17 LayerComponent bit (1 << 5)");
            }
        }
        ok &= Check(foundStatic3 && foundStaticOff && foundSkinned5,
                    "SceneExtraction must extract both static and skeletal test entities");
        ok &= Check(world.Decals.size() == 2u, "SceneExtraction must extract 2 decals");
        if (world.Decals.size() == 2u) {
            ok &= Check(GetEffectiveDecalSortOrder(world.Decals[0].Priority, world.Decals[0].SortOrder) == 10 &&
                        GetEffectiveDecalSortOrder(world.Decals[1].Priority, world.Decals[1].SortOrder) == 20,
                        "ExtractRenderWorld must sort decals by unified EffectiveSortOrder");
            ok &= Check(world.Decals[0].OverrideRoughness && world.Decals[0].OverrideMetallic,
                        "ExtractRenderWorld must propagate OverrideRoughness and OverrideMetallic");
        }

        return ok;
    }

    bool TestDecalMaterialEligibilityAndRootSignatures() {
        using namespace Kite;
        bool ok = true;

        // Valid flat MaterialAsset YAML
        const char* validFlatMat =
            "MaterialAsset:\n"
            "  AlbedoColor: [0.8, 0.2, 0.1, 0.9]\n"
            "  Roughness: 0.35\n"
            "  Metallic: 0.75\n";
        DecalMaterialEligibility eligValid{};
        MaterialGraphDiagnostic diagValid{};
        ok &= Check(MaterialGraphHLSL::ValidateDecalMaterialEligibility(validFlatMat, eligValid, &diagValid),
                    "Flat PBR MaterialAsset must be decal-eligible");
        ok &= Check(eligValid.Eligible, "Flat PBR MaterialAsset eligibility flag must be true");

        DecalExtractedMaterialRecord rec{};
        ok &= Check(MaterialGraphProgram::ExtractDecalMaterialRecord(validFlatMat, rec, &diagValid),
                    "ExtractDecalMaterialRecord must extract flat PBR MaterialAsset");
        ok &= Check(ApproxEq(rec.BindlessRecord.BaseColor.r, 0.8f) &&
                    ApproxEq(rec.BindlessRecord.PBRParams.x, 0.35f) &&
                    ApproxEq(rec.BindlessRecord.PBRParams.y, 0.75f),
                    "Extracted GPUBindlessMaterialRecord must match authored PBR params");

        // Invalid procedural / custom-node MaterialGraph
        MaterialGraphDocument invalidGraph{};
        invalidGraph.Name = "IneligibleTimeGraph";
        invalidGraph.SurfaceType = "Transparent";
        MaterialGraphDiagnostic mgErr;
        DecalMaterialEligibility eligInvalid{};
        ok &= Check(!MaterialGraphHLSL::ValidateDecalMaterialEligibility(invalidGraph, eligInvalid, &mgErr),
                    "Transparent MaterialGraph without PBRMasterOutput must fail decal eligibility");
        ok &= Check(!eligInvalid.Eligible && !eligInvalid.DiagnosticCode.empty(),
                    "Failed decal material eligibility must emit a clear DiagnosticCode");

        // Verify all M23/M26/M28 pipeline family Root Signatures stay strictly < 64 DWORDs and <= 7 sets
        const M23PipelineFamily families[] = {
            M23PipelineFamily::ForwardPlusOpaque,
            M23PipelineFamily::ForwardPlusTransparent,
            M23PipelineFamily::VisibilityRasterIndexed,
            M23PipelineFamily::VisibilityRasterMeshShader,
            M23PipelineFamily::VisibilityResolveCompute,
            M23PipelineFamily::DecalTileCullCompute,
            M23PipelineFamily::DecalProjectCompute
        };
        for (const auto fam : families) {
            const auto layout = BuildReferenceM23PipelineLayout(fam);
            const auto res = ValidateM23PipelineRootSignature(layout, fam);
            ok &= Check(res.Valid && res.RootDwords <= MaxD3D12RootSignatureDwords && res.DescriptorSetCount <= 7u,
                        "Reference pipeline layout must stay within D3D12 64-DWORD and 7-set limits");
        }

        return ok;
    }

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }
    (void)Kite::ComponentCodecRegistry::Get();

    bool ok = true;
    ok &= TestDecalTypesAndGPUPacking();
    ok &= TestDecalReflectionAndSerialization();
    ok &= TestSceneExtractionLayerAndSortMasks();
    ok &= TestDecalMaterialEligibilityAndRootSignatures();

    subsystems.ShutdownAll();

    if (!ok) {
        std::cerr << "KiteM28ContractAndPolicyTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM28ContractAndPolicyTests PASSED\n";
    return 0;
}
