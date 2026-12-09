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
#include <Kite/RenderTransientGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/Types.hpp>
#include <Kite/VisibilityBufferData.hpp>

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

        ok &= Check(sizeof(VisResolveConstants) == 448u && kVisResolveFlagHasUnjitteredMatrices == 32u,
                    "VisResolveConstants must stay 448B with kVisResolveFlagHasUnjitteredMatrices == 32u");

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
        d.MaterialPath = "materials/decal_test.kiteasset";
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

        ok &= Check(sizeof(VisResolveConstants) == 448u && kVisResolveFlagHasUnjitteredMatrices == 32u,
                    "VisResolveConstants must stay 448B with kVisResolveFlagHasUnjitteredMatrices == 32u");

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
            v.SetJointIndices({ 0u, 0u, 0u, 0u });
            v.SetJointWeights({ 1.0f, 0.0f, 0.0f, 0.0f });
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

        ok &= Check(sizeof(VisResolveConstants) == 448u && kVisResolveFlagHasUnjitteredMatrices == 32u,
                    "VisResolveConstants must stay 448B with kVisResolveFlagHasUnjitteredMatrices == 32u");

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

        ok &= Check(sizeof(VisResolveConstants) == 448u && kVisResolveFlagHasUnjitteredMatrices == 32u,
                    "VisResolveConstants must stay 448B with kVisResolveFlagHasUnjitteredMatrices == 32u");

        return ok;
    }

    bool TestTransientAliasingAndM28PassOrder() {
        using namespace Kite;
        using namespace Kite::RHI;
        bool ok = true;

        // 1. RenderTransientGraph aliasing for M28 Stage 1 + DBuffer targets vs post-opaque targets
        {
            RenderTransientGraph tgraph;
            constexpr uint32_t kW = 1920u;
            constexpr uint32_t kH = 1080u;
            auto addTex = [&](const char* name, RHITextureFormat fmt, bool isStorage) {
                RHITextureDesc desc = isStorage
                    ? RHITextureDesc::StorageTexture2D(kW, kH, fmt, name)
                    : RHITextureDesc::RenderTarget2D(kW, kH, fmt, name);
                desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::Storage |
                             RHITextureUsage::ColorAttachment | RHITextureUsage::CopySource | RHITextureUsage::CopyDest;
                const uint64_t bpp = (fmt == RHITextureFormat::RGBA16_FLOAT) ? 8ull : 4ull;
                const uint64_t sz = static_cast<uint64_t>(kW) * static_cast<uint64_t>(kH) * bpp;
                return tgraph.AddResource({ name, RenderTransientGraph::Kind::TransientTexture, std::move(desc),
                                            { sz, 65536ull, 1ull, 0u, false }, false, true });
            };

            const auto s1Norm = addTex("Stage1GeomNormal", RHITextureFormat::RGBA16_FLOAT, false);
            const auto s1Mask = addTex("Stage1LayerMask", RHITextureFormat::R32_UINT, false);
            const auto dbCol  = addTex("DBufferBaseColor", kDBufferBaseColorFormat, true);
            const auto dbNorm = addTex("DBufferNormal", kDBufferNormalFormat, true);
            const auto dbRM   = addTex("DBufferRoughMetal", kDBufferRoughMetalWeightFormat, true);
            const auto visGB1 = addTex("VisGBuffer1", RHITextureFormat::RGBA16_FLOAT, true);
            const auto sssTmp = addTex("SSSTemp", RHITextureFormat::RGBA16_FLOAT, false);
            const auto scrStg = addTex("ScreenStorage", RHITextureFormat::RGBA16_FLOAT, true);

            auto addSeq = [&](const char* name, std::vector<RenderTransientGraph::Use> uses, uint32_t prevPass) {
                RenderTransientGraph::Pass p{};
                p.Name = name;
                p.Uses = std::move(uses);
                if (prevPass != UINT32_MAX) p.Dependencies.push_back(prevPass);
                return tgraph.AddPass(std::move(p));
            };
            using U = RenderTransientGraph::Usage;
            using A = RenderTransientGraph::Access;
            using L = RenderTransientGraph::Load;

            uint32_t p0 = addSeq("Stage1Write", {
                { s1Norm, U::ColorAttachment, A::Write, L::Clear },
                { s1Mask, U::ColorAttachment, A::Write, L::Clear }
            }, UINT32_MAX);
            uint32_t p1 = addSeq("Stage2DecalProject", {
                { s1Norm, U::ShaderResource, A::Read },
                { s1Mask, U::ShaderResource, A::Read },
                { dbCol, U::Storage, A::Write, L::None },
                { dbNorm, U::Storage, A::Write, L::None },
                { dbRM, U::Storage, A::Write, L::None }
            }, p0);
            uint32_t p2 = addSeq("Opaque", {
                { s1Norm, U::ShaderResource, A::Read },
                { s1Mask, U::ShaderResource, A::Read },
                { dbCol, U::ShaderResource, A::Read },
                { dbNorm, U::ShaderResource, A::Read },
                { dbRM, U::ShaderResource, A::Read }
            }, p1);
            uint32_t p3 = addSeq("VisMaterialEvaluate", {
                { dbCol, U::ShaderResource, A::Read },
                { dbNorm, U::ShaderResource, A::Read },
                { dbRM, U::ShaderResource, A::Read },
                { visGB1, U::Storage, A::Write, L::None }
            }, p2);
            uint32_t p4 = addSeq("VisDeferredLighting", {
                { visGB1, U::ShaderResource, A::Read }
            }, p3);
            uint32_t p5 = addSeq("SurfaceNormalPostVis", {
                { dbCol, U::ShaderResource, A::Read },
                { dbNorm, U::ShaderResource, A::Read },
                { dbRM, U::ShaderResource, A::Read }
            }, p4);
            uint32_t p6 = addSeq("SSSBlur", {
                { sssTmp, U::ColorAttachment, A::Write, L::Clear }
            }, p5);
            (void)addSeq("SSRCompute", {
                { scrStg, U::Storage, A::Write, L::None }
            }, p6);

            RenderTransientGraph::Plan plan{};
            std::string err;
            ok &= Check(tgraph.Compile(plan, RenderTransientGraph::Options{ true }, &err),
                        "M28 RenderTransientGraph::Compile with allowAlias=true must succeed");
            ok &= Check(plan.PlannedAllocationBytes < plan.UnaliasedAllocationBytes && !plan.AliasEvents.empty(),
                        "M28 allowAlias=true must reduce transient VRAM allocation vs unaliased");
            ok &= Check(plan.IgnoredAliasRequests == 0u,
                        "M28 transient targets with allowAlias=true must not report ignored alias requests");
            // Verify DBufferNormal lifetime stays live through SurfaceNormalPostVis (pass index 5)
            bool dbNormCoveredPostVis = false;
            for (const auto& lt : plan.Lifetimes) {
                if (lt.Id == dbNorm && lt.LastPass >= p5) {
                    dbNormCoveredPostVis = true;
                }
            }
            ok &= Check(dbNormCoveredPostVis,
                        "DBufferNormal lifetime must remain live through SurfaceNormalPostVis");
        }

        // 2. ValidateM28PassOrder contract coverage (two-stage Visibility, Forward-only, Bypass, and invalid orders)
        {
            using P8 = M23GraphContract::M28PassKind;
            EffectiveViewRouteDecision visDecalRoute{};
            visDecalRoute.VisibilityBufferActive = true;
            visDecalRoute.DecalRoute = EffectiveDecalRoute::NativeDBuffer;

            const std::vector<P8> validTwoStage = {
                P8::VisibilityDepthExport,
                P8::Stage1VisExtract,
                P8::PreOpaqueReceiverPrep,
                P8::GTAO,
                P8::DecalTileCull,
                P8::DecalProject,
                P8::ForwardOpaque,
                P8::VisMaterialEvaluate,
                P8::VisDeferredLighting,
                P8::MotionVectors,
                P8::MotionVectorsVisComposite,
                P8::TransparentAndRefraction,
                P8::PostProcess
            };
            std::string orderErr;
            ok &= Check(M23GraphContract::ValidateM28PassOrder(validTwoStage, visDecalRoute, orderErr),
                        "ValidateM28PassOrder must accept canonical two-stage Visibility + Decal + MotionComposite order");

            EffectiveViewRouteDecision bypassRoute{};
            bypassRoute.VisibilityBufferActive = true;
            bypassRoute.DecalRoute = EffectiveDecalRoute::BypassedIdle;
            const std::vector<P8> validBypass = {
                P8::VisibilityDepthExport,
                P8::ForwardOpaque,
                P8::VisMaterialEvaluate,
                P8::VisDeferredLighting,
                P8::MotionVectors,
                P8::MotionVectorsVisComposite,
                P8::PostProcess
            };
            ok &= Check(M23GraphContract::ValidateM28PassOrder(validBypass, bypassRoute, orderErr),
                        "ValidateM28PassOrder must accept zero-decal-bypassed Visibility order");

            const std::vector<P8> invalidMvOrder = {
                P8::VisibilityDepthExport,
                P8::Stage1VisExtract,
                P8::PreOpaqueReceiverPrep,
                P8::DecalTileCull,
                P8::DecalProject,
                P8::ForwardOpaque,
                P8::VisMaterialEvaluate,
                P8::MotionVectorsVisComposite,
                P8::MotionVectors,
                P8::VisDeferredLighting
            };
            ok &= Check(!M23GraphContract::ValidateM28PassOrder(invalidMvOrder, visDecalRoute, orderErr),
                        "ValidateM28PassOrder must reject MotionVectorsVisComposite before VisDeferredLighting/MotionVectors");

            const std::vector<P8> invalidBypassWithDecal = {
                P8::VisibilityDepthExport,
                P8::DecalTileCull,
                P8::DecalProject,
                P8::VisMaterialEvaluate,
                P8::VisDeferredLighting
            };
            ok &= Check(!M23GraphContract::ValidateM28PassOrder(invalidBypassWithDecal, bypassRoute, orderErr),
                        "ValidateM28PassOrder must reject active decal passes when DecalRoute != NativeDBuffer");
        }

        ok &= Check(sizeof(VisResolveConstants) == 448u && kVisResolveFlagHasUnjitteredMatrices == 32u,
                    "VisResolveConstants must stay 448B with kVisResolveFlagHasUnjitteredMatrices == 32u");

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
    ok &= TestTransientAliasingAndM28PassOrder();

    subsystems.ShutdownAll();

    if (!ok) {
        std::cerr << "KiteM28ContractAndPolicyTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM28ContractAndPolicyTests PASSED\n";
    return 0;
}
