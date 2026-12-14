#include <Kite/ClusterDAGData.hpp>
#include <Kite/CustomShaderInterface.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderQualityPreset.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SkeletalClusterData.hpp>
#include <Kite/SkeletalGeometryCooker.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/VSMPageCache.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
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

    bool TestVSMABIAndPagePacking() {
        using namespace Kite;
        bool ok = true;

        static_assert(sizeof(VSMViewDesc) == 192u, "VSMViewDesc must be 192 bytes");
        static_assert(sizeof(VSMReceiverConstants) == 256u, "VSMReceiverConstants must be 256 bytes");
        static_assert(sizeof(VSMMarkPagesConstants) == 128u, "VSMMarkPagesConstants must be 128 bytes");
        static_assert(sizeof(VSMTileBinRecord) == 16u, "VSMTileBinRecord must be 16 bytes");

        const uint32_t packed = VSMMakePageEntry(777u, true, true, false, true, true, VSMPagePriorityTier::DirectionalNear);
        ok &= Check(VSMGetPhysicalPageIndex(packed) == 777u, "VSMGetPhysicalPageIndex mismatch");
        ok &= Check(VSMIsPageMapped(packed) && VSMIsPageRequested(packed) &&
                    !VSMIsPageDirty(packed) && VSMIsPageValid(packed) && VSMIsPagePinned(packed),
                    "VSM page flag bit extraction mismatch");
        ok &= Check(VSMGetPagePriority(packed) == VSMPagePriorityTier::DirectionalNear,
                    "VSMGetPagePriority mismatch");

        const auto tileXY = VSMPhysicalPageToTileXY(65u, 32u);
        ok &= Check(tileXY.x == 1u && tileXY.y == 2u, "VSMPhysicalPageToTileXY mismatch");

        const auto cfg64 = ComputeVSMPhysicalPoolConfig(64u, 16384u);
        ok &= Check(cfg64.PoolDim == 4096u && cfg64.TilesPerAxis == 32u &&
                    cfg64.MaxPhysicalPages == 1024u && cfg64.PoolBytes == 64ull * 1024ull * 1024ull,
                    "ComputeVSMPhysicalPoolConfig(64 MB) must yield 4096x4096 / 1024 pages");

        const auto cfg16 = ComputeVSMPhysicalPoolConfig(16u, 16384u);
        ok &= Check(cfg16.PoolDim == 2048u && cfg16.TilesPerAxis == 16u &&
                    cfg16.MaxPhysicalPages == 256u && cfg16.PoolBytes == 16ull * 1024ull * 1024ull,
                    "ComputeVSMPhysicalPoolConfig(16 MB) must yield 2048x2048 / 256 pages");

        ok &= Check(kVSMConsumerConstantsBindPoint == 13u &&
                    kVSMConsumerPhysicalPagesBindPoint == 14u &&
                    kVSMConsumerPageTableBindPoint == 15u &&
                    kVSMConsumerViewsBindPoint == 16u,
                    "VSM consumer space2 bindings must sit at b13 / t14..t16 to avoid Vulkan collisions");

        ok &= Check(static_cast<uint32_t>(VSMFilterMode::HardPCF) == 0u &&
                    static_cast<uint32_t>(VSMFilterMode::SoftPCF) == 1u &&
                    static_cast<uint32_t>(VSMFilterMode::PCSS) == 2u &&
                    static_cast<uint32_t>(VSMFilterMode::SMRT) == 3u,
                    "VSMFilterMode numeric values must match VSMCommon.hlsli ABI");

        return ok;
    }

    bool TestBackendPolicyAndCapabilities() {
        using namespace Kite;
        using namespace Kite::RHI;
        bool ok = true;

        ok &= Check(std::string_view(BackendFeatureName(BackendFeature::VirtualShadowMaps)) == "VirtualShadowMaps",
                    "BackendFeatureName must expose VirtualShadowMaps");
        ok &= Check(std::string_view(BackendFeatureName(BackendFeature::ComputeSkeletalNanite)) == "ComputeSkeletalNanite",
                    "BackendFeatureName must expose ComputeSkeletalNanite");

        RHIDeviceCapabilities caps{};
        caps.ActiveBackend = RHIType::Vulkan;
        caps.MaxComputeWorkGroupInvocations = 1024u;
        caps.MaxTextureDimension2D = 16384u;
        caps.SupportsComputeShaders = true;
        caps.SupportsStorageTextures = true;
        caps.SupportsDescriptorSets = true;
        caps.SupportsVisibilityBufferFormats = true;
        caps.SupportsR32UIntStorageAtomics = true;
        // Explicitly disable 64-bit integer atomics and SM 6.6 to verify M29 does NOT depend on them.
        caps.SupportsShaderModel66 = false;
        caps.SupportsInt64BufferAtomics = false;
        caps.SupportsInt64ImageAtomics = false;
        caps.SupportsR64UIntStorageTexture = false;

        const auto policy = RenderBackendPolicy::FromDevice(caps);
        ok &= Check(policy.GetDecision(BackendFeature::VirtualShadowMaps).State == BackendFeatureState::Native &&
                    policy.GetPassCapabilities().VirtualShadowMaps,
                    "VirtualShadowMaps must be Native with R32_UINT storage atomics even without int64 atomics");
        ok &= Check(policy.GetDecision(BackendFeature::ComputeSkeletalNanite).State == BackendFeatureState::Native &&
                    policy.GetPassCapabilities().ComputeSkeletalNanite,
                    "ComputeSkeletalNanite must be Native without int64 atomics");

        caps.SupportsR32UIntStorageAtomics = false;
        const auto noAtomicsPolicy = RenderBackendPolicy::FromDevice(caps);
        ok &= Check(noAtomicsPolicy.GetDecision(BackendFeature::VirtualShadowMaps).State == BackendFeatureState::Fallback &&
                    !noAtomicsPolicy.GetPassCapabilities().VirtualShadowMaps,
                    "VirtualShadowMaps must fall back when SupportsR32UIntStorageAtomics is false");

        SceneRenderSettings authored{};
        authored.EnableShadows = true;
        authored.EnableVirtualShadowMaps = true;
        authored.VSMDirectionalClipmapCount = 99u;
        authored.VSMPhysicalPoolBudgetMB = 999u;
        const auto resolved = policy.ResolveSettings(authored);
        ok &= Check(resolved.EnableVirtualShadowMaps &&
                    resolved.VSMDirectionalClipmapCount == 6u &&
                    resolved.VSMPhysicalPoolBudgetMB == 256u,
                    "ResolveSettings must preserve VirtualShadowMaps on capable device and clamp budgets");

        const auto downgraded = noAtomicsPolicy.ResolveSettings(authored);
        const auto fallbacks = noAtomicsPolicy.CollectFallbacks(authored);
        ok &= Check(!downgraded.EnableVirtualShadowMaps && !fallbacks.empty(),
                    "ResolveSettings must downgrade VirtualShadowMaps when R32_UINT atomics are missing");

        return ok;
    }

    bool TestMultiViewIsolationAndPerInstanceOptIn() {
        using namespace Kite;
        using namespace Kite::RHI;
        bool ok = true;

        RHIDeviceCapabilities caps{};
        caps.ActiveBackend = RHIType::Direct3D12;
        caps.MaxComputeWorkGroupInvocations = 1024u;
        caps.MaxTextureDimension2D = 16384u;
        caps.SupportsComputeShaders = true;
        caps.SupportsStorageTextures = true;
        caps.SupportsDescriptorSets = true;
        caps.SupportsVisibilityBufferFormats = true;
        caps.SupportsR32UIntStorageAtomics = true;
        caps.IsBindlessSupported = true;
        caps.BindlessTier = 2u;
        caps.MaxDrawIndirectCount = 1024u;
        const auto policy = RenderBackendPolicy::FromDevice(caps);

        SceneRenderSettings settings{};
        settings.EnableShadows = true;
        settings.EnableVirtualShadowMaps = true;
        settings.EnableDecals = false;
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableBindlessMaterials = true;

        ViewRoutePolicyInput mainInput{};
        mainInput.ViewKind = RenderViewKind::Main;
        mainInput.HasAdmittedMeshletProducts = true;
        mainInput.HasSkeletalMeshes = true;
        mainInput.HasDeformedVertexArena = true;
        mainInput.HasIsolatedVSMState = true;
        mainInput.HasNaniteDeformationOptInSkins = true;
        const auto mainRoute = ResolveEffectiveViewRoute(policy, settings, mainInput);
        ok &= Check(mainRoute.ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps &&
                    mainRoute.ForwardDepthPrepassRequired &&
                    mainRoute.SkinningRoute == EffectiveSkinningRoute::ComputeDeformedArenaVisBuffer,
                    "Main view with decals off must enable VirtualShadowMaps + ForwardDepthPrepassRequired");

        const auto report = BuildEffectiveRouteReport(mainRoute);
        ok &= Check(report.EffectiveShadowRoute == "VirtualShadowMaps" && !report.ShadowRouteReason.empty(),
                    "BuildEffectiveRouteReport must populate EffectiveShadowRoute");

        // With decals active, ForwardDepthPrepassRequired must turn false (PreOpaqueReceiverPrep supplies depth).
        settings.EnableDecals = true;
        mainInput.ActiveDecalCount = 2u;
        const auto decalRoute = ResolveEffectiveViewRoute(policy, settings, mainInput);
        ok &= Check(decalRoute.ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps &&
                    decalRoute.DecalRoute == EffectiveDecalRoute::NativeDBuffer &&
                    !decalRoute.ForwardDepthPrepassRequired,
                    "Main view with active decals must keep ForwardDepthPrepassRequired=false");

        // Secondary views (AssetPreview, CameraPiP, Thumbnail, SubCapture, non-isolated SecondaryCamera) must route to M23 shadows.
        for (RenderViewKind kind : { RenderViewKind::AssetPreview, RenderViewKind::VFXPreview,
                                     RenderViewKind::AssemblyPreview, RenderViewKind::Thumbnail,
                                     RenderViewKind::CameraPiP }) {
            ViewRoutePolicyInput secInput = mainInput;
            secInput.ViewKind = kind;
            secInput.HasIsolatedVSMState = false;
            const auto secRoute = ResolveEffectiveViewRoute(policy, settings, secInput);
            ok &= Check(secRoute.ShadowRoute == EffectiveShadowRoute::M23CascadedAndLocal &&
                        !secRoute.ForwardDepthPrepassRequired,
                        "Secondary non-main views must isolate to M23CascadedAndLocal");
        }
        {
            ViewRoutePolicyInput subInput = mainInput;
            subInput.IsSubCapture = true;
            const auto subRoute = ResolveEffectiveViewRoute(policy, settings, subInput);
            ok &= Check(subRoute.ShadowRoute == EffectiveShadowRoute::M23CascadedAndLocal,
                        "Reflection/Planar sub-capture must isolate to M23CascadedAndLocal");
        }
        {
            ViewRoutePolicyInput secCamNoIso = mainInput;
            secCamNoIso.ViewKind = RenderViewKind::SecondaryCamera;
            secCamNoIso.HasIsolatedVSMState = false;
            ok &= Check(ResolveEffectiveViewRoute(policy, settings, secCamNoIso).ShadowRoute == EffectiveShadowRoute::M23CascadedAndLocal,
                        "Non-isolated SecondaryCamera must route to M23CascadedAndLocal");

            secCamNoIso.HasIsolatedVSMState = true;
            ok &= Check(ResolveEffectiveViewRoute(policy, settings, secCamNoIso).ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps,
                        "Isolated SecondaryCamera may route to VirtualShadowMaps");
        }

        // Per-instance skeletal opt-in check in the same view
        const auto nonOptInSkel = ClassifyMaterialVisibilityEligibility(
            mainRoute, SurfaceType::Opaque, true, false, false, false, false, false);
        const auto optInSkel = ClassifyMaterialVisibilityEligibility(
            mainRoute, SurfaceType::Opaque, true, false, false, false, false, true);
        const auto optInCutoutSkel = ClassifyMaterialVisibilityEligibility(
            mainRoute, SurfaceType::Cutout, true, false, false, false, false, true);
        ok &= Check(nonOptInSkel == MaterialVisibilityEligibility::FallbackForwardSkeletal &&
                    optInSkel == MaterialVisibilityEligibility::EligibleBuiltInOpaque &&
                    optInCutoutSkel == MaterialVisibilityEligibility::FallbackForwardSkeletal,
                    "Per-instance skeletal opt-in must gate ComputeDeformedArenaVisBuffer eligibility");

        return ok;
    }

    bool TestRootSignaturesAndM29PassOrder() {
        using namespace Kite;
        bool ok = true;

        const M23PipelineFamily families[] = {
            M23PipelineFamily::ForwardPlusOpaque,
            M23PipelineFamily::ForwardPlusTransparent,
            M23PipelineFamily::ComputeCulling,
            M23PipelineFamily::VisibilityRasterIndexed,
            M23PipelineFamily::VisibilityRasterMeshShader,
            M23PipelineFamily::VisibilityResolveCompute,
            M23PipelineFamily::ClusterLightCullingCompute,
            M23PipelineFamily::DecalTileCullCompute,
            M23PipelineFamily::DecalProjectCompute,
            M23PipelineFamily::VSMMarkPagesCompute,
            M23PipelineFamily::VSMClusterCullCompute,
            M23PipelineFamily::VSMShadowRasterSW,
            M23PipelineFamily::VSMShadowRasterHW,
            M23PipelineFamily::ComputeSkeletalSkinning
        };
        for (const auto fam : families) {
            const auto layout = BuildReferenceM23PipelineLayout(fam);
            const auto res = ValidateM23PipelineRootSignature(layout, fam);
            if (!res.Valid || res.RootDwords >= MaxD3D12RootSignatureDwords || res.DescriptorSetCount > 7u) {
                std::cerr << "[FAIL] Pipeline family " << static_cast<int>(fam)
                          << " failed Root Signature validation: " << res.Diagnostic
                          << " (dwords=" << res.RootDwords << ", sets=" << res.DescriptorSetCount << ")\n";
                ok = false;
            }
        }

        using P9 = M23GraphContract::M29PassKind;
        EffectiveViewRouteDecision vsmNoDecalRoute{};
        vsmNoDecalRoute.ShadowRoute = EffectiveShadowRoute::VirtualShadowMaps;
        vsmNoDecalRoute.DecalRoute = EffectiveDecalRoute::BypassedIdle;
        vsmNoDecalRoute.ForwardDepthPrepassRequired = true;

        std::string err;
        ok &= Check(M23GraphContract::ValidateM29PassOrder({
                        P9::VisibilityDepthExport,
                        P9::ForwardDepthPrepass,
                        P9::VSMMarkPages,
                        P9::VSMDirtyPyramid,
                        P9::VSMClusterCull,
                        P9::VSMShadowRaster,
                        P9::ForwardOpaque,
                        P9::VisMaterialEvaluate,
                        P9::VisDeferredLighting,
                        P9::PostProcess
                    }, vsmNoDecalRoute, err),
                    "ValidateM29PassOrder must accept non-decal ForwardDepthPrepass -> VSM -> Shading order");

        ok &= Check(!M23GraphContract::ValidateM29PassOrder({
                        P9::VisibilityDepthExport,
                        P9::VSMMarkPages,
                        P9::ForwardDepthPrepass,
                        P9::ForwardOpaque
                    }, vsmNoDecalRoute, err),
                    "ValidateM29PassOrder must reject VSMMarkPages before ForwardDepthPrepass");

        EffectiveViewRouteDecision vsmDecalRoute = vsmNoDecalRoute;
        vsmDecalRoute.DecalRoute = EffectiveDecalRoute::NativeDBuffer;
        vsmDecalRoute.ForwardDepthPrepassRequired = false;
        ok &= Check(M23GraphContract::ValidateM29PassOrder({
                        P9::VisibilityDepthExport,
                        P9::Stage1VisExtract,
                        P9::PreOpaqueReceiverPrep,
                        P9::VSMMarkPages,
                        P9::VSMDirtyPyramid,
                        P9::VSMClusterCull,
                        P9::VSMShadowRaster,
                        P9::ForwardOpaque,
                        P9::VisMaterialEvaluate,
                        P9::VisDeferredLighting
                    }, vsmDecalRoute, err),
                    "ValidateM29PassOrder must accept NativeDBuffer PreOpaqueReceiverPrep -> VSM -> Shading order");

        ok &= Check(!M23GraphContract::ValidateM29PassOrder({
                        P9::VisibilityDepthExport,
                        P9::ForwardDepthPrepass,
                        P9::PreOpaqueReceiverPrep,
                        P9::VSMMarkPages,
                        P9::ForwardOpaque
                    }, vsmDecalRoute, err),
                    "ValidateM29PassOrder must reject ForwardDepthPrepass when NativeDBuffer PreOpaqueReceiverPrep is active");

        return ok;
    }

    bool TestProjectBudgetsAndMemoryTelemetry() {
        using namespace Kite;
        bool ok = true;

        // ProjectCookProfileConfig round-trip + UE-style Config/ split
        auto proj = Project::CreateUntitled();
        proj->GetConfig().SelectedPlugins = { "kite.terrain" };
        proj->GetConfig().CookProfiles[0].VSMPhysicalPoolBudgetMB = 128u;
        proj->GetConfig().CookProfiles[0].SkeletalDeformedArenaBudgetMB = 48u;

        const std::filesystem::path tmpDir = std::filesystem::temp_directory_path() / "kite_m29_contract_test";
        std::filesystem::remove_all(tmpDir);
        std::filesystem::create_directories(tmpDir);
        const std::filesystem::path projFile = tmpDir / "TestM29Budgets.kiteproj";
        auto readText = [](const std::filesystem::path& p) {
            std::ifstream ifs(p, std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        };
        {
            ProjectSerializer ser(proj);
            ok &= Check(ser.Serialize(projFile), "ProjectSerializer::Serialize failed");
            const std::string descriptorText = readText(projFile);
            ok &= Check(descriptorText.find("Plugins:") != std::string::npos &&
                        descriptorText.find("kite.terrain") != std::string::npos &&
                        descriptorText.find("CookProfiles:") == std::string::npos &&
                        descriptorText.find("RenderSettings:") == std::string::npos &&
                        descriptorText.find("PhysicsSettings:") == std::string::npos &&
                        descriptorText.find("LayerNames:") == std::string::npos &&
                        descriptorText.find("LayerCollisionMatrix:") == std::string::npos,
                        ".kiteproj descriptor must keep Plugins and exclude Config/ sections");
            const std::filesystem::path engineCfg = tmpDir / "Config" / "Engine.yaml";
            const std::filesystem::path physicsCfg = tmpDir / "Config" / "Physics.yaml";
            const std::filesystem::path inputCfg = tmpDir / "Config" / "Input.yaml";
            const std::string physText = readText(physicsCfg);
            const std::string inputText = readText(inputCfg);
            ok &= Check(std::filesystem::is_regular_file(engineCfg) &&
                        readText(engineCfg).find("VSMPhysicalPoolBudgetMB: 128") != std::string::npos &&
                        std::filesystem::is_regular_file(physicsCfg) &&
                        std::filesystem::is_regular_file(inputCfg) &&
                        physText.find("PhysicsSettings:") == std::string::npos &&
                        physText.find("LayerNames:") == std::string::npos &&
                        physText.find("LayerCollisionMatrix:") == std::string::npos &&
                        inputText.find("InputBindings:") == std::string::npos,
                        "UE-style Config/{Engine,Physics,Input}.yaml must be created with sparse overrides only");
        }
        {
            auto loaded = std::make_shared<Project>();
            ProjectSerializer des(loaded);
            ok &= Check(des.Deserialize(projFile), "ProjectSerializer::Deserialize failed");
            const auto* devProf = loaded->GetConfig().FindCookProfile("Development");
            ok &= Check(devProf && devProf->VSMPhysicalPoolBudgetMB == 128u &&
                        devProf->SkeletalDeformedArenaBudgetMB == 48u &&
                        loaded->GetConfig().SelectedPlugins == std::vector<std::string>{"kite.terrain"},
                        "CookProfile budgets & SelectedPlugins must round-trip across .kiteproj + Config/Engine.yaml");
        }
        // Physics sparse Config/Physics.yaml round-trip and reset cleanup
        {
            proj->GetConfig().PhysicsSettings.ApplyScalePreset(PhysicsWorldScalePreset::OpenWorld);
            proj->GetConfig().PhysicsSettings.MaxBodies = 32768u;
            proj->GetConfig().LayerNames[3] = "FoliageTrunk";
            ok &= Check(ProjectSerializer(proj).Serialize(projFile), "Serialize with sparse Physics override failed");
            const std::filesystem::path physicsCfg = tmpDir / "Config" / "Physics.yaml";
            ok &= Check(std::filesystem::is_regular_file(physicsCfg) &&
                        readText(physicsCfg).find("MaxBodies: 32768") != std::string::npos &&
                        readText(physicsCfg).find("3: FoliageTrunk") != std::string::npos,
                        "Config/Physics.yaml must contain sparse Physics and LayerNames overrides");
            auto loadedPhys = std::make_shared<Project>();
            ok &= Check(ProjectSerializer(loadedPhys).Deserialize(projFile) &&
                        loadedPhys->GetConfig().PhysicsSettings.ScalePreset == PhysicsWorldScalePreset::OpenWorld &&
                        loadedPhys->GetConfig().PhysicsSettings.MaxBodies == 32768u &&
                        loadedPhys->GetConfig().LayerNames[3] == "FoliageTrunk",
                        "Sparse Config/Physics.yaml overrides must round-trip cleanly");
            proj->GetConfig().PhysicsSettings = ProjectPhysicsSettings{};
            proj->GetConfig().LayerNames = ProjectConfig::MakeDefaultLayerNames();
            const std::string resetPhysText = (ProjectSerializer(proj).Serialize(projFile) && std::filesystem::is_regular_file(physicsCfg))
                ? readText(physicsCfg)
                : std::string();
            ok &= Check(!resetPhysText.empty() &&
                        resetPhysText.find("PhysicsSettings:") == std::string::npos &&
                        resetPhysText.find("LayerNames:") == std::string::npos,
                        "Resetting Physics overrides back to defaults must clear PhysicsSettings/LayerNames while keeping Config/Physics.yaml");
        }
        // Negative value rejection
        {
            std::string badYaml = ProjectSerializer(proj).SerializeToString();
            const size_t pos = badYaml.find("VSMPhysicalPoolBudgetMB: 128");
            if (pos != std::string::npos) {
                badYaml.replace(pos, std::string("VSMPhysicalPoolBudgetMB: 128").size(), "VSMPhysicalPoolBudgetMB: -16");
            }
            const std::filesystem::path badFile = tmpDir / "BadM29Budgets.kiteproj";
            std::ofstream ofs(badFile, std::ios::binary);
            ofs << badYaml;
            ofs.close();
            auto badProj = std::make_shared<Project>();
            ok &= Check(!ProjectSerializer(badProj).Deserialize(badFile),
                        "Negative VSMPhysicalPoolBudgetMB must fail ProjectSerializer::Deserialize");
        }
        std::error_code ec;
        std::filesystem::remove_all(tmpDir, ec);

        // MemoryTelemetryRegistry logical breakdown isolation
        auto& mem = MemoryTelemetryRegistry::Get();
        mem.ResetForTests();
        const uint64_t physBefore = mem.GetSnapshot().TotalPhysicalBytes;
        mem.RecordAlloc(MemoryDomain::VSMPhysicalPagePool, 64ull * 1024ull * 1024ull);
        mem.RecordAlloc(MemoryDomain::TransientDeformedArena, 32ull * 1024ull * 1024ull);
        const auto snap = mem.GetSnapshot();
        ok &= Check(snap.TotalPhysicalBytes == physBefore,
                    "Logical VSM/DeformedArena domains must not inflate TotalPhysicalBytes");
        ok &= Check(mem.GetDomainStats(MemoryDomain::VSMPhysicalPagePool).CurrentBytes == 64ull * 1024ull * 1024ull &&
                    mem.GetDomainStats(MemoryDomain::TransientDeformedArena).CurrentBytes == 32ull * 1024ull * 1024ull,
                    "MemoryTelemetryRegistry must track VSMPhysicalPagePool and TransientDeformedArena bytes");
        mem.ResetForTests();

        return ok;
    }

    bool TestMaterialGraphSpace2VSMWhitelisting() {
        using namespace Kite;
        using namespace Kite::RHI;
        bool ok = true;

        RHIShaderConstantBuffer vsmCB{};
        vsmCB.Name = "VSMReceiverConstants";
        vsmCB.Space = 2u;
        vsmCB.BindPoint = 13u;
        vsmCB.Size = 256u;
        ok &= Check(IsMaterialSurfaceEngineBuffer(vsmCB),
                    "IsMaterialSurfaceEngineBuffer must accept VSMReceiverConstants at b13, space2");

        RHIShaderResourceBinding vsmCBRes{};
        vsmCBRes.Name = "VSMReceiverConstants";
        vsmCBRes.Type = RHIResourceType::ConstantBuffer;
        vsmCBRes.Space = 2u;
        vsmCBRes.BindPoint = 13u;
        vsmCBRes.BindCount = 1u;
        vsmCBRes.Stage = RHIShaderStage::Fragment;

        RHIShaderResourceBinding vsmPagesRes{};
        vsmPagesRes.Name = "u_VSMPhysicalShadowPages";
        vsmPagesRes.Type = RHIResourceType::Texture;
        vsmPagesRes.Space = 2u;
        vsmPagesRes.BindPoint = 14u;
        vsmPagesRes.BindCount = 1u;
        vsmPagesRes.TextureDimension = kRHITextureDimension2D;
        vsmPagesRes.Stage = RHIShaderStage::Fragment;

        RHIShaderResourceBinding vsmTableRes{};
        vsmTableRes.Name = "g_VSMPageTable";
        vsmTableRes.Type = RHIResourceType::StructuredBuffer;
        vsmTableRes.Space = 2u;
        vsmTableRes.BindPoint = 15u;
        vsmTableRes.BindCount = 1u;
        vsmTableRes.Stage = RHIShaderStage::Fragment;

        RHIShaderResourceBinding vsmViewsRes{};
        vsmViewsRes.Name = "g_VSMViews";
        vsmViewsRes.Type = RHIResourceType::StructuredBuffer;
        vsmViewsRes.Space = 2u;
        vsmViewsRes.BindPoint = 16u;
        vsmViewsRes.BindCount = 1u;
        vsmViewsRes.Stage = RHIShaderStage::Fragment;

        ok &= Check(IsMaterialSurfaceEngineResource(vsmCBRes) &&
                    IsMaterialSurfaceEngineResource(vsmPagesRes) &&
                    IsMaterialSurfaceEngineResource(vsmTableRes) &&
                    IsMaterialSurfaceEngineResource(vsmViewsRes),
                    "IsMaterialSurfaceEngineResource must accept VSM space2 bindings (b13, t14, t15, t16)");

        RHIShaderReflection refl{};
        refl.Format = RHIShaderFormat::SPIRV;
        refl.Stage = RHIShaderStage::Vertex;
        refl.AdditionalStages = nri::StageBits::FRAGMENT_SHADER;
        refl.VertexInputs.push_back({"POSITION", 0u, 3u});

        auto addCB = [&](const char* name, uint32_t space, uint32_t bp, uint32_t size, RHIShaderStage stage, nri::StageBits extra) {
            RHIShaderConstantBuffer cb{};
            cb.Name = name;
            cb.Space = space;
            cb.BindPoint = bp;
            cb.Size = size;
            if (std::string_view(name) == "EngineObject") {
                cb.Variables.push_back({"u_Model", 0u, 64u, RHIShaderScalarType::Float, 4u, 4u, 0u, false});
            } else if (std::string_view(name) == "EngineScene") {
                cb.Variables.push_back({"u_ViewProjection", 0u, 64u, RHIShaderScalarType::Float, 4u, 4u, 0u, false});
                cb.Variables.push_back({"u_CameraPosition", 64u, 16u, RHIShaderScalarType::Float, 1u, 4u, 0u, false});
                cb.Variables.push_back({"u_SunDirection", 80u, 16u, RHIShaderScalarType::Float, 1u, 4u, 0u, false});
                cb.Variables.push_back({"u_SunColor", 96u, 16u, RHIShaderScalarType::Float, 1u, 4u, 0u, false});
                cb.Variables.push_back({"u_Projection", 112u, 64u, RHIShaderScalarType::Float, 4u, 4u, 0u, false});
                cb.Variables.push_back({"u_SubsurfaceObjectKey", 176u, 4u, RHIShaderScalarType::Float, 1u, 1u, 0u, false});
                cb.Variables.push_back({"u_Time", 180u, 4u, RHIShaderScalarType::Float, 1u, 1u, 0u, false});
                cb.Variables.push_back({"u_PrevTime", 184u, 4u, RHIShaderScalarType::Float, 1u, 1u, 0u, false});
                cb.Variables.push_back({"u_DeltaTime", 188u, 4u, RHIShaderScalarType::Float, 1u, 1u, 0u, false});
            }
            refl.ConstantBuffers.push_back(std::move(cb));

            RHIShaderResourceBinding res{};
            res.Name = name;
            res.Type = RHIResourceType::ConstantBuffer;
            res.Space = space;
            res.BindPoint = bp;
            res.BindCount = 1u;
            res.Stage = stage;
            res.AdditionalStages = extra;
            refl.Resources.push_back(std::move(res));
        };
        auto addRes = [&](const char* name, RHIResourceType type, uint32_t space, uint32_t bp, uint32_t dim, RHIShaderStage stage) {
            RHIShaderResourceBinding res{};
            res.Name = name;
            res.Type = type;
            res.Space = space;
            res.BindPoint = bp;
            res.BindCount = 1u;
            res.TextureDimension = dim;
            res.Stage = stage;
            refl.Resources.push_back(std::move(res));
        };

        addCB("EngineObject", 0u, 0u, 64u, RHIShaderStage::Vertex, nri::StageBits{});
        addCB("EngineScene", 0u, 1u, 256u, RHIShaderStage::Vertex, nri::StageBits::FRAGMENT_SHADER);
        addCB("CascadeReceiver", 0u, 4u, 304u, RHIShaderStage::Fragment, nri::StageBits{});
        addCB("LocalShadowReceiver", 0u, 5u, 1680u, RHIShaderStage::Fragment, nri::StageBits{});
        addCB("VSMReceiverConstants", 2u, 13u, 256u, RHIShaderStage::Fragment, nri::StageBits{});

        addRes("u_BRDFLUT", RHIResourceType::Texture, 2u, 2u, kRHITextureDimension2D, RHIShaderStage::Fragment);
        addRes("u_CascadeDepth", RHIResourceType::Texture, 2u, 3u, kRHITextureDimension2DArray, RHIShaderStage::Fragment);
        addRes("u_LocalShadowDepth", RHIResourceType::Texture, 2u, 4u, kRHITextureDimension2D, RHIShaderStage::Fragment);
        addRes("u_VSMPhysicalShadowPages", RHIResourceType::Texture, 2u, 14u, kRHITextureDimension2D, RHIShaderStage::Fragment);
        addRes("g_VSMPageTable", RHIResourceType::StructuredBuffer, 2u, 15u, 0u, RHIShaderStage::Fragment);
        addRes("g_VSMViews", RHIResourceType::StructuredBuffer, 2u, 16u, 0u, RHIShaderStage::Fragment);
        addRes("u_EnvironmentSampler", RHIResourceType::Sampler, 2u, 0u, 0u, RHIShaderStage::Fragment);
        addRes("u_ShadowSampler", RHIResourceType::Sampler, 2u, 1u, 0u, RHIShaderStage::Fragment);

        std::string diag;
        ok &= Check(ValidateMaterialSurfaceEngineBuffers(refl, diag),
                    "ValidateMaterialSurfaceEngineBuffers must accept valid VSM space2 layout");
        ok &= Check(!CustomShaderInterface::HasVulkanBindingCollision(refl, diag),
                    "HasVulkanBindingCollision must report no collisions for b13 / t14..t16 in space2");

        MaterialHLSLSource src{};
        MaterialBindingPlan plan{};
        std::string key;
        MaterialGraphDiagnostic mgErr{};
        const bool buildOk = MaterialGraphProgram::BuildLayout(src, refl, plan, key, &mgErr);
        ok &= Check(buildOk,
                    ("MaterialGraphProgram::BuildLayout failed with VSM space2 bindings: " + mgErr.Message).c_str());

        auto bindlessRefl = refl;
        RHIShaderResourceBinding bindlessTex{};
        bindlessTex.Name = "g_BindlessTextures2D";
        bindlessTex.Type = RHIResourceType::Texture;
        bindlessTex.Space = 9u;
        bindlessTex.BindPoint = 2048u;
        bindlessTex.BindCount = 4096u;
        bindlessTex.TextureDimension = kRHITextureDimension2D;
        bindlessTex.Stage = RHIShaderStage::Fragment;
        bindlessRefl.Resources.push_back(bindlessTex);

        MaterialHLSLSource bindlessSrc{};
        bindlessSrc.UsesBindlessSpace9 = true;
        std::string bindlessKey;
        MaterialGraphDiagnostic bindlessErr{};
        const bool bindlessOk = MaterialGraphProgram::ValidateBindlessLayout(bindlessSrc, bindlessRefl, bindlessKey, &bindlessErr);
        ok &= Check(bindlessOk,
                    ("ValidateBindlessLayout failed with VSM space2 bindings: " + bindlessErr.Message).c_str());

        const auto autoLayout = bindlessRefl.BuildPipelineLayoutDesc(10u);
        const uint32_t rootDwords = ComputeAutoPipelineLayoutRootDwords(autoLayout);
        ok &= Check(rootDwords < 64u && autoLayout.DescriptorSets.size() <= 7u,
                    "MaterialGraph auto layout must remain < 64 DWORDs and <= 7 descriptor sets");

        // Negative tests: wrong CB size and Vulkan binding collision on b15 + t15 in space2
        auto badSizeRefl = refl;
        badSizeRefl.ConstantBuffers.back().Size = 128u;
        ok &= Check(!ValidateMaterialSurfaceEngineBuffers(badSizeRefl, diag),
                    "ValidateMaterialSurfaceEngineBuffers must reject incompatible VSMReceiverConstants size");

        auto collidingRefl = refl;
        RHIShaderConstantBuffer badCBCB{};
        badCBCB.Name = "BadCollisionCB";
        badCBCB.Space = 2u;
        badCBCB.BindPoint = 15u; // Collides with g_VSMPageTable at t15, space2 in Vulkan!
        badCBCB.Size = 64u;
        collidingRefl.ConstantBuffers.push_back(badCBCB);
        RHIShaderResourceBinding badCB{};
        badCB.Name = "BadCollisionCB";
        badCB.Type = RHIResourceType::ConstantBuffer;
        badCB.Space = 2u;
        badCB.BindPoint = 15u;
        badCB.BindCount = 1u;
        badCB.Stage = RHIShaderStage::Fragment;
        collidingRefl.Resources.push_back(badCB);
        ok &= Check(CustomShaderInterface::HasVulkanBindingCollision(collidingRefl, diag),
                    "HasVulkanBindingCollision must detect cbuffer/StructuredBuffer register collision in space2");

        return ok;
    }

    bool TestToroidalClipmapAndTieredLocalLayout() {
        using namespace Kite;
        bool ok = true;

        // 1. Toroidal wraparound including negative coordinates
        ok &= Check(WrapToroidalPageCoord({ 0, 0 }, { 0, 0 }, 128u) == glm::ivec2(0, 0) &&
                    WrapToroidalPageCoord({ -1, -1 }, { 0, 0 }, 128u) == glm::ivec2(127, 127) &&
                    WrapToroidalPageCoord({ 130, -2 }, { 5, 4 }, 128u) == glm::ivec2(7, 2),
                    "WrapToroidalPageCoord must handle positive & negative coordinates cleanly");

        // 2. Sub-page camera invariance + single-page scroll + exposed strip invalidation
        const glm::vec3 lightDir{ 0.45f, 1.0f, 0.65f };
        const float extent0 = 16.0f; // 16m / 128 pages = 0.125m per page
        const float depthRange = 300.0f;
        const auto frame0 = ComputeToroidalClipmapLevel(
            glm::dvec3(0.05, 0.02, 0.03), lightDir, 0u, extent0, depthRange, VSMClipmapPrevState{});
        ok &= Check(frame0.FullInvalidation &&
                    frame0.NewToroidalOffset == glm::ivec2(0, 0) &&
                    frame0.ViewDesc.TableLayoutAndFlags.y == kVSMDirectionalPageTableDim,
                    "Initial clipmap computation must trigger initial full invalidation with 128x128 table");

        VSMClipmapPrevState prevState{};
        prevState.OriginPages = frame0.OriginPages;
        prevState.ToroidalOffset = frame0.NewToroidalOffset;
        prevState.OriginDepthPage = frame0.OriginDepthPage;
        prevState.LightDirection = glm::vec3(frame0.ViewDesc.LightPositionOrDir);
        prevState.Valid = true;

        // Tiny sub-page translation (< 0.125m) must leave matrices & toroidal offset bit-identical
        const auto frameSubPage = ComputeToroidalClipmapLevel(
            glm::dvec3(0.051, 0.021, 0.031), lightDir, 0u, extent0, depthRange, prevState);
        ok &= Check(!frameSubPage.FullInvalidation &&
                    frameSubPage.DeltaPages == glm::ivec2(0, 0) &&
                    frameSubPage.OriginPages == frame0.OriginPages &&
                    frameSubPage.NewToroidalOffset == frame0.NewToroidalOffset &&
                    frameSubPage.ViewDesc.LightViewProjection == frame0.ViewDesc.LightViewProjection,
                    "Sub-page camera movement must leave LightViewProjection & toroidal offset unchanged");

        // Multi-meter jump (e.g., 2m along X, -1.5m along Y/Z, still within clipmap depth corridor)
        // must preserve exact toroidal wrapped page coordinates AND depth for static world points.
        const glm::vec3 staticPoint{ 1.25f, -0.5f, -1.75f };
        auto projectWrappedPageAndDepth = [&](const VSMViewDesc& view, glm::ivec2& outWrappedPage, float& outNdcZ) {
            const glm::vec4 clip = view.LightViewProjection * glm::vec4(staticPoint, 1.0f);
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            const glm::vec2 uv(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
            const int32_t dim = static_cast<int32_t>(view.TableLayoutAndFlags.y);
            const glm::ivec2 page(
                static_cast<int32_t>(std::floor(uv.x * static_cast<float>(dim))),
                static_cast<int32_t>(std::floor(uv.y * static_cast<float>(dim))));
            outWrappedPage = WrapToroidalPageCoord(
                page, glm::ivec2(view.ToroidalPageOffset.x, view.ToroidalPageOffset.y), static_cast<uint32_t>(dim));
            outNdcZ = ndc.z;
        };
        glm::ivec2 page0{}, pageScroll{};
        float z0 = 0.0f, zScroll = 0.0f;
        projectWrappedPageAndDepth(frame0.ViewDesc, page0, z0);

        const auto frameScroll = ComputeToroidalClipmapLevel(
            glm::dvec3(2.05, -1.48, -1.22), lightDir, 0u, extent0, depthRange, prevState);
        projectWrappedPageAndDepth(frameScroll.ViewDesc, pageScroll, zScroll);
        ok &= Check(!frameScroll.FullInvalidation &&
                    (frameScroll.DeltaPages.x != 0 || frameScroll.DeltaPages.y != 0) &&
                    frameScroll.NewToroidalOffset.x >= 0 && frameScroll.NewToroidalOffset.x < 128 &&
                    frameScroll.NewToroidalOffset.y >= 0 && frameScroll.NewToroidalOffset.y < 128 &&
                    page0 == pageScroll &&
                    std::abs(z0 - zScroll) < 1e-5f,
                    "In-window 3D camera scroll must preserve toroidal wrapped X/Y page coords and NDC depth");

        // Light direction rotation forces full invalidation and resets toroidal offset
        const auto frameDirFlip = ComputeToroidalClipmapLevel(
            glm::dvec3(2.05, 0.02, 0.03), glm::vec3(-0.6f, 0.8f, 0.1f), 0u, extent0, depthRange, prevState);
        ok &= Check(frameDirFlip.FullInvalidation && frameDirFlip.NewToroidalOffset == glm::ivec2(0, 0),
                    "Directional light rotation must force full invalidation");

        // 3. Tiered local light page tables (4096..512px -> 32, 16, 8, 4)
        ok &= Check(SelectLocalLightPageTableDim(700.0f) == 32u &&
                    SelectLocalLightPageTableDim(300.0f) == 16u &&
                    SelectLocalLightPageTableDim(140.0f) == 8u &&
                    SelectLocalLightPageTableDim(40.0f) == 4u &&
                    SelectLocalLightPageTableDim(700.0f, 16u) == 16u,
                    "SelectLocalLightPageTableDim must map pixel thresholds to 32/16/8/4 tiers");

        RenderWorld world{};
        RenderSpotLight nearSpot{};
        nearSpot.Position = { 0.0f, 4.0f, 0.0f };
        nearSpot.Direction = { 0.0f, -1.0f, 0.0f };
        nearSpot.Range = 24.0f;
        nearSpot.OuterAngle = 35.0f;
        nearSpot.Shadows.CastShadows = true;
        world.SpotLights.push_back(nearSpot);

        RenderPointLight farPoint{};
        farPoint.Position = { 0.0f, 2.0f, -80.0f };
        farPoint.Radius = 6.0f;
        farPoint.Shadows.CastShadows = true;
        world.PointLights.push_back(farPoint);

        PerspectiveCamera cam(45.0f, 16.0f / 9.0f, 0.1f, 500.0f);
        cam.SetPosition({ 0.0f, 2.0f, 5.0f });

        std::vector<VSMViewDesc> views;
        std::vector<VSMPagePriorityTier> priorities;
        VSMReceiverConstants recCB{};
        views.resize(4u);
        priorities.resize(4u, VSMPagePriorityTier::DirectionalMidFar);
        priorities[0] = VSMPagePriorityTier::DirectionalNear;
        for (uint32_t i = 0u; i < 4u; ++i) {
            const auto clip = ComputeToroidalClipmapLevel(
                glm::dvec3(cam.GetPosition()), lightDir, i, extent0, depthRange, VSMClipmapPrevState{});
            views[i] = clip.ViewDesc;
        }
        BuildLocalShadowViews(world, cam, 1920u, 1080u, 4u, views, recCB, priorities);
        ok &= Check(views.size() == 11u &&
                    recCB.SpotLightViewIndex[0].x == 4u &&
                    recCB.PointLightBaseViewIndex[0].x == 5u &&
                    views[4].TableLayoutAndFlags.y == 32u &&
                    views[5].TableLayoutAndFlags.y <= 16u,
                    "BuildLocalShadowViews must populate spot (1 view) and point (6 face views) with tiered tables");

        // 4. Priority-tiered physical allocation under 1,024-page saturation + LRU cache hit preservation
        std::vector<uint32_t> pageTable(kVSMPageTableMaxEntries, 0u);
        std::vector<uint32_t> reqBits(kVSMPageTableMaxEntries, 0u);
        std::vector<VSMPhysicalTileMeta> tiles(kVSMMaxPhysicalPages);

        // Pin 16 coarse fallback pages in clipmap 3 + request 20 pages in DirectionalNear clipmap 0
        views[3].TableLayoutAndFlags.w |= kVSMViewFlagPinnedFallback;
        for (uint32_t v = 0u; v < 4u; ++v) views[v].TableLayoutAndFlags.w &= ~kVSMViewFlagFullInvalidation;
        for (uint32_t k = 0u; k < 16u; ++k) {
            reqBits[views[3].TableLayoutAndFlags.x + k] = kVSMPageFlagRequested;
        }
        for (uint32_t k = 0u; k < 20u; ++k) {
            reqBits[views[0].TableLayoutAndFlags.x + k] = kVSMPageFlagRequested;
        }
        const auto s1 = AllocatePhysicalPagesPriorityTiered(kVSMMaxPhysicalPages, 1ull, views, reqBits, pageTable, tiles);
        ok &= Check(s1.OverflowPages == 0u && s1.NewlyAllocatedPages == 36u &&
                    VSMIsPageMapped(pageTable[views[0].TableLayoutAndFlags.x]) &&
                    VSMIsPagePinned(pageTable[views[3].TableLayoutAndFlags.x]),
                    "Initial directional + pinned pages must allocate cleanly within 1,024 pool");

        for (uint32_t idx = 0u; idx < kVSMPageTableMaxEntries; ++idx) {
            if (VSMIsPageMapped(pageTable[idx])) {
                pageTable[idx] = (pageTable[idx] & ~kVSMPageFlagDirty) | kVSMPageFlagValid;
            }
        }

        for (size_t vi = 4u; vi < views.size(); ++vi) {
            const uint32_t base = views[vi].TableLayoutAndFlags.x;
            const uint32_t cnt = views[vi].TableLayoutAndFlags.y * views[vi].TableLayoutAndFlags.y;
            for (uint32_t k = 0u; k < cnt; ++k) {
                if (base + k < reqBits.size()) reqBits[base + k] = kVSMPageFlagRequested;
            }
        }
        const auto s2 = AllocatePhysicalPagesPriorityTiered(kVSMMaxPhysicalPages, 2ull, views, reqBits, pageTable, tiles);
        ok &= Check(s2.AllocatedPages == kVSMMaxPhysicalPages &&
                    s2.ReusedPages >= 20u &&
                    s2.OverflowPages > 0u &&
                    VSMIsPageMapped(pageTable[views[0].TableLayoutAndFlags.x]) &&
                    VSMIsPageValid(pageTable[views[0].TableLayoutAndFlags.x]),
                    "Pool saturation must preserve higher-priority/pinned LRU pages and report overflow safely");

        return ok;
    }

    bool TestVSMPageCacheEditPlayInvalidationAndCacheHit() {
        using namespace Kite;
        bool ok = true;

        VSMPageCache cache;
        const float extent0 = 16.0f;
        const float depthRange = 256.0f;
        const glm::vec3 lightDir = glm::normalize(glm::vec3(0.35f, 1.0f, 0.45f));

        std::vector<VSMViewDesc> views(4u);
        VSMClipmapPrevState prevStates[4]{};
        auto buildViews = [&](const glm::dvec3& camPos) {
            uint32_t stripsInvalidated = 0u;
            for (uint32_t c = 0u; c < 4u; ++c) {
                const auto res = ComputeToroidalClipmapLevel(camPos, lightDir, c, extent0, depthRange, prevStates[c]);
                if (!res.FullInvalidation && (res.DeltaPages.x != 0 || res.DeltaPages.y != 0)) {
                    (void)res.DeltaPages;
                    ++stripsInvalidated;
                }
                views[c] = res.ViewDesc;
                prevStates[c].OriginPages = res.OriginPages;
                prevStates[c].ToroidalOffset = res.NewToroidalOffset;
                prevStates[c].OriginDepthPage = res.OriginDepthPage;
                prevStates[c].LightDirection = glm::vec3(res.ViewDesc.LightPositionOrDir);
                prevStates[c].Valid = true;
            }
            return stripsInvalidated;
        };
        buildViews(glm::dvec3(0.0, 1.0, 2.0));

        RenderWorld world{};
        RenderMeshInstance floor{};
        floor.EntityID = 1u;
        floor.StableUUID = 1001ull;
        floor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -1.0f, 0.0f }), { 12.0f, 0.5f, 12.0f });
        floor.PrevWorldTransform = floor.WorldTransform;
        floor.CastsShadows = true;
        world.Meshes.push_back(floor);

        RenderMeshInstance crate{};
        crate.EntityID = 2u;
        crate.StableUUID = 1002ull;
        crate.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.5f, 0.0f });
        crate.PrevWorldTransform = crate.WorldTransform;
        crate.CastsShadows = true;
        world.Meshes.push_back(crate);

        std::vector<uint32_t> pageTable(kVSMPageTableMaxEntries, 0u);
        std::vector<uint32_t> reqBits(kVSMPageTableMaxEntries, 0u);
        std::vector<VSMPhysicalTileMeta> tiles(kVSMMaxPhysicalPages);

        VSMPageCache::BuildBootstrapPageRequests(world, views, pageTable, reqBits);
        (void)cache.DiffAndInvalidate(world, views, pageTable);
        const auto a0 = AllocatePhysicalPagesPriorityTiered(kVSMMaxPhysicalPages, 1ull, views, reqBits, pageTable, tiles);
        std::vector<uint32_t> dirtyTiles;
        VSMPageCache::CollectDirtyPhysicalTiles(views, pageTable, dirtyTiles);
        ok &= Check(a0.AllocatedPages > 0u && !dirtyTiles.empty(),
                    "Initial VSM frame must allocate pages and collect dirty tiles");
        VSMPageCache::MarkDirtyPagesRasterized(views, pageTable);

        // Static frame -> rebuild views with valid prevStates (no full invalidation), expect 100% cache hit
        buildViews(glm::dvec3(0.0, 1.0, 2.0));
        const auto invStatic = cache.DiffAndInvalidate(world, views, pageTable);
        const auto aStatic = AllocatePhysicalPagesPriorityTiered(kVSMMaxPhysicalPages, 2ull, views, reqBits, pageTable, tiles);
        VSMPageCache::CollectDirtyPhysicalTiles(views, pageTable, dirtyTiles);
        ok &= Check(invStatic.InvalidatedPages == 0u && aStatic.DirtyPages == 0u &&
                    dirtyTiles.empty() && aStatic.ReusedPages == aStatic.RequestedPages,
                    "Static VSM frame must achieve 100% cache reuse and 0 dirty tiles");

        // Edit-Mode caster move (HasMotionHistory=false, only WorldTransform changes) -> must invalidate BOTH old & new AABBs
        buildViews(glm::dvec3(0.0, 1.0, 2.0));
        world.Meshes[1].WorldTransform = glm::translate(glm::mat4(1.0f), { 3.0f, 0.5f, 0.0f });
        const auto invEditMove = cache.DiffAndInvalidate(world, views, pageTable);
        ok &= Check(invEditMove.MovedOrResizedCasters == 1u && invEditMove.InvalidatedPages > 0u,
                    "Edit-Mode caster move must trigger DiffAndInvalidate");
        VSMPageCache::BuildBootstrapPageRequests(world, views, pageTable, reqBits);
        AllocatePhysicalPagesPriorityTiered(kVSMMaxPhysicalPages, 3ull, views, reqBits, pageTable, tiles);
        VSMPageCache::MarkDirtyPagesRasterized(views, pageTable);

        // Toggle CastsShadows off -> must invalidate caster footprint
        buildViews(glm::dvec3(0.0, 1.0, 2.0));
        world.Meshes[1].CastsShadows = false;
        const auto invToggle = cache.DiffAndInvalidate(world, views, pageTable);
        ok &= Check(invToggle.ToggledCasters == 1u && invToggle.InvalidatedPages > 0u,
                    "CastsShadows toggle must invalidate overlapping cached pages");
        VSMPageCache::MarkDirtyPagesRasterized(views, pageTable);

        // Re-enable CastsShadows and rasterize, then Delete caster -> must invalidate footprint
        buildViews(glm::dvec3(0.0, 1.0, 2.0));
        world.Meshes[1].CastsShadows = true;
        (void)cache.DiffAndInvalidate(world, views, pageTable);
        VSMPageCache::MarkDirtyPagesRasterized(views, pageTable);
        buildViews(glm::dvec3(0.0, 1.0, 2.0));
        world.Meshes.pop_back();
        const auto invDelete = cache.DiffAndInvalidate(world, views, pageTable);
        ok &= Check(invDelete.DeletedCasters == 1u && invDelete.InvalidatedPages > 0u,
                    "Deleted shadow caster must be tracked and invalidated cleanly");
        VSMPageCache::MarkDirtyPagesRasterized(views, pageTable);

        // VPAG upgrade invalidation + WPO dynamic invalidation
        buildViews(glm::dvec3(0.0, 1.0, 2.0));
        cache.QueueVPAGUpgradeInvalidation({ -1.0f, -1.0f, -1.0f }, { 1.0f, 1.0f, 1.0f });
        const auto invVpag = cache.DiffAndInvalidate(world, views, pageTable);
        ok &= Check(invVpag.VPAGUpgradesApplied == 1u && invVpag.InvalidatedPages > 0u,
                    "VPAG upgrade notification must invalidate overlapping cached pages");
        VSMPageCache::MarkDirtyPagesRasterized(views, pageTable);

        // Slow toroidal camera translation -> must invalidate only perimeter strip (>= 90% cache hit across active tiles)
        std::vector<uint32_t> floorReqBits(kVSMPageTableMaxEntries, 0u);
        for (uint32_t k = 0u; k < 100u; ++k) {
            const uint32_t entryIdx = views[0].TableLayoutAndFlags.x + 20u * kVSMDirectionalPageTableDim + (10u + k);
            floorReqBits[entryIdx] = kVSMPageFlagRequested;
        }
        (void)AllocatePhysicalPagesPriorityTiered(kVSMMaxPhysicalPages, 6ull, views, floorReqBits, pageTable, tiles);
        VSMPageCache::MarkDirtyPagesRasterized(views, pageTable);

        for (uint32_t c = 0u; c < 4u; ++c) {
            const auto res = ComputeToroidalClipmapLevel(
                glm::dvec3(0.25, 1.0, 2.0), lightDir, c, extent0, depthRange, prevStates[c]);
            if (!res.FullInvalidation && (res.DeltaPages.x != 0 || res.DeltaPages.y != 0)) {
                InvalidateToroidalExposedStrips(
                    res.ViewDesc.TableLayoutAndFlags.x,
                    kVSMDirectionalPageTableDim,
                    prevStates[c].ToroidalOffset,
                    res.DeltaPages,
                    pageTable,
                    tiles);
            }
            views[c] = res.ViewDesc;
        }
        const auto aTor = AllocatePhysicalPagesPriorityTiered(kVSMMaxPhysicalPages, 7ull, views, floorReqBits, pageTable, tiles);
        const float torHit = aTor.RequestedPages > 0u
            ? static_cast<float>(aTor.ReusedPages) / static_cast<float>(aTor.RequestedPages)
            : 0.0f;
        ok &= Check(torHit >= 0.90f,
                    "Slow toroidal camera scroll must preserve >= 90% cached VSM pages");

        // Multi-chunk procedural entity sharing EntityID + StableUUID with distinct SubInstanceKey
        {
            VSMPageCache chunkCache;
            std::vector<uint32_t> chunkPageTable(kVSMPageTableMaxEntries, 0u);
            std::vector<uint32_t> chunkReqBits(kVSMPageTableMaxEntries, 0u);
            std::vector<VSMPhysicalTileMeta> chunkTiles(kVSMMaxPhysicalPages);
            RenderWorld chunkWorld{};
            const float chunkX[4] = { -6.0f, -2.0f, 2.0f, 6.0f };
            for (uint32_t ci = 0u; ci < 4u; ++ci) {
                RenderMeshInstance chunk{};
                chunk.EntityID = 50u;
                chunk.StableUUID = 5050ull;
                chunk.SubInstanceKey = 101ull + ci;
                chunk.WorldTransform = glm::translate(glm::mat4(1.0f), { chunkX[ci], 0.0f, 0.0f });
                chunk.PrevWorldTransform = chunk.WorldTransform;
                chunk.CastsShadows = true;
                chunkWorld.Meshes.push_back(chunk);
            }

            VSMPageCache::BuildBootstrapPageRequests(chunkWorld, views, chunkPageTable, chunkReqBits);
            const auto invChunk0 = chunkCache.DiffAndInvalidate(chunkWorld, views, chunkPageTable);
            (void)AllocatePhysicalPagesPriorityTiered(kVSMMaxPhysicalPages, 8ull, views, chunkReqBits, chunkPageTable, chunkTiles);
            VSMPageCache::MarkDirtyPagesRasterized(views, chunkPageTable);
            ok &= Check(chunkCache.GetTrackedCasters().size() == 4u && invChunk0.SpawnedCasters == 4u,
                        "Multi-chunk entity with shared StableUUID must track all 4 SubInstanceKey casters distinctly");

            const auto invChunkStatic = chunkCache.DiffAndInvalidate(chunkWorld, views, chunkPageTable);
            ok &= Check(invChunkStatic.InvalidatedPages == 0u &&
                        invChunkStatic.MovedOrResizedCasters == 0u &&
                        invChunkStatic.SwappedCasters == 0u,
                        "Static multi-chunk entity must retain 100% VSM page cache hit rate");

            chunkWorld.Meshes[1].WorldTransform = glm::translate(glm::mat4(1.0f), { -1.25f, 0.0f, 0.0f });
            const auto invChunkMove = chunkCache.DiffAndInvalidate(chunkWorld, views, chunkPageTable);
            VSMPageCache::MarkDirtyPagesRasterized(views, chunkPageTable);
            ok &= Check(invChunkMove.MovedOrResizedCasters == 1u && invChunkMove.InvalidatedPages > 0u,
                        "Moving one procedural chunk must invalidate only the moved chunk caster");

            // Static heightmap-displaced caster (MaxDisplacementExtent > 0, MaxWPOExtent == 0) must stay cached until material changes
            auto& dispMat = chunkWorld.MaterialTable.emplace_back();
            dispMat.ContentRevision = 1ull;
            dispMat.MaxDisplacementExtent = 0.25f;
            RenderMeshInstance dispMesh{};
            dispMesh.EntityID = 60u;
            dispMesh.StableUUID = 6060ull;
            dispMesh.MaterialIndex = 0u;
            dispMesh.MaxDisplacementExtent = 0.25f;
            dispMesh.MaxWPOExtent = 0.0f;
            dispMesh.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, 2.0f });
            dispMesh.PrevWorldTransform = dispMesh.WorldTransform;
            dispMesh.CastsShadows = true;
            chunkWorld.Meshes.push_back(dispMesh);

            VSMPageCache::BuildBootstrapPageRequests(chunkWorld, views, chunkPageTable, chunkReqBits);
            (void)chunkCache.DiffAndInvalidate(chunkWorld, views, chunkPageTable);
            (void)AllocatePhysicalPagesPriorityTiered(kVSMMaxPhysicalPages, 9ull, views, chunkReqBits, chunkPageTable, chunkTiles);
            VSMPageCache::MarkDirtyPagesRasterized(views, chunkPageTable);

            const auto invDispStatic = chunkCache.DiffAndInvalidate(chunkWorld, views, chunkPageTable);
            ok &= Check(invDispStatic.InvalidatedPages == 0u && invDispStatic.MovedOrResizedCasters == 0u,
                        "Static displaced caster without WPO must not invalidate VSM pages every frame");

            chunkWorld.MaterialTable[0].ContentRevision = 2ull;
            const auto invDispMatEdit = chunkCache.DiffAndInvalidate(chunkWorld, views, chunkPageTable);
            ok &= Check(invDispMatEdit.SwappedCasters == 1u && invDispMatEdit.InvalidatedPages > 0u,
                        "Updating displaced material ContentRevision must invalidate overlapping VSM pages");
        }

        return ok;
    }

    bool TestRenderQualityPresetsAndLocalBudget() {
        using namespace Kite;
        bool ok = true;

        // 1. Quality presets populate VSM budgets and ComputeRenderQualityBudgetReport includes VSMPoolMemoryBytes
        SceneRenderSettings sLow{};
        ApplyRenderQualityPreset(sLow, RenderQualityPreset::Low);
        ok &= Check(!sLow.EnableVirtualShadowMaps &&
                    sLow.VSMDirectionalClipmapCount == 3u &&
                    sLow.VSMPhysicalPoolBudgetMB == 16u &&
                    sLow.VSMFilter == VSMFilterMode::HardPCF &&
                    sLow.VSMLocalLightMaxResolution == 1024u &&
                    DetectRenderQualityPreset(sLow) == RenderQualityPreset::Low,
                    "Low quality preset must apply and round-trip M30 Tier-C shadow budget settings");

        SceneRenderSettings sUltra{};
        ApplyRenderQualityPreset(sUltra, RenderQualityPreset::Ultra);
        ok &= Check(sUltra.EnableVirtualShadowMaps &&
                    sUltra.VSMDirectionalClipmapCount == 6u &&
                    sUltra.VSMPhysicalPoolBudgetMB == 96u &&
                    sUltra.VSMFilter == VSMFilterMode::PCSS &&
                    sUltra.VSMLocalLightMaxResolution == 4096u,
                    "Ultra quality preset must configure VSM On with 6 clipmaps, 96 MB pool, and PCSS");

        const auto budgetUltra = ComputeRenderQualityBudgetReport(1920u, 1080u, sUltra);
        const uint64_t expectedUltraPoolBytes = ComputeVSMPhysicalPoolConfig(sUltra.VSMPhysicalPoolBudgetMB).PoolBytes;
        ok &= Check(budgetUltra.VSMPoolMemoryBytes == expectedUltraPoolBytes &&
                    budgetUltra.VSMPoolMemoryBytes == 64ull * 1024ull * 1024ull &&
                    budgetUltra.TotalEstimatedBudgetBytes >= budgetUltra.VSMPoolMemoryBytes,
                    "ComputeRenderQualityBudgetReport must match ComputeVSMPhysicalPoolConfig for Ultra 96 MB budget");

        // 2. Proactive + hero-ranked local VSM budgeting under tight 256-page pool
        RenderWorld heavyWorld{};
        for (int i = 0; i < 16; ++i) {
            RenderSpotLight spot{};
            spot.Position = { -15.0f + static_cast<float>(i) * 2.0f, 3.0f, (i == 12) ? 1.5f : -35.0f };
            spot.Direction = { 0.0f, -1.0f, 0.0f };
            spot.Range = (i == 12) ? 20.0f : 8.0f;
            spot.OuterAngle = 35.0f;
            spot.Shadows.CastShadows = true;
            heavyWorld.SpotLights.push_back(spot);
        }
        for (int i = 0; i < 2; ++i) {
            RenderPointLight pt{};
            pt.Position = { (i == 0) ? 0.0f : -20.0f, 2.0f, (i == 0) ? 1.0f : -40.0f };
            pt.Radius = 10.0f;
            pt.Shadows.CastShadows = true;
            heavyWorld.PointLights.push_back(pt);
        }

        PerspectiveCamera cam(45.0f, 16.0f / 9.0f, 0.1f, 500.0f);
        cam.SetPosition({ 0.0f, 2.0f, 5.0f });

        std::vector<VSMViewDesc> views(4u);
        std::vector<VSMPagePriorityTier> prios(4u, VSMPagePriorityTier::DirectionalMidFar);
        VSMReceiverConstants recCB{};
        const glm::vec3 lightDir{ 0.45f, 1.0f, 0.65f };
        for (uint32_t c = 0u; c < 4u; ++c) {
            const auto clip = ComputeToroidalClipmapLevel(
                glm::dvec3(cam.GetPosition()), lightDir, c, 16.0f, 256.0f, VSMClipmapPrevState{});
            views[c] = clip.ViewDesc;
        }
        VSMLocalBudgetPolicy tightPolicy{};
        tightPolicy.MaxPhysicalPages = 256u;
        tightPolicy.MaxLocalVirtualDim = 4096u;
        tightPolicy.MaxActiveLocalViews = 12u; // Force candidate competition (16 + 12 = 28 > 12)
        BuildLocalShadowViews(heavyWorld, cam, 1920u, 1080u, 4u, views, recCB, prios, tightPolicy);

        bool allBoundsValid = true;
        bool allDimsSteppedDown = true;
        for (size_t vi = 4u; vi < views.size(); ++vi) {
            const uint32_t base = views[vi].TableLayoutAndFlags.x;
            const uint32_t dim = views[vi].TableLayoutAndFlags.y;
            if (dim == 0u || (base + dim * dim) > kVSMPageTableMaxEntries) {
                allBoundsValid = false;
            }
            if (dim > 8u) {
                allDimsSteppedDown = false;
            }
        }
        ok &= Check((views.size() - 4u) <= tightPolicy.MaxActiveLocalViews &&
                    recCB.SpotLightViewIndex[12 / 4u][12 % 4u] != kVSMInvalidPageIndex &&
                    allBoundsValid &&
                    allDimsSteppedDown,
                    "Tight VSMLocalBudgetPolicy must prioritize hero spot light, step down dims, and stay within page table");

        return ok;
    }

    bool TestSkeletalClusterBuilderAndCookerSCLU() {
        using namespace Kite;
        bool ok = true;

        // Build deterministic multi-submesh, multi-bone procedural SkeletalMeshData (16x16 quads = 512 tris)
        SkeletalMeshData src{};
        src.Name = "M29ProcSkel";
        constexpr uint32_t kGrid = 16u;
        src.Vertices.reserve((kGrid + 1u) * (kGrid + 1u));
        for (uint32_t y = 0u; y <= kGrid; ++y) {
            for (uint32_t x = 0u; x <= kGrid; ++x) {
                SkeletalVertex v{};
                v.Position = {
                    (static_cast<float>(x) / static_cast<float>(kGrid) - 0.5f) * 2.0f,
                    (static_cast<float>(y) / static_cast<float>(kGrid)) * 2.0f,
                    0.05f * std::sin(static_cast<float>(x + y))
                };
                v.SetNormal({ 0.0f, 0.0f, 1.0f });
                v.SetTangent({ 1.0f, 0.0f, 0.0f, 1.0f });
                v.SetTexCoord({
                    static_cast<float>(x) / static_cast<float>(kGrid),
                    static_cast<float>(y) / static_cast<float>(kGrid)
                });
                const uint32_t b0 = std::min(3u, y / 4u);
                const uint32_t b1 = std::min(3u, b0 + 1u);
                if (b0 != b1) {
                    v.SetJointIndices({ b0, b1, 0u, 0u });
                    v.SetJointWeights({ 0.75f, 0.25f, 0.0f, 0.0f });
                } else {
                    v.SetJointIndices({ b0, 0u, 0u, 0u });
                    v.SetJointWeights({ 1.0f, 0.0f, 0.0f, 0.0f });
                }
                src.Vertices.push_back(v);
            }
        }
        for (uint32_t y = 0u; y < kGrid; ++y) {
            for (uint32_t x = 0u; x < kGrid; ++x) {
                const uint32_t i0 = y * (kGrid + 1u) + x;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = i0 + (kGrid + 1u);
                const uint32_t i3 = i2 + 1u;
                src.Indices.push_back(i0); src.Indices.push_back(i1); src.Indices.push_back(i2);
                src.Indices.push_back(i1); src.Indices.push_back(i3); src.Indices.push_back(i2);
            }
        }
        const uint32_t halfIdx = static_cast<uint32_t>((src.Indices.size() / 6u) * 3u);
        src.MaterialSlots.push_back({ "slot_0", "Torso", "" });
        src.MaterialSlots.push_back({ "slot_1", "Limb", "" });
        src.Submeshes.push_back({ 0u, halfIdx, 0u });
        src.Submeshes.push_back({ halfIdx, static_cast<uint32_t>(src.Indices.size()) - halfIdx, 1u });
        for (const auto& v : src.Vertices) {
            src.BoundsMin = glm::min(src.BoundsMin, v.Position);
            src.BoundsMax = glm::max(src.BoundsMax, v.Position);
        }

        const auto clusterBuild = SkeletalGeometryCooker::BuildSkeletalClusters(src);
        ok &= Check(clusterBuild.Success && clusterBuild.Data.IsValid(),
                    "SkeletalGeometryCooker::BuildSkeletalClusters must succeed and produce valid SCLU data");
        ok &= Check(clusterBuild.Data.Clusters.size() >= 5u &&
                    clusterBuild.Data.BVHNodes.size() >= 1u &&
                    clusterBuild.Data.SourceVertexCount == src.Vertices.size() &&
                    clusterBuild.Data.SourceIndexCount == src.Indices.size(),
                    "Built SCLU must emit >= 5 clusters + 4-way CBVH referencing canonical vertices");

        uint32_t totalTris = 0u;
        bool clusterBoundsValid = true;
        for (const auto& c : clusterBuild.Data.Clusters) {
            if (c.VertexAndTriRange.y < 3u || c.VertexAndTriRange.y > kSkeletalClusterMaxVertices ||
                c.VertexAndTriRange.w == 0u || c.VertexAndTriRange.w > kSkeletalClusterMaxTriangles ||
                c.BoneAndMaterialRange.y == 0u) {
                clusterBoundsValid = false;
            }
            totalTris += c.VertexAndTriRange.w;
        }
        ok &= Check(clusterBoundsValid && totalTris == (src.Indices.size() / 3u),
                    "All SCLU clusters must obey <=64v / <=126t, track active bones, and partition all triangles");

        // GPU blob packing must be 100% bit-deterministic & 16-byte aligned
        std::vector<uint8_t> blobA, blobB;
        std::string err;
        ok &= Check(SkeletalClusterBuilder::PackGPUBlob(clusterBuild.Data, blobA, &err) &&
                    SkeletalClusterBuilder::PackGPUBlob(clusterBuild.Data, blobB, &err) &&
                    blobA == blobB && blobA.size() >= sizeof(SkeletalClusterGPUHeader),
                    "PackGPUBlob must be deterministic and cover header + cluster buffers");
        SkeletalClusterGPUHeader gpuHdr{};
        std::memcpy(&gpuHdr, blobA.data(), sizeof(gpuHdr));
        ok &= Check(gpuHdr.Magic == kSkeletalClusterGPUMagic &&
                    gpuHdr.ClusterCount == clusterBuild.Data.Clusters.size() &&
                    (gpuHdr.DescriptorsByteOffset % 16u) == 0u &&
                    (gpuHdr.VertexIndicesByteOffset % 16u) == 0u &&
                    (gpuHdr.LocalTrianglesByteOffset % 16u) == 0u &&
                    (gpuHdr.ActiveBonesByteOffset % 16u) == 0u &&
                    (gpuHdr.BVHNodesByteOffset % 16u) == 0u &&
                    (gpuHdr.BVHClusterIndicesByteOffset % 16u) == 0u &&
                    gpuHdr.TotalBlobBytes == blobA.size(),
                    "SkeletalClusterGPUHeader must expose 'SCLU' magic and 16-byte aligned section offsets");

        // Cooker KTDC v3 serialization + zero vertex duplication decode round-trip
        SkeletalGeometryCookRequest cookReq{};
        cookReq.GenerateNaniteClusters = true;
        const SHA256Digest productKey = SkeletalGeometryCooker::ComputeSkeletalMeshProductKey(
            42ull, "Characters/M29ProcSkel.ksm", {}, {}, {}, cookReq.LODProfile, false, true);
        const SHA256Digest noClusterKey = SkeletalGeometryCooker::ComputeSkeletalMeshProductKey(
            42ull, "Characters/M29ProcSkel.ksm", {}, {}, {}, cookReq.LODProfile, false, false);
        ok &= Check(productKey != noClusterKey,
                    "ComputeSkeletalMeshProductKey must distinguish generateClusters=true vs false");

        std::vector<uint8_t> ktdcBytes;
        SkeletalClusterData cookedClusters{};
        ok &= Check(SkeletalGeometryCooker::CookSkeletalMeshBinary(
                        src, "rig_sig_m29", productKey, cookReq, false, ktdcBytes, err, nullptr, &cookedClusters),
                    "CookSkeletalMeshBinary with GenerateNaniteClusters=true must succeed");

        SkeletalMeshData decoded{};
        std::string decodedSig;
        ok &= Check(AnimationAssetCodec::DecodeGeometry(ktdcBytes, decoded, &decodedSig, &err, "rig_sig_m29"),
                    "AnimationAssetCodec::DecodeGeometry must decode KTDC SKLG container with SCLU");
        ok &= Check(decoded.Vertices.size() == src.Vertices.size() &&
                    decoded.ClusterData != nullptr &&
                    *decoded.ClusterData == clusterBuild.Data,
                    "Decoded SKLG SCLU must round-trip without duplicating canonical SkeletalVertex storage");

        const auto skelMesh = SkeletalMesh::Create(decoded, &err);
        ok &= Check(skelMesh != nullptr && skelMesh->HasClusterData() &&
                    skelMesh->GetClusterData()->Clusters.size() == clusterBuild.Data.Clusters.size(),
                    "SkeletalMesh::Create must preserve cooked ClusterData");

        // Corrupt SCLU section must recover gracefully without invalidating BASE skeletal mesh load
        SectionedBinaryReader ktdcReader;
        ok &= Check(ktdcReader.Parse(ktdcBytes, kSkeletalGeometryKTDCDomain, &err),
                    "SectionedBinaryReader must parse SKLG KTDC bytes");
        const auto* scluEntry = ktdcReader.FindSection(kSkeletalClusterSectionFourCC);
        ok &= Check(scluEntry != nullptr &&
                    (scluEntry->SectionFlags & KTDC_SECTION_OPTIONAL_FALLBACK) != 0u,
                    "SCLU section must be marked KTDC_SECTION_OPTIONAL_FALLBACK");
        if (scluEntry != nullptr && scluEntry->Offset64 + scluEntry->Size64 <= ktdcBytes.size()) {
            std::vector<uint8_t> corruptKtdc = ktdcBytes;
            corruptKtdc[static_cast<size_t>(scluEntry->Offset64) + 12u] ^= 0xFFu;
            SkeletalMeshData recovered{};
            ok &= Check(AnimationAssetCodec::DecodeGeometry(corruptKtdc, recovered, nullptr, &err, "rig_sig_m29") &&
                        recovered.ClusterData == nullptr &&
                        !recovered.ClusterDiagnostic.empty(),
                        "Corrupt optional SCLU section must gracefully fall back without breaking BASE skeletal mesh");
        }

        ok &= Check(kGPUInstanceFlagDeformedArena == 8192u &&
                    kSelectedClusterFlagDeformedArena == 16u &&
                    kVisMaterialFlagDeformedArena == 4096u,
                    "M29 deformed arena ABI flags must match HLSL constants");

        return ok;
    }

} // namespace

int main() {
    bool ok = true;
    ok &= TestVSMABIAndPagePacking();
    ok &= TestBackendPolicyAndCapabilities();
    ok &= TestMultiViewIsolationAndPerInstanceOptIn();
    ok &= TestRootSignaturesAndM29PassOrder();
    ok &= TestProjectBudgetsAndMemoryTelemetry();
    ok &= TestMaterialGraphSpace2VSMWhitelisting();
    ok &= TestToroidalClipmapAndTieredLocalLayout();
    ok &= TestVSMPageCacheEditPlayInvalidationAndCacheHit();
    ok &= TestRenderQualityPresetsAndLocalBudget();
    ok &= TestSkeletalClusterBuilderAndCookerSCLU();
    if (!ok) {
        std::cerr << "KiteM29ContractAndPolicyTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM29ContractAndPolicyTests PASSED\n";
    return 0;
}
