#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/VirtualShadowMapData.hpp>

#include <cmath>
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

        // ProjectCookProfileConfig round-trip
        auto proj = Project::CreateUntitled();
        proj->GetConfig().CookProfiles[0].VSMPhysicalPoolBudgetMB = 128u;
        proj->GetConfig().CookProfiles[0].SkeletalDeformedArenaBudgetMB = 48u;

        const std::filesystem::path tmpDir = std::filesystem::temp_directory_path() / "kite_m29_contract_test";
        std::filesystem::create_directories(tmpDir);
        const std::filesystem::path projFile = tmpDir / "TestM29Budgets.kiteproj";
        {
            ProjectSerializer ser(proj);
            ok &= Check(ser.Serialize(projFile), "ProjectSerializer::Serialize failed");
        }
        {
            auto loaded = std::make_shared<Project>();
            ProjectSerializer des(loaded);
            ok &= Check(des.Deserialize(projFile), "ProjectSerializer::Deserialize failed");
            const auto* devProf = loaded->GetConfig().FindCookProfile("Development");
            ok &= Check(devProf && devProf->VSMPhysicalPoolBudgetMB == 128u &&
                        devProf->SkeletalDeformedArenaBudgetMB == 48u,
                        "CookProfile VSMPhysicalPoolBudgetMB & SkeletalDeformedArenaBudgetMB must round-trip");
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

} // namespace

int main() {
    bool ok = true;
    ok &= TestVSMABIAndPagePacking();
    ok &= TestBackendPolicyAndCapabilities();
    ok &= TestMultiViewIsolationAndPerInstanceOptIn();
    ok &= TestRootSignaturesAndM29PassOrder();
    ok &= TestProjectBudgetsAndMemoryTelemetry();
    if (!ok) {
        std::cerr << "KiteM29ContractAndPolicyTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM29ContractAndPolicyTests PASSED\n";
    return 0;
}
