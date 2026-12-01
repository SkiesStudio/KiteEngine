#include "RenderTestCommon.hpp"
#include <Axle/GeometryVisibilityPolicy.hpp>
#include <Axle/RenderBackendPolicy.hpp>
#include <Axle/RenderCapabilities.hpp>
#include <Axle/RenderGraph.hpp>
#include <Axle/RenderPass.hpp>
#include <array>
#include <iostream>

using namespace Axle;

bool RunM23A1CapabilityAndGraphContractUnitTests() {
    std::cout << "[M23-A1] Running capability, space0..space9 ABI, view route, and RenderGraph contract tests...\n";

    // 1. RendererCapabilities and independent BackendFeature capability axes (C23-11.1)
    {
        const auto d3dCaps = QueryRendererCapabilities(RendererBackendType::ModernRHI_D3D12);
        const auto vkCaps = QueryRendererCapabilities(RendererBackendType::ModernRHI_Vulkan);
        const auto glCaps = QueryRendererCapabilities(RendererBackendType::OpenGL_Compatibility);
        RENDER_CHECK(d3dCaps.SupportsIndexedIndirect && d3dCaps.SupportsDrawIndirectCount &&
                     d3dCaps.SupportsVisibilityBuffer && d3dCaps.SupportsBindlessMaterials &&
                     d3dCaps.SupportsClusteredLighting && !d3dCaps.SupportsMeshShaders && !d3dCaps.SupportsRayTracing,
                     "M23-A1: D3D12 static capabilities advertise baseline M23 axes without premature MeshShaders/RT");
        RENDER_CHECK(vkCaps.SupportsIndexedIndirect && vkCaps.SupportsDrawIndirectCount &&
                     vkCaps.SupportsVisibilityBuffer && vkCaps.SupportsBindlessMaterials &&
                     vkCaps.SupportsClusteredLighting && !vkCaps.SupportsMeshShaders && !vkCaps.SupportsRayTracing,
                     "M23-A1: Vulkan static capabilities advertise baseline M23 axes without premature MeshShaders/RT");
        RENDER_CHECK(!glCaps.SupportsIndexedIndirect && !glCaps.SupportsDrawIndirectCount &&
                     !glCaps.SupportsVisibilityBuffer && !glCaps.SupportsBindlessMaterials &&
                     !glCaps.SupportsClusteredLighting && !glCaps.SupportsMeshShaders && !glCaps.SupportsRayTracing,
                     "M23-A1: OpenGL compatibility keeps all M23 GPU-driven/bindless/clustered axes false");

        RHI::RHIDeviceCapabilities caps;
        caps.ActiveBackend = RHI::RHIType::Direct3D12;
        caps.SupportsComputeShaders = true;
        caps.SupportsStorageTextures = true;
        caps.SupportsDescriptorSets = true;
        caps.SupportsHDRFormats = true;
        caps.SupportsMSAATargets = true;
        caps.MaxComputeWorkGroupInvocations = 1024;
        caps.MaxDrawIndirectCount = 4096;
        caps.SupportsDrawIndirectCount = true;
        caps.SupportsVisibilityBufferFormats = true;
        caps.IsBindlessSupported = true;
        caps.BindlessTier = 2;
        caps.IsMeshShaderSupported = true;
        caps.SupportsMeshShaderInterface = false;
        caps.IsRayTracingSupported = true;

        const auto gatedMeshPolicy = RenderBackendPolicy::FromDevice(caps);
        RENDER_CHECK(gatedMeshPolicy.Supports(BackendFeature::IndexedIndirect) &&
                     gatedMeshPolicy.Supports(BackendFeature::DrawIndirectCount) &&
                     gatedMeshPolicy.Supports(BackendFeature::VisibilityBuffer) &&
                     gatedMeshPolicy.Supports(BackendFeature::BindlessMaterials) &&
                     gatedMeshPolicy.Supports(BackendFeature::ClusteredForwardPlus) &&
                     !gatedMeshPolicy.Supports(BackendFeature::MeshShaders) &&
                     gatedMeshPolicy.GetDecision(BackendFeature::MeshShaders).State == BackendFeatureState::Fallback &&
                     !gatedMeshPolicy.Supports(BackendFeature::RayTracing) &&
                     gatedMeshPolicy.GetDecision(BackendFeature::RayTracing).State == BackendFeatureState::Fallback,
                     "M23-A1: Full baseline device enables Indirect/Count/Vis/Bindless/Clustered while keeping MeshShaders & RT gated");

        // Enable MeshShaderInterface independently
        caps.SupportsMeshShaderInterface = true;
        const auto meshReadyPolicy = RenderBackendPolicy::FromDevice(caps);
        RENDER_CHECK(meshReadyPolicy.Supports(BackendFeature::MeshShaders),
                     "M23-A1: MeshShaders activates only when both hardware support and interface probe succeed");

        // Disable DrawIndirectCount while keeping IndexedIndirect
        caps.SupportsDrawIndirectCount = false;
        const auto fixedCountOnly = RenderBackendPolicy::FromDevice(caps);
        RENDER_CHECK(fixedCountOnly.Supports(BackendFeature::IndexedIndirect) &&
                     !fixedCountOnly.Supports(BackendFeature::DrawIndirectCount) &&
                     fixedCountOnly.GetDecision(BackendFeature::DrawIndirectCount).State == BackendFeatureState::Fallback,
                     "M23-A1: Missing SupportsDrawIndirectCount downgrades only DrawIndirectCount to FixedCount Fallback");

        // BindlessTier >= 1 keeps downgraded BindlessMaterials active while Tier 0 falls back cleanly
        caps.BindlessTier = 1;
        const auto tier1Bindless = RenderBackendPolicy::FromDevice(caps);
        RENDER_CHECK(tier1Bindless.Supports(BackendFeature::VisibilityBuffer) &&
                     tier1Bindless.Supports(BackendFeature::BindlessMaterials),
                     "M23: BindlessMaterials supports BindlessTier >= 1 without invalidating VisibilityBuffer");

        caps.BindlessTier = 0;
        const auto lowBindless = RenderBackendPolicy::FromDevice(caps);
        RENDER_CHECK(lowBindless.Supports(BackendFeature::VisibilityBuffer) &&
                     !lowBindless.Supports(BackendFeature::BindlessMaterials),
                     "M23: BindlessMaterials requires BindlessTier >= 1 without invalidating VisibilityBuffer");
        caps.BindlessTier = 2;

        // Disable integer visibility format support
        caps.SupportsVisibilityBufferFormats = false;
        const auto noVisFormat = RenderBackendPolicy::FromDevice(caps);
        RENDER_CHECK(!noVisFormat.Supports(BackendFeature::VisibilityBuffer) &&
                     noVisFormat.Supports(BackendFeature::IndexedIndirect),
                     "M23-A1: Missing visibility format downgrades VisibilityBuffer while preserving IndexedIndirect LOD");

        // Zero MaxDrawIndirectCount disables IndexedIndirect & DrawIndirectCount
        caps.MaxDrawIndirectCount = 0;
        const auto noIndirect = RenderBackendPolicy::FromDevice(caps);
        RENDER_CHECK(!noIndirect.Supports(BackendFeature::IndexedIndirect) &&
                     !noIndirect.Supports(BackendFeature::DrawIndirectCount) &&
                     noIndirect.GetDecision(BackendFeature::DrawIndirectCount).State == BackendFeatureState::Unavailable,
                     "M23-A1: Zero MaxDrawIndirectCount forces CPU forward without advertising DrawIndirectCount");
    }

    // 2. Engine-wide space0..space9 Root Signature Space Map & < 64 DWORD budget (C23-11.1)
    {
        for (uint32_t s = 0; s < ShaderRegisterSpaceCount; ++s) {
            const auto space = static_cast<ShaderRegisterSpace>(s);
            const auto& info = GetShaderRegisterSpaceInfo(space);
            RENDER_CHECK(static_cast<uint32_t>(info.Space) == s && info.Name[0] != '\0' && info.DomainOwner[0] != '\0',
                         "M23-A1: Register space table defines every space0..space9 owner");
        }

        const std::array<M23PipelineFamily, 7> families = {
            M23PipelineFamily::ForwardPlusOpaque,
            M23PipelineFamily::ForwardPlusTransparent,
            M23PipelineFamily::ComputeCulling,
            M23PipelineFamily::VisibilityRasterIndexed,
            M23PipelineFamily::VisibilityRasterMeshShader,
            M23PipelineFamily::VisibilityResolveCompute,
            M23PipelineFamily::ClusterLightCullingCompute
        };
        for (auto family : families) {
            const auto layout = BuildReferenceM23PipelineLayout(family);
            const auto res = ValidateM23PipelineRootSignature(layout, family);
            RENDER_CHECK(res.Valid && res.RootDwords > 0 && res.RootDwords < MaxD3D12RootSignatureDwords,
                         "M23-A1: All M23 pipeline families validate strictly under D3D12 64-DWORD ceiling");
        }

        // Negative: ForwardPlusOpaque collides with VFX space7 / Visibility space8 / Bindless space9
        {
            auto badFwd = BuildReferenceM23PipelineLayout(M23PipelineFamily::ForwardPlusOpaque);
            badFwd.DescriptorSets.emplace_back();
            badFwd.DescriptorSets.back().RegisterSpace = 8u;
            const auto res = ValidateM23PipelineRootSignature(badFwd, M23PipelineFamily::ForwardPlusOpaque);
            RENDER_CHECK(!res.Valid, "M23-A1: Reject ForwardPlusOpaque colliding with space8");
        }
        // Negative: VisibilityResolveCompute touches Forward fixed-slot space1 or skeletal space6
        {
            auto badResolve = BuildReferenceM23PipelineLayout(M23PipelineFamily::VisibilityResolveCompute);
            badResolve.DescriptorSets.emplace_back();
            badResolve.DescriptorSets.back().RegisterSpace = 6u;
            const auto res = ValidateM23PipelineRootSignature(badResolve, M23PipelineFamily::VisibilityResolveCompute);
            RENDER_CHECK(!res.Valid, "M23-A1: Reject VisibilityResolveCompute colliding with space6 skinning");
        }
        // Negative: Duplicate space
        {
            auto dupLayout = BuildReferenceM23PipelineLayout(M23PipelineFamily::ComputeCulling);
            dupLayout.DescriptorSets.emplace_back();
            dupLayout.DescriptorSets.back().RegisterSpace = 8u;
            const auto res = ValidateM23PipelineRootSignature(dupLayout, M23PipelineFamily::ComputeCulling);
            RENDER_CHECK(!res.Valid, "M23-A1: Reject duplicate descriptor set space in pipeline layout");
        }
        // Negative: >= 64 DWORD Root Signature
        {
            auto bloated = BuildReferenceM23PipelineLayout(M23PipelineFamily::VisibilityResolveCompute);
            if (bloated.RootConstants.empty()) {
                bloated.RootConstants.push_back({ 0u, 256u, nri::StageBits::COMPUTE_SHADER });
            } else {
                bloated.RootConstants[0].size = 256u; // 64 DWORDs from root constants alone
            }
            const auto res = ValidateM23PipelineRootSignature(bloated, M23PipelineFamily::VisibilityResolveCompute);
            RENDER_CHECK(!res.Valid && res.RootDwords >= MaxD3D12RootSignatureDwords,
                         "M23-A1: Reject pipeline exceeding 64-DWORD D3D12 Root Signature budget");
        }
        // Negative: Out-of-bounds registerSpace >= 10
        {
            auto outOfBounds = BuildReferenceM23PipelineLayout(M23PipelineFamily::VisibilityRasterIndexed);
            outOfBounds.DescriptorSets.emplace_back();
            outOfBounds.DescriptorSets.back().RegisterSpace = 10u;
            const auto res = ValidateM23PipelineRootSignature(outOfBounds, M23PipelineFamily::VisibilityRasterIndexed);
            RENDER_CHECK(!res.Valid, "M23-A1: Reject descriptor set outside space0..space9");
        }
    }

    // 3. Effective-view, skeletal space6, material eligibility & RT gating + authored immutability (C23-11.1)
    {
        RHI::RHIDeviceCapabilities fullCaps;
        fullCaps.ActiveBackend = RHI::RHIType::Direct3D12;
        fullCaps.SupportsComputeShaders = true;
        fullCaps.SupportsStorageTextures = true;
        fullCaps.SupportsDescriptorSets = true;
        fullCaps.SupportsHDRFormats = true;
        fullCaps.SupportsMSAATargets = true;
        fullCaps.MaxComputeWorkGroupInvocations = 1024;
        fullCaps.MaxDrawIndirectCount = 4096;
        fullCaps.SupportsDrawIndirectCount = true;
        fullCaps.SupportsVisibilityBufferFormats = true;
        fullCaps.IsBindlessSupported = true;
        fullCaps.BindlessTier = 2;
        fullCaps.IsMeshShaderSupported = true;
        fullCaps.SupportsMeshShaderInterface = false;
        fullCaps.IsRayTracingSupported = true;

        const auto nativePolicy = RenderBackendPolicy::FromDevice(fullCaps);

        SceneRenderSettings authored;
        authored.GeometryRouteMode = GeometryVisibilityMode::VisibilityMeshShader;
        authored.EnableClusteredLighting = true;
        authored.EnableBindlessMaterials = true;
        authored.EnableRayTracing = true;

        // Authored settings must never be mutated by ResolveSettings or ResolveEffectiveViewRoute
        const auto sanitized = nativePolicy.ResolveSettings(authored);
        RENDER_CHECK(authored.GeometryRouteMode == GeometryVisibilityMode::VisibilityMeshShader &&
                     authored.EnableRayTracing &&
                     sanitized.GeometryRouteMode == GeometryVisibilityMode::VisibilityIndexed &&
                     !sanitized.EnableRayTracing &&
                     sanitized.EnableClusteredLighting &&
                     sanitized.EnableBindlessMaterials,
                     "M23-A1: ResolveSettings preserves authored values while clamping unprobed MeshShaders & gated RT");

        ViewRoutePolicyInput visInput{};
        visInput.ViewKind = RenderViewKind::Main;
        visInput.EffectiveMSAASamples = 1;
        visInput.HasDepth = true;
        visInput.HasAdmittedMeshletProducts = true;
        visInput.HasSkeletalMeshes = true;

        const auto visDecision = ResolveEffectiveViewRoute(nativePolicy, authored, visInput);
        RENDER_CHECK(visDecision.GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect &&
                     visDecision.VisibilityBufferActive &&
                     visDecision.IndirectCountMode == EffectiveIndirectCountMode::HardwareCountBuffer &&
                     visDecision.LightingRoute == EffectiveClusterLightingRoute::ClusteredForwardPlus &&
                     visDecision.MaterialRoute == EffectiveMaterialBindingRoute::BindlessSpace9 &&
                     visDecision.SkinningRoute == EffectiveSkinningRoute::VertexShaderSpace6ForwardSharedDepth &&
                     visDecision.SharedDepthForwardArbitrationRequired &&
                     visDecision.ReceiverSurfacePrepRequired &&
                     visDecision.RayTracingMode == RayTracingIntegrationMode::DeferredPendingM16RT,
                     "M23-A1: Native VisibilityIndexed route enables Bindless/Clustered/SharedDepth skeletal arbitration and keeps RT gated");

        // Material eligibility on VisibilityIndexed route
        RENDER_CHECK(ClassifyMaterialVisibilityEligibility(visDecision, SurfaceType::Opaque, false, false, false, false) ==
                         MaterialVisibilityEligibility::EligibleBuiltInOpaque &&
                     ClassifyMaterialVisibilityEligibility(visDecision, SurfaceType::Opaque, false, false, true, true) ==
                         MaterialVisibilityEligibility::EligibleSupportedMaterialGraph &&
                     ClassifyMaterialVisibilityEligibility(visDecision, SurfaceType::Opaque, false, false, true, false) ==
                         MaterialVisibilityEligibility::FallbackForwardUnsupportedGraph &&
                     ClassifyMaterialVisibilityEligibility(visDecision, SurfaceType::Cutout, false, false, false, false) ==
                         MaterialVisibilityEligibility::FallbackForwardCutout &&
                     ClassifyMaterialVisibilityEligibility(visDecision, SurfaceType::Transparent, false, false, false, false) ==
                         MaterialVisibilityEligibility::FallbackForwardTransparent &&
                     ClassifyMaterialVisibilityEligibility(visDecision, SurfaceType::Opaque, true, false, false, false) ==
                         MaterialVisibilityEligibility::FallbackForwardSkeletal &&
                     ClassifyMaterialVisibilityEligibility(visDecision, SurfaceType::Opaque, false, true, false, false) ==
                         MaterialVisibilityEligibility::FallbackForwardCustomHLSL,
                     "M23-A1: Material visibility eligibility routes Cutout/Transparent/Skeletal/CustomHLSL/UnsupportedGraph to shared-depth Forward");

        // When MeshShaderInterface probe succeeds, Auto/VisibilityMeshShader promotes to VisibilityTaskMesh
        fullCaps.SupportsMeshShaderInterface = true;
        const auto meshPolicy = RenderBackendPolicy::FromDevice(fullCaps);
        const auto meshDecision = ResolveEffectiveViewRoute(meshPolicy, authored, visInput);
        RENDER_CHECK(meshDecision.GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh &&
                     meshDecision.VisibilityBufferActive,
                     "M23-A1: MeshShader route promotes when MeshShaderInterface capability is active");

        // Multisample view forces Forward Indirect even when meshlets exist
        auto msaaInput = visInput;
        msaaInput.EffectiveMSAASamples = 4;
        const auto msaaDecision = ResolveEffectiveViewRoute(meshPolicy, authored, msaaInput);
        RENDER_CHECK(msaaDecision.GeometryRoute == EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD &&
                     !msaaDecision.VisibilityBufferActive &&
                     !msaaDecision.SharedDepthForwardArbitrationRequired,
                     "M23-A1: MSAA > 1x view downgrades cleanly from Visibility to GPUCulledIndexedIndirectLOD");

        // OpenGL compatibility forces CPUForward
        const auto glPolicy = RenderBackendPolicy::FromBackend(RendererBackendType::OpenGL_Compatibility);
        const auto glDecision = ResolveEffectiveViewRoute(glPolicy, authored, visInput);
        RENDER_CHECK(glDecision.GeometryRoute == EffectiveGeometryRoute::CPUForward &&
                     glDecision.IndirectCountMode == EffectiveIndirectCountMode::None &&
                     glDecision.LightingRoute == EffectiveClusterLightingRoute::LegacyFixedArray &&
                     glDecision.MaterialRoute == EffectiveMaterialBindingRoute::FixedSlotSpace1 &&
                     glDecision.RayTracingMode == RayTracingIntegrationMode::DeferredPendingM16RT,
                     "M23-A1: OpenGL compatibility resolves CPUForward without clustered/bindless/RT");
    }

    // 4. CPU RenderGraph Feature Compatibility, Role Access, and Hybrid Pass Order (C23-18.1)
    {
        // Hybrid pass ordering validation
        EffectiveViewRouteDecision visRoute{};
        visRoute.GeometryRoute = EffectiveGeometryRoute::VisibilityIndexedIndirect;
        visRoute.VisibilityBufferActive = true;
        visRoute.SharedDepthForwardArbitrationRequired = true;
        visRoute.ReceiverSurfacePrepRequired = true;
        visRoute.LightingRoute = EffectiveClusterLightingRoute::ClusteredForwardPlus;
        visRoute.RayTracingMode = RayTracingIntegrationMode::DeferredPendingM16RT;

        using P = M23GraphContract::M23PassKind;
        std::string err;
        const std::vector<P> validOrder = {
            P::InstanceUploadAndAdmission,
            P::ClusterLightCulling,
            P::ClusterCutAndPhase1Cull,
            P::Phase1VisibilityRaster,
            P::BuildConservativeHiZ,
            P::Phase2RetestDeferred,
            P::Phase2VisibilityRaster,
            P::ForwardFallbackAndSkeletalCoverage,
            P::ReceiverSurfacePrep,
            P::VisibilityResolve,
            P::SharedIndirectSpecularResolve,
            P::TransparentForward,
            P::PostProcess
        };
        RENDER_CHECK(M23GraphContract::ValidateHybridPassOrder(validOrder, visRoute, err),
                     "M23-A1: Canonical M23 two-phase Hi-Z + Skeletal shared-depth + RT-Off hybrid order validates");

        // Missing skeletal shared-depth pass when skeletal meshes present
        std::vector<P> missingSkeletal = validOrder;
        missingSkeletal.erase(std::find(missingSkeletal.begin(), missingSkeletal.end(), P::ForwardFallbackAndSkeletalCoverage));
        RENDER_CHECK(!M23GraphContract::ValidateHybridPassOrder(missingSkeletal, visRoute, err) && !err.empty(),
                     "M23-A1: Missing ForwardFallbackAndSkeletalCoverage rejected on mixed skeletal visibility view");

        // Gated M16 RT pass rejected when RT is DeferredPendingM16RT
        std::vector<P> illegalRT = validOrder;
        illegalRT.insert(std::find(illegalRT.begin(), illegalRT.end(), P::VisibilityResolve), P::GatedM16RTTrace);
        RENDER_CHECK(!M23GraphContract::ValidateHybridPassOrder(illegalRT, visRoute, err) && !err.empty(),
                     "M23-A1: GatedM16RTTrace rejected when RayTracingMode != ActiveM16RT");

        // ClusterLightCulling after VisibilityResolve rejected
        std::vector<P> badClusterOrder = validOrder;
        badClusterOrder.erase(std::find(badClusterOrder.begin(), badClusterOrder.end(), P::ClusterLightCulling));
        badClusterOrder.insert(std::find(badClusterOrder.begin(), badClusterOrder.end(), P::TransparentForward), P::ClusterLightCulling);
        RENDER_CHECK(!M23GraphContract::ValidateHybridPassOrder(badClusterOrder, visRoute, err) && !err.empty(),
                     "M23-A1: ClusterLightCulling scheduled after VisibilityResolve rejected");

        // ReceiverSurfacePrep missing rejected
        std::vector<P> missingPrep = validOrder;
        missingPrep.erase(std::find(missingPrep.begin(), missingPrep.end(), P::ReceiverSurfacePrep));
        RENDER_CHECK(!M23GraphContract::ValidateHybridPassOrder(missingPrep, visRoute, err) && !err.empty(),
                     "M23-A1: Omitting mandatory ReceiverSurfacePrep on visibility route rejected");

        // Visibility texture descriptor validation
        auto visGood = RHI::RHITextureDesc::RenderTarget2D(64, 64, RHI::RHITextureFormat::RG32_UINT, "VisBuf");
        RENDER_CHECK(M23GraphContract::ValidateVisibilityTextureDesc(visGood, &err),
                     "M23-A1: RG32_UINT ColorAttachment|ShaderResource single-sample texture satisfies visibility contract");
        auto visBadFormat = RHI::RHITextureDesc::RenderTarget2D(64, 64, RHI::RHITextureFormat::RGBA8_UNORM, "BadVis");
        RENDER_CHECK(!M23GraphContract::ValidateVisibilityTextureDesc(visBadFormat, &err),
                     "M23-A1: Non-integer RGBA8_UNORM visibility target rejected");
        auto visBadMsaa = visGood;
        visBadMsaa.SampleCount = 4;
        RENDER_CHECK(!M23GraphContract::ValidateVisibilityTextureDesc(visBadMsaa, &err),
                     "M23-A1: Multisampled visibility target rejected");

        // Buffer role access validation matrix
        using Role = M23GraphContract::M23GraphResourceRole;
        RENDER_CHECK(M23GraphContract::ValidateBufferRoleAccess(Role::IndirectArgumentBuffer, RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, &err) &&
                     M23GraphContract::ValidateBufferRoleAccess(Role::IndirectArgumentBuffer, RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, &err) &&
                     !M23GraphContract::ValidateBufferRoleAccess(Role::IndirectArgumentBuffer, RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Write, &err) &&
                     !M23GraphContract::ValidateBufferRoleAccess(Role::UnifiedGeometryArena, RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, &err) &&
                     M23GraphContract::ValidateBufferRoleAccess(Role::DiagnosticReadback, RHI::RHIAccess::CopyDest, RenderGraph::Access::Write, &err) &&
                     !M23GraphContract::ValidateBufferRoleAccess(Role::DiagnosticReadback, RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, &err),
                     "M23-A1: Buffer role access validation enforces arena immutability, indirect arg/count semantics, and readback access");

        // CPU RenderGraph pass feature-matrix enforcement + Read-before-producer
        const auto glPolicy = RenderBackendPolicy::FromBackend(RendererBackendType::OpenGL_Compatibility);
        RenderGraph unsupportedGraph;
        unsupportedGraph.SetBackendPolicy(&glPolicy);
        unsupportedGraph.AddPass("ClusterLightCulling", {});
        RENDER_CHECK(unsupportedGraph.RequirePassFeatures("ClusterLightCulling",
                         M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::ClusterLightCulling)) &&
                     !unsupportedGraph.Compile(false) &&
                     unsupportedGraph.GetError().find("ClusteredForwardPlus") != std::string::npos,
                     "M23-A1: RenderGraph rejects pass whose required BackendFeature is unsupported by active policy");

        const auto vkPolicy = RenderBackendPolicy::FromBackend(RendererBackendType::ModernRHI_Vulkan);
        RenderGraph readBeforeWriteGraph;
        readBeforeWriteGraph.SetBackendPolicy(&vkPolicy);
        const auto visRes = readBeforeWriteGraph.Import("VisBuffer", nullptr, false);
        readBeforeWriteGraph.AddPass("VisibilityResolve", {{visRes, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read}});
        RENDER_CHECK(readBeforeWriteGraph.RequirePassFeatures("VisibilityResolve",
                         M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                     !readBeforeWriteGraph.Compile(false) &&
                     readBeforeWriteGraph.GetError().find("VisBuffer") != std::string::npos,
                     "M23-A1: Logical RenderGraph rejects read of unproduced VisBuffer");

        RenderGraph validLogicalGraph;
        validLogicalGraph.SetBackendPolicy(&vkPolicy);
        const auto visTex = validLogicalGraph.Import("VisBuffer", nullptr, false);
        validLogicalGraph.AddPass("Phase1VisibilityRaster", {{visTex, RHI::RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve}});
        validLogicalGraph.AddPass("VisibilityResolve", {{visTex, RHI::RHIResourceLayout::ShaderResource, RenderGraph::Access::Read}}, {"Phase1VisibilityRaster"});
        RENDER_CHECK(validLogicalGraph.RequirePassFeatures("Phase1VisibilityRaster",
                         M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::Phase1VisibilityRaster)) &&
                     validLogicalGraph.RequirePassFeatures("VisibilityResolve",
                         M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::VisibilityResolve)) &&
                     validLogicalGraph.Compile(false) &&
                     validLogicalGraph.GetDependencies(1) == std::vector<uint32_t>{0},
                     "M23-A1: Compatible policy and producer->consumer texture ordering compile cleanly");
    }

    std::cout << "[M23-A1] All capability, space0..space9 ABI, view route, and RenderGraph contract tests passed.\n";
    return true;
}
