#include <Kite/Components.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/ReflectionService.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderCapabilities.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderTransientGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/Types.hpp>
#include <Kite/VisBufferBinningData.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/VisibilityBufferPass.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifndef KITE_SHADER_DIR
#define KITE_SHADER_DIR "Engine/Resources/Shaders"
#endif

#define M24_CHECK(cond, msg)                                                                  \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";   \
            return false;                                                                     \
        }                                                                                     \
    } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    bool ReadShaderText(const std::filesystem::path& path, std::string& outText) {
        std::ifstream ifs(path, std::ios::binary);
        if (!ifs.is_open()) return false;
        std::ostringstream ss;
        ss << ifs.rdbuf();
        outText = ss.str();
        return !outText.empty();
    }

    RenderTransientGraph::Resource AddTransientTex(RenderTransientGraph& g,
                                                   const char* name,
                                                   uint32_t w,
                                                   uint32_t h,
                                                   RHITextureFormat fmt,
                                                   RHITextureUsage usage,
                                                   uint64_t bytes) {
        RenderTransientGraph::ResourceDesc r{};
        r.Name = name;
        r.Type = RenderTransientGraph::Kind::TransientTexture;
        auto desc = RHITextureDesc::RenderTarget2D(w, h, fmt, name);
        desc.Usage = usage;
        r.Description = desc;
        r.Memory.SizeBytes = bytes;
        r.Memory.Alignment = 65536ull;
        r.Memory.Granularity = 65536ull;
        r.AllowAlias = true;
        return g.AddResource(std::move(r));
    }

    bool TestCPUContractsAndPolicy() {
        std::cout << "[M24-A1] Running CPU ABI, capability policy, unified route, graph order & aliasing tests...\n";

        // 1. Core enums & string conversions
        M24_CHECK(StringToReflectionProbeStorageMode("Auto") == ReflectionProbeStorageMode::Auto &&
                  StringToReflectionProbeStorageMode("Cubemap") == ReflectionProbeStorageMode::Cubemap &&
                  StringToReflectionProbeStorageMode("Octahedral") == ReflectionProbeStorageMode::Octahedral &&
                  std::string(ReflectionProbeStorageModeToString(ReflectionProbeStorageMode::Octahedral)) == "Octahedral",
                  "M24-A1: ReflectionProbeStorageMode enum and string helpers round-trip");
        const auto maskBN = DecalChannelMask::BaseColor | DecalChannelMask::Normal;
        M24_CHECK(HasDecalChannel(maskBN, DecalChannelMask::BaseColor) &&
                  HasDecalChannel(maskBN, DecalChannelMask::Normal) &&
                  !HasDecalChannel(maskBN, DecalChannelMask::Roughness) &&
                  HasDecalChannel(DecalChannelMask::All, DecalChannelMask::Roughness),
                  "M24-A1: DecalChannelMask bitwise helpers operate accurately");
        M24_CHECK(StringToDecalNormalBlendMode("LinearBlend") == DecalNormalBlendMode::LinearBlend &&
                  StringToDecalNormalBlendMode("ReorientedNormalMapping") == DecalNormalBlendMode::ReorientedNormalMapping &&
                  std::string(DecalNormalBlendModeToString(DecalNormalBlendMode::ReorientedNormalMapping)) == "ReorientedNormalMapping",
                  "M24-A1: DecalNormalBlendMode round-trips");

        // 2. Frozen DecalData & GPUInstanceData layout constants
        M24_CHECK(sizeof(GPUDecalVolume) == 160u && sizeof(DecalPassConstants) == 256u &&
                  sizeof(GPUInstanceData) == 256u &&
                  kMaxDecalsPerView == 256u && kMaxDecalsPerTile == 32u && kDecalTileSizePx == 16u &&
                  kInvalidDecalMaterialIndex == 0xFFFFFFFFu &&
                  kDBufferBaseColorFormat == RHITextureFormat::RGBA16_FLOAT &&
                  kDBufferNormalFormat == RHITextureFormat::RGBA16_FLOAT &&
                  kDBufferRoughMetalWeightFormat == RHITextureFormat::RGBA8_UNORM &&
                  kDecalCorrespondenceHashFormat == RHITextureFormat::R32_UINT,
                  "M24-A1: DecalData & DBuffer format constants match frozen M24 ABI");
        GPUInstanceData defaultInst{};
        M24_CHECK(defaultInst.ClusterAndReserved.w == kDefaultGPUInstanceDecalReceiverMask &&
                  defaultInst.ClusterAndReserved.w == 0xFFFFFFFFu,
                  "M24-A1: GPUInstanceData::ClusterAndReserved.w defaults to full DecalReceiverMask");
        M24_CHECK(kVisResolveFlagWriteReflectionOutputs == (1u << 4) &&
                  kVisBinClassifyFlagWriteReflection == (1u << 4),
                  "M24-B1.1: VisBuffer reflection output resolve & binning flags match (1u << 4)");

        // 3. Backend capabilities & policy axes
        const auto d3dCaps = QueryRendererCapabilities(RendererBackendType::ModernRHI_D3D12);
        const auto vkCaps = QueryRendererCapabilities(RendererBackendType::ModernRHI_Vulkan);
        const auto glCaps = QueryRendererCapabilities(RendererBackendType::OpenGL_Compatibility);
        M24_CHECK(d3dCaps.SupportsProjectedDecals && d3dCaps.SupportsOctahedralProbes &&
                  vkCaps.SupportsProjectedDecals && vkCaps.SupportsOctahedralProbes &&
                  !glCaps.SupportsProjectedDecals && !glCaps.SupportsOctahedralProbes,
                  "M24-A1: D3D12/Vulkan advertise M24 capabilities while OpenGL keeps them false");

        RHIDeviceCapabilities devCaps{};
        devCaps.ActiveBackend = RHIType::Direct3D12;
        devCaps.SupportsComputeShaders = true;
        devCaps.SupportsStorageTextures = true;
        devCaps.SupportsDescriptorSets = true;
        devCaps.SupportsHDRFormats = true;
        devCaps.SupportsMSAATargets = true;
        devCaps.MaxDrawIndirectCount = 4096;
        devCaps.SupportsDrawIndirectCount = true;
        devCaps.SupportsVisibilityBufferFormats = true;
        devCaps.IsBindlessSupported = true;
        devCaps.BindlessTier = 2;

        const auto fullPolicy = RenderBackendPolicy::FromDevice(devCaps);
        M24_CHECK(fullPolicy.Supports(BackendFeature::ProjectedDecals) &&
                  fullPolicy.Supports(BackendFeature::OctahedralProbes) &&
                  fullPolicy.GetPassCapabilities().ProjectedDecals &&
                  fullPolicy.GetPassCapabilities().OctahedralProbes,
                  "M24-A1: Full D3D12 device enables ProjectedDecals and OctahedralProbes features");

        // ResolveSettings clamps MaxDecalsPerView and preserves authored settings on downgrades
        SceneRenderSettings authored{};
        authored.EnableDecals = true;
        authored.MaxDecalsPerView = 1024u;
        authored.ProbeStorageMode = ReflectionProbeStorageMode::Octahedral;
        const auto resolvedFull = fullPolicy.ResolveSettings(authored);
        M24_CHECK(resolvedFull.MaxDecalsPerView == 256u &&
                  resolvedFull.EnableDecals &&
                  resolvedFull.ProbeStorageMode == ReflectionProbeStorageMode::Octahedral &&
                  authored.MaxDecalsPerView == 1024u,
                  "M24-A1: ResolveSettings clamps MaxDecalsPerView without mutating authored settings");

        const auto glPolicy = RenderBackendPolicy::FromBackend(RendererBackendType::OpenGL_Compatibility);
        const auto resolvedGL = glPolicy.ResolveSettings(authored);
        const auto fallbacksGL = glPolicy.CollectFallbacks(authored);
        M24_CHECK(!resolvedGL.EnableDecals &&
                  resolvedGL.ProbeStorageMode == ReflectionProbeStorageMode::Cubemap &&
                  authored.EnableDecals && authored.ProbeStorageMode == ReflectionProbeStorageMode::Octahedral &&
                  fallbacksGL.size() >= 2u,
                  "M24-A1: Compatibility backend downgrades EnableDecals & OctahedralProbes without mutating authored input");

        // 4. Unified Route Decision Matrix (BindlessTier == 0 -> FallbackBaseSurface)
        SceneRenderSettings defaultSettings{};
        M24_CHECK(defaultSettings.ProbeStorageMode == ReflectionProbeStorageMode::Cubemap &&
                  defaultSettings.EnableDecals &&
                  defaultSettings.MaxDecalsPerView == 256u,
                  "M24-A1: SceneRenderSettings baseline keeps ProbeStorageMode == Cubemap until M24-B2.2");

        ViewRoutePolicyInput baseInput{};
        baseInput.HasDepth = true;
        baseInput.HasAdmittedMeshletProducts = true;
        baseInput.ActiveDecalCount = 12u;
        baseInput.BindlessTier = 2u;

        const auto activeDecalRoute = ResolveEffectiveViewRoute(fullPolicy, defaultSettings, baseInput);
        M24_CHECK(activeDecalRoute.DecalRoute == EffectiveDecalRoute::NativeDBuffer &&
                  activeDecalRoute.ProbeStorageMode == EffectiveProbeStorageMode::Cubemap,
                  "M24-A1: Native compute+bindless view resolves EffectiveDecalRoute::NativeDBuffer");

        ViewRoutePolicyInput zeroDecalInput = baseInput;
        zeroDecalInput.ActiveDecalCount = 0u;
        const auto idleRoute = ResolveEffectiveViewRoute(fullPolicy, defaultSettings, zeroDecalInput);
        M24_CHECK(idleRoute.DecalRoute == EffectiveDecalRoute::BypassedIdle,
                  "M24-A1: Zero active decals resolve EffectiveDecalRoute::BypassedIdle");

        RHIDeviceCapabilities noBindlessCaps = devCaps;
        noBindlessCaps.BindlessTier = 0;
        noBindlessCaps.IsBindlessSupported = false;
        const auto noBindlessPolicy = RenderBackendPolicy::FromDevice(noBindlessCaps);
        ViewRoutePolicyInput tier0Input = baseInput;
        tier0Input.BindlessTier = 0u;
        const auto tier0DeviceRoute = ResolveEffectiveViewRoute(noBindlessPolicy, defaultSettings, tier0Input);
        M24_CHECK(tier0DeviceRoute.DecalRoute == EffectiveDecalRoute::FallbackBaseSurface &&
                  tier0DeviceRoute.DecalRouteReason == "decal_requires_bindless_space9_tier1",
                  "M24-A1: BindlessTier == 0 forces EffectiveDecalRoute::FallbackBaseSurface");

        const auto tier0PolicyInputOnly = ResolveEffectiveViewRoute(fullPolicy, defaultSettings, tier0Input);
        M24_CHECK(tier0PolicyInputOnly.DecalRoute == EffectiveDecalRoute::FallbackBaseSurface,
                  "M24-A1: ViewRoutePolicyInput BindlessTier == 0 also downgrades cleanly to FallbackBaseSurface");

        ViewRoutePolicyInput msaaInput = baseInput;
        msaaInput.EffectiveMSAASamples = 4u;
        const auto msaaRoute = ResolveEffectiveViewRoute(fullPolicy, defaultSettings, msaaInput);
        M24_CHECK(msaaRoute.DecalRoute == EffectiveDecalRoute::FallbackBaseSurface,
                  "M24-A1: MSAA > 1x view falls back to FallbackBaseSurface cleanly");

        SceneRenderSettings octSettings = defaultSettings;
        octSettings.ProbeStorageMode = ReflectionProbeStorageMode::Octahedral;
        const auto octRoute = ResolveEffectiveViewRoute(fullPolicy, octSettings, baseInput);
        const auto octGLRoute = ResolveEffectiveViewRoute(glPolicy, octSettings, baseInput);
        M24_CHECK(octRoute.ProbeStorageMode == EffectiveProbeStorageMode::Octahedral &&
                  octGLRoute.ProbeStorageMode == EffectiveProbeStorageMode::Cubemap,
                  "M24-A1: EffectiveProbeStorageMode honors Octahedral on modern backend and Cubemap fallback on GL");

        // 5. Register space root signature contracts & <= 64 DWORD budget
        for (const auto family : {
                M23PipelineFamily::ForwardPlusOpaque,
                M23PipelineFamily::ForwardPlusTransparent,
                M23PipelineFamily::VisibilityResolveCompute,
                M23PipelineFamily::DecalTileCullCompute,
                M23PipelineFamily::DecalProjectCompute }) {
            const auto refLayout = BuildReferenceM23PipelineLayout(family);
            const auto val = ValidateM23PipelineRootSignature(refLayout, family);
            M24_CHECK(val.Valid && val.RootDwords < MaxD3D12RootSignatureDwords,
                      std::string("M24-A1: Reference layout must stay within 64 DWORD ceiling: ") + val.Diagnostic);
        }
        {
            const auto fwdRef = BuildReferenceM23PipelineLayout(M23PipelineFamily::ForwardPlusOpaque);
            bool foundS4TenPlus = false;
            for (const auto& s : fwdRef.DescriptorSets) {
                if (s.RegisterSpace == 4u && !s.Ranges.empty() && s.Ranges[0].descriptorNum == 16u) {
                    foundS4TenPlus = true;
                }
            }
            M24_CHECK(foundS4TenPlus, "M24-A1: Forward reference space4 covers t0..t15");

            const auto resRef = BuildReferenceM23PipelineLayout(M23PipelineFamily::VisibilityResolveCompute);
            bool resS4 = false;
            bool resS8DecCorr = false;
            for (const auto& s : resRef.DescriptorSets) {
                if (s.RegisterSpace == 4u && !s.Ranges.empty() && s.Ranges[0].descriptorNum == 16u) resS4 = true;
                if (s.RegisterSpace == 8u) {
                    for (const auto& r : s.Ranges) {
                        if (r.baseRegisterIndex == 8u && r.descriptorNum == 1u &&
                            r.descriptorType == nri::DescriptorType::TEXTURE) {
                            resS8DecCorr = true;
                        }
                    }
                }
            }
            M24_CHECK(resS4 && resS8DecCorr,
                      "M24-A1: VisibilityResolve reference includes space4 t0..t15 and space8 t8 correspondence SRV");
        }

        // 6. M24PassKind Stage 1-4 pass ordering assertions
        {
            using P4 = M23GraphContract::M24PassKind;
            std::string err;
            const std::vector<P4> validActiveOrder = {
                P4::PreOpaqueReceiverPrep,
                P4::GTAO,
                P4::DecalTileCull,
                P4::DecalProject,
                P4::VisibilityResolve,
                P4::ForwardOpaque,
                P4::MotionVectors,
                P4::TransparentAndRefraction,
                P4::PostProcess
            };
            M24_CHECK(M23GraphContract::ValidateM24PassOrder(validActiveOrder, activeDecalRoute, err),
                      std::string("M24-A1: Valid Stage 1-4 active decal order failed: ") + err);

            const std::vector<P4> validIdleOrder = {
                P4::PreOpaqueReceiverPrep,
                P4::GTAO,
                P4::VisibilityResolve,
                P4::ForwardOpaque,
                P4::MotionVectors,
                P4::TransparentAndRefraction,
                P4::PostProcess
            };
            M24_CHECK(M23GraphContract::ValidateM24PassOrder(validIdleOrder, idleRoute, err),
                      std::string("M24-A1: Valid bypassed zero-decal order failed: ") + err);

            const std::vector<P4> badGtaoFirst = {
                P4::GTAO, P4::PreOpaqueReceiverPrep, P4::DecalTileCull, P4::DecalProject, P4::VisibilityResolve
            };
            M24_CHECK(!M23GraphContract::ValidateM24PassOrder(badGtaoFirst, activeDecalRoute, err) && !err.empty(),
                      "M24-A1: Rejects GTAO executing before PreOpaqueReceiverPrep");

            const std::vector<P4> badDecalOrder = {
                P4::PreOpaqueReceiverPrep, P4::DecalProject, P4::DecalTileCull, P4::VisibilityResolve
            };
            M24_CHECK(!M23GraphContract::ValidateM24PassOrder(badDecalOrder, activeDecalRoute, err) && !err.empty(),
                      "M24-A1: Rejects DecalProject executing before DecalTileCull");

            const std::vector<P4> badResolveBeforeDecal = {
                P4::PreOpaqueReceiverPrep, P4::DecalTileCull, P4::VisibilityResolve, P4::DecalProject
            };
            M24_CHECK(!M23GraphContract::ValidateM24PassOrder(badResolveBeforeDecal, activeDecalRoute, err) && !err.empty(),
                      "M24-A1: Rejects VisibilityResolve executing before DecalProject");

            M24_CHECK(!M23GraphContract::ValidateM24PassOrder(validActiveOrder, idleRoute, err) && !err.empty(),
                      "M24-A1: Rejects DecalTileCull/DecalProject executing when zero-decal bypass is active");

            // 6b. M24-C2.1 RT receiver vs secondary-hit material policy verification
            SceneRenderSettings rtReq = defaultSettings;
            rtReq.EnableRayTracing = true;
            const auto deferredRtRoute = ResolveEffectiveViewRoute(fullPolicy, rtReq, baseInput);
            M24_CHECK(deferredRtRoute.RayTracingMode == RayTracingIntegrationMode::DeferredPendingM16RT &&
                      deferredRtRoute.DecalRoute == EffectiveDecalRoute::NativeDBuffer,
                      "M24-C2.1: DeferredPendingM16RT keeps NativeDBuffer active on primary camera view");

            const auto offPrim = ResolveDecalRayTracingHitPolicy(activeDecalRoute, DecalRayTracingRayKind::PrimaryCameraVisible);
            const auto offSec  = ResolveDecalRayTracingHitPolicy(activeDecalRoute, DecalRayTracingRayKind::SecondaryReflectionOrGI);
            M24_CHECK(offPrim.UseCameraDBufferOnReceiver && offPrim.EvaluateHitGeometryOwnMaterial && !offPrim.RayTracingActive &&
                      !offSec.UseCameraDBufferOnReceiver && offSec.EvaluateHitGeometryOwnMaterial && !offSec.RayTracingActive,
                      "M24-C2.1: RT Off uses camera DBuffer on primary receiver and hit geometry material on secondary bounces");

            EffectiveViewRouteDecision activeRtContractRoute = deferredRtRoute;
            activeRtContractRoute.RayTracingMode = RayTracingIntegrationMode::ActiveM16RT;
            const auto rtOnPrim = ResolveDecalRayTracingHitPolicy(activeRtContractRoute, DecalRayTracingRayKind::PrimaryCameraVisible);
            const auto rtOnSec  = ResolveDecalRayTracingHitPolicy(activeRtContractRoute, DecalRayTracingRayKind::SecondaryReflectionOrGI);
            M24_CHECK(rtOnPrim.RayTracingActive && rtOnPrim.UseCameraDBufferOnReceiver &&
                      rtOnSec.RayTracingActive && !rtOnSec.UseCameraDBufferOnReceiver && rtOnSec.EvaluateHitGeometryOwnMaterial,
                      "M24-C2.1: Active M16 RT contract applies DBuffer to primary receiver and base hit material to secondary hits");

            const auto fbPrim = ResolveDecalRayTracingHitPolicy(tier0DeviceRoute, DecalRayTracingRayKind::PrimaryCameraVisible);
            M24_CHECK(!fbPrim.UseCameraDBufferOnReceiver && fbPrim.EvaluateHitGeometryOwnMaterial,
                      "M24-C2.1: FallbackBaseSurface disables camera DBuffer cleanly");
        }

        // 7. RenderTransientGraph Stage 1/2 aliasing verification
        {
            RenderTransientGraph tg;
            constexpr uint32_t w = 1280u, h = 720u;
            const uint64_t fp16Bytes = static_cast<uint64_t>(w) * h * 8ull;
            const uint64_t r32uBytes = static_cast<uint64_t>(w) * h * 4ull;
            const uint64_t rgba8Bytes = static_cast<uint64_t>(w) * h * 4ull;

            const auto stage1PreNormal = AddTransientTex(
                tg, "Stage1PreNormal", w, h, RHITextureFormat::RGBA16_FLOAT,
                RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource, fp16Bytes);
            const auto stage1CorrHash = AddTransientTex(
                tg, "Stage1CorrHash", w, h, RHITextureFormat::R32_UINT,
                RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource, r32uBytes);

            const auto dbBase = AddTransientTex(
                tg, "DBufferBaseColor", w, h, kDBufferBaseColorFormat,
                RHITextureUsage::Storage | RHITextureUsage::ShaderResource, fp16Bytes);
            const auto dbNormal = AddTransientTex(
                tg, "DBufferNormal", w, h, kDBufferNormalFormat,
                RHITextureUsage::Storage | RHITextureUsage::ShaderResource, fp16Bytes);
            const auto dbRM = AddTransientTex(
                tg, "DBufferRoughMetal", w, h, kDBufferRoughMetalWeightFormat,
                RHITextureUsage::Storage | RHITextureUsage::ShaderResource, rgba8Bytes);
            const auto stage3ResolveTemp = AddTransientTex(
                tg, "Stage3ResolveScratch", w, h, RHITextureFormat::RGBA16_FLOAT,
                RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource, fp16Bytes);

            using U = RenderTransientGraph::Usage;
            using A = RenderTransientGraph::Access;
            using L = RenderTransientGraph::Load;
            using S = RenderTransientGraph::Store;
            const auto p0 = tg.AddPass({ "Stage1PreOpaque", {
                { stage1PreNormal, U::ColorAttachment, A::Write, L::Clear, S::Preserve },
                { stage1CorrHash,  U::ColorAttachment, A::Write, L::Clear, S::Preserve }
            }, {}, RenderTransientGraph::Queue::Graphics });
            const auto p1 = tg.AddPass({ "Stage2GTAO", {
                { stage1PreNormal, U::ShaderResource, A::Read, L::None, S::Preserve }
            }, { p0 }, RenderTransientGraph::Queue::Graphics });
            const auto p2 = tg.AddPass({ "Stage2DecalProject", {
                { stage1PreNormal, U::ShaderResource, A::Read,  L::None, S::Preserve },
                { stage1CorrHash,  U::ShaderResource, A::Read,  L::None, S::Preserve },
                { dbBase,          U::Storage,        A::Write, L::None, S::Preserve },
                { dbNormal,        U::Storage,        A::Write, L::None, S::Preserve },
                { dbRM,            U::Storage,        A::Write, L::None, S::Preserve }
            }, { p1 }, RenderTransientGraph::Queue::Graphics });
            (void)tg.AddPass({ "Stage3OpaqueResolve", {
                { dbBase,            U::ShaderResource,  A::Read,  L::None,  S::Preserve },
                { dbNormal,          U::ShaderResource,  A::Read,  L::None,  S::Preserve },
                { dbRM,              U::ShaderResource,  A::Read,  L::None,  S::Preserve },
                { stage3ResolveTemp, U::ColorAttachment, A::Write, L::Clear, S::Discard }
            }, { p2 }, RenderTransientGraph::Queue::Graphics });

            RenderTransientGraph::Plan plan{};
            std::string err;
            M24_CHECK(tg.Compile(plan, { true }, &err),
                      std::string("M24-A1: TransientGraph aliasing compile failed: ") + err);
            M24_CHECK(plan.Mode == RenderTransientGraph::AllocationKind::IntervalPacked &&
                      !plan.AliasEvents.empty() &&
                      plan.PlannedAllocationBytes < plan.UnaliasedAllocationBytes,
                      "M24-A1: Stage 1 PreNormal & Stage 3 ResolveScratch safely alias when non-overlapping while active DBuffer targets remain distinct");
            const auto allocBlock = [&](RenderTransientGraph::Resource id) -> uint32_t {
                for (const auto& a : plan.Allocations) {
                    if (a.Id == id) return a.Block;
                }
                return UINT32_MAX;
            };
            M24_CHECK(allocBlock(dbBase) != allocBlock(dbNormal) &&
                      allocBlock(dbBase) != allocBlock(dbRM) &&
                      allocBlock(dbNormal) != allocBlock(dbRM),
                      "M24-A1: Co-live DBuffer targets never alias onto the same memory block");
        }

        // 8. Deterministic highest-priority view decal overflow retention & RenderDiagnostics telemetry
        {
            std::vector<DecalViewCandidateRank> overflowList;
            overflowList.reserve(270u);
            for (uint32_t i = 0u; i < 270u; ++i) {
                overflowList.push_back({ i, static_cast<int32_t>(i), static_cast<float>(270u - i), i + 100u });
            }
            DecalOverflowTelemetry ov{};
            const auto keptA = SelectHighestPriorityViewDecals(overflowList, kMaxDecalsPerView, &ov);
            std::reverse(overflowList.begin(), overflowList.end());
            const auto keptB = SelectHighestPriorityViewDecals(overflowList, kMaxDecalsPerView, nullptr);
            M24_CHECK(keptA.size() == kMaxDecalsPerView &&
                      ov.ActiveViewDecals == kMaxDecalsPerView &&
                      ov.OmittedViewDecals == 14u &&
                      keptA == keptB &&
                      keptA.front() == 269u && keptA.back() == 14u,
                      "M24-A1: View decal overflow deterministically retains top 256 highest-priority decals");

            RenderDiagnostics diag;
            diag.BeginFrame(7u, 11u);
            RenderDecalDiagnostic dt{};
            dt.ActiveDecalCount = ov.ActiveViewDecals;
            dt.OmittedViewDecalCount = ov.OmittedViewDecals;
            dt.TileOverflowCount = 1u;
            dt.MaxTileOccupancy = 32u;
            dt.EffectiveDecalRoute = DecalRouteName(EffectiveDecalRoute::NativeDBuffer);
            dt.ProbeStorageSummary = "Octahedral(4)";
            diag.SetDecalDiagnostic(dt);
            const auto& frame = diag.GetFrame();
            M24_CHECK(frame.DecalTelemetry.ActiveDecalCount == 256u &&
                      frame.DecalTelemetry.OmittedViewDecalCount == 14u &&
                      frame.DecalTelemetry.TileOverflowCount == 1u &&
                      frame.DecalTelemetry.EffectiveDecalRoute == "NativeDBuffer" &&
                      frame.DecalTelemetry.ProbeStorageSummary == "Octahedral(4)",
                      "M24-A1: RenderDiagnostics records ActiveDecalCount, OmittedViewDecalCount, TileOverflowCount, ProbeStorageSummary & EffectiveDecalRoute");
        }

        // 7. M24-A2.2 Decal material eligibility, GPUBindlessMaterialRecord lowering & SceneExtraction
        {
            std::cout << "[M24-A2.2] Running decal material eligibility, record extraction & SceneExtraction tests...\n";
            auto resolver = [](const std::string& path, uint32_t, uint32_t fallback) -> uint32_t {
                if (path == "textures/decal_albedo.tga") return 42u;
                if (path == "textures/decal_nrm.tga") return 43u;
                if (path == "textures/decal_orm.tga") return 44u;
                return fallback;
            };

            // Flat Material (AssetDSL ORM + alpha opacity)
            const std::string flatMatSrc =
                "# KiteFileIdentity: 1 7001\n"
                "Material {\n"
                "    schemaVersion: 1\n"
                "    name: \"M_DecalFlat\"\n"
                "    surfaceType: \"Transparent\"\n"
                "    textureMode: \"ORM\"\n"
                "    albedoColor: [ 0.8, 0.4, 0.2, 0.65 ]\n"
                "    albedoMap: \"textures/decal_albedo.tga\"\n"
                "    normalMap: \"textures/decal_nrm.tga\"\n"
                "    ormMap: \"textures/decal_orm.tga\"\n"
                "    normalStrength: 1.25\n"
                "    roughness: 0.35\n"
                "    metallic: 0.1\n"
                "    uvTiling: [ 2.0, 3.0 ]\n"
                "    uvOffset: [ 0.1, 0.2 ]\n"
                "}\n";
            DecalExtractedMaterialRecord flatRec{};
            MaterialGraphDiagnostic diag{};
            M24_CHECK(MaterialGraphProgram::ExtractDecalMaterialRecord(flatMatSrc, flatRec, &diag, resolver),
                      "M24-A2.2: Flat PBR Material lowers to GPUBindlessMaterialRecord");
            M24_CHECK(flatRec.Eligibility.Eligible && !flatRec.Eligibility.Extracted.IsGraph &&
                      flatRec.PackedORM &&
                      std::abs(flatRec.BindlessRecord.BaseColor.a - 0.65f) < 1e-4f &&
                      std::abs(flatRec.BindlessRecord.UVAndCoat.x - 2.0f) < 1e-4f &&
                      std::abs(flatRec.BindlessRecord.UVAndCoat.y - 3.0f) < 1e-4f &&
                      flatRec.BindlessRecord.TextureIndices0.x == 42u &&
                      flatRec.BindlessRecord.TextureIndices0.y == 43u &&
                      flatRec.BindlessRecord.TextureIndices0.z == 44u,
                      "M24-A2.2: Flat PBR Material preserves opacity, ORM slot, UV transform & bindless indices");

            // Legacy YAML MaterialAsset
            const std::string legacyYamlSrc =
                "MaterialAsset:\n"
                "  SurfaceType: Transparent\n"
                "  AlbedoColor: [ 0.9 , 0.8 , 0.7 , 0.5 ]\n"
                "  AlbedoPath: textures/decal_albedo.tga\n"
                "  UseAlbedoMap: true\n"
                "  Roughness: 0.6\n";
            DecalExtractedMaterialRecord legacyRec{};
            M24_CHECK(MaterialGraphProgram::ExtractDecalMaterialRecord(legacyYamlSrc, legacyRec, &diag, resolver) &&
                      legacyRec.BindlessRecord.TextureIndices0.x == 42u &&
                      std::abs(legacyRec.BindlessRecord.BaseColor.a - 0.5f) < 1e-4f,
                      "M24-A2.2: Legacy MaterialAsset YAML is eligible for decals");

            // Restricted MaterialGraph (Constant + ParameterRef + direct InputUV -> SampleTexture2D + Tint Multiply + UnpackNormal + Opacity)
            auto buildRestrictedDecalGraph = []() {
                MaterialGraphDocument g = MaterialGraph::Create("M_DecalGraph");
                g.Identity = 81001ull;
                g.SurfaceType = "Transparent";
                const auto* masterDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
                g.Nodes[0].Inputs.clear();
                for (const auto& pin : masterDef->Signatures.back().Inputs) {
                    g.Nodes[0].Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
                }
                g.Parameters.push_back({ "Tint", { MaterialValueType::Float3, { 0.5f, 0.75f, 1.0f } }, {} });
                g.Parameters.push_back({ "Opacity", { MaterialValueType::Float, { 0.8f } }, {} });

                auto mk = [](uint64_t id, std::string type, std::vector<MaterialGraphPin> ins,
                             std::vector<MaterialGraphPin> outs, std::vector<MaterialNodeProperty> props = {},
                             std::vector<MaterialNodeProperty> attrs = {}) {
                    MaterialGraphNode n;
                    n.ID = id; n.Type = std::move(type);
                    n.Inputs = std::move(ins); n.Outputs = std::move(outs);
                    n.Properties = std::move(props); n.Attributes = std::move(attrs);
                    return n;
                };
                g.Nodes.push_back(mk(2, "InputUV", {}, {{ "uv", MaterialValueType::Float2, {}, {} }}));
                g.Nodes.push_back(mk(3, "SampleTexture2D",
                    {{ "uv", MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } }, {} }},
                    {{ "rgba", MaterialValueType::Float4, {}, {} },
                     { "rgb", MaterialValueType::Float3, {}, {} },
                     { "a", MaterialValueType::Float, {}, {} }},
                    {{ "texturePath", std::string("textures/decal_albedo.tga"), {} },
                     { "colorSpace", std::string("sRGB"), {} },
                     { "sampler", std::string("LinearRepeat"), {} },
                     { "fallback", std::string("White"), {} }}));
                g.Nodes.push_back(mk(4, "ParameterRef", {}, {{ "value", MaterialValueType::Float3, {}, {} }}, {},
                    {{ "parameter", std::string("Tint"), {} }}));
                g.Nodes.push_back(mk(5, "Multiply",
                    {{ "a", MaterialValueType::Float3, MaterialValue{ MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f } }, {} },
                     { "b", MaterialValueType::Float3, MaterialValue{ MaterialValueType::Float3, { 1.0f, 1.0f, 1.0f } }, {} }},
                    {{ "result", MaterialValueType::Float3, {}, {} }}));
                g.Nodes.push_back(mk(6, "ParameterRef", {}, {{ "value", MaterialValueType::Float, {}, {} }}, {},
                    {{ "parameter", std::string("Opacity"), {} }}));
                g.Nodes.push_back(mk(7, "Multiply",
                    {{ "a", MaterialValueType::Float, MaterialValue{ MaterialValueType::Float, { 1.0f } }, {} },
                     { "b", MaterialValueType::Float, MaterialValue{ MaterialValueType::Float, { 1.0f } }, {} }},
                    {{ "result", MaterialValueType::Float, {}, {} }}));
                g.Nodes.push_back(mk(8, "SampleTexture2D",
                    {{ "uv", MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } }, {} }},
                    {{ "rgba", MaterialValueType::Float4, {}, {} },
                     { "rgb", MaterialValueType::Float3, {}, {} },
                     { "a", MaterialValueType::Float, {}, {} }},
                    {{ "texturePath", std::string("textures/decal_nrm.tga"), {} },
                     { "colorSpace", std::string("Linear"), {} },
                     { "sampler", std::string("LinearRepeat"), {} },
                     { "fallback", std::string("FlatNormal"), {} }}));
                g.Nodes.push_back(mk(9, "UnpackNormal",
                    {{ "rgb", MaterialValueType::Float3, MaterialValue{ MaterialValueType::Float3, { 0.5f, 0.5f, 1.0f } }, {} }},
                    {{ "normal", MaterialValueType::Float3, {}, {} }}));

                g.Connections = {
                    {{ 2, "uv" }, { 3, "uv" }, {}},
                    {{ 3, "rgb" }, { 5, "a" }, {}},
                    {{ 4, "value" }, { 5, "b" }, {}},
                    {{ 5, "result" }, { 1, "BaseColor" }, {}},
                    {{ 3, "a" }, { 7, "a" }, {}},
                    {{ 6, "value" }, { 7, "b" }, {}},
                    {{ 7, "result" }, { 1, "Opacity" }, {}},
                    {{ 8, "rgb" }, { 9, "rgb" }, {}},
                    {{ 9, "normal" }, { 1, "Normal" }, {}}
                };
                return g;
            };

            const MaterialGraphDocument graphDoc = buildRestrictedDecalGraph();
            DecalExtractedMaterialRecord graphRec{};
            const std::unordered_map<std::string, MaterialValue> overrides{
                { "Opacity", MaterialValue{ MaterialValueType::Float, { 0.42f } } }
            };
            M24_CHECK(MaterialGraphProgram::ExtractDecalMaterialRecord(
                          graphDoc, graphRec, &diag, resolver, 0u, 1u, 2u, 3u, &overrides) &&
                      graphRec.Eligibility.Eligible &&
                      graphRec.Eligibility.Extracted.IsGraph &&
                      std::abs(graphRec.BindlessRecord.BaseColor.r - 0.5f) < 1e-4f &&
                      std::abs(graphRec.BindlessRecord.BaseColor.a - 0.42f) < 1e-4f &&
                      graphRec.BindlessRecord.TextureIndices0.x == 42u &&
                      graphRec.BindlessRecord.TextureIndices0.y == 43u,
                      "M24-A2.2: Restricted MaterialGraph with Tint Multiply + UnpackNormal + Opacity lowers cleanly with overrides");

            // Rejection checks: custom shader, procedural, UV math, refraction, particle, opacity mismatch
            DecalMaterialEligibility badElig{};
            M24_CHECK(!MaterialGraphHLSL::ValidateDecalMaterialEligibility(
                          "Material { useCustomShader: true customShaderPath: \"shaders/Custom.hlsl\" }",
                          badElig, &diag) &&
                      badElig.DiagnosticCode == "DECAL_MAT_CUSTOM_SHADER",
                      "M24-A2.2: Custom shader flat material rejected with DECAL_MAT_CUSTOM_SHADER");
            M24_CHECK(!MaterialGraphHLSL::ValidateDecalMaterialEligibility(
                          "Material { surfaceType: \"Transparent\" refractionEnabled: true }",
                          badElig, &diag) &&
                      badElig.DiagnosticCode == "DECAL_MAT_REFRACTION_UNSUPPORTED",
                      "M24-A2.2: Refractive flat material rejected with DECAL_MAT_REFRACTION_UNSUPPORTED");
            {
                DecalMaterialEligibility defaultSavedElig{};
                MaterialGraphDiagnostic defaultDiag{};
                M24_CHECK(MaterialGraphHLSL::ValidateDecalMaterialEligibility(
                              "Material { surfaceType: \"Opaque\" refractionEnabled: false refractionStrength: 1.0 subsurfaceEnabled: false absorptionEnabled: false dispersion: 0.0 }",
                              defaultSavedElig, &defaultDiag) &&
                          defaultSavedElig.Eligible,
                          "M24-B1.2: Standard saved flat Material with disabled refraction and dormant strength=1 remains decal-eligible");
            }

            // Procedural graph (Fresnel)
            {
                auto procDoc = MaterialGraph::Create("ProcFresnel");
                MaterialGraphNode fr;
                fr.ID = 20; fr.Type = "Fresnel";
                fr.Inputs = {{ "normal", MaterialValueType::Float3, MaterialValue{ MaterialValueType::Float3, { 0.0f, 0.0f, 1.0f } }, {} },
                             { "power", MaterialValueType::Float, MaterialValue{ MaterialValueType::Float, { 3.0f } }, {} }};
                fr.Outputs = {{ "result", MaterialValueType::Float, {}, {} }};
                procDoc.Nodes.push_back(fr);
                procDoc.Connections.push_back({{ 20, "result" }, { 1, "Roughness" }, {}});
                M24_CHECK(!MaterialGraphHLSL::ValidateDecalMaterialEligibility(procDoc, badElig, &diag) &&
                          badElig.DiagnosticCode == "DECAL_MAT_PROCEDURAL_NODE",
                          "M24-A2.2: Procedural Fresnel MaterialGraph rejected with DECAL_MAT_PROCEDURAL_NODE");
            }
            // UV-math graph (TilingAndOffset)
            {
                auto uvDoc = buildRestrictedDecalGraph();
                MaterialGraphNode to;
                to.ID = 30; to.Type = "TilingAndOffset";
                to.Inputs = {{ "uv", MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } }, {} },
                             { "tiling", MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, { 2.0f, 2.0f } }, {} },
                             { "offset", MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } }, {} }};
                to.Outputs = {{ "uv", MaterialValueType::Float2, {}, {} }};
                uvDoc.Nodes.push_back(to);
                uvDoc.Connections[0] = {{ 30, "uv" }, { 3, "uv" }, {}};
                M24_CHECK(!MaterialGraphHLSL::ValidateDecalMaterialEligibility(uvDoc, badElig, &diag) &&
                          badElig.DiagnosticCode == "DECAL_MAT_UV_MATH_UNSUPPORTED",
                          "M24-A2.2: UV-math TilingAndOffset MaterialGraph rejected with DECAL_MAT_UV_MATH_UNSUPPORTED");
            }
            // Refraction graph (RefractionStrength)
            {
                auto refrDoc = buildRestrictedDecalGraph();
                MaterialGraphNode c;
                c.ID = 40; c.Type = "Constant";
                c.Properties = {{ "value", MaterialValue{ MaterialValueType::Float, { 0.35f } }, {} }};
                c.Outputs = {{ "value", MaterialValueType::Float, {}, {} }};
                refrDoc.Nodes.push_back(c);
                refrDoc.Connections.push_back({{ 40, "value" }, { 1, "RefractionStrength" }, {}});
                M24_CHECK(!MaterialGraphHLSL::ValidateDecalMaterialEligibility(refrDoc, badElig, &diag) &&
                          badElig.DiagnosticCode == "DECAL_MAT_REFRACTION_UNSUPPORTED",
                          "M24-A2.2: Refractive MaterialGraph rejected with DECAL_MAT_REFRACTION_UNSUPPORTED");
            }
            // Particle graph (ParticleColor)
            {
                auto partDoc = MaterialGraph::Create("PartGraph");
                MaterialGraphNode pc;
                pc.ID = 50; pc.Type = "ParticleColor";
                pc.Outputs = {{ "rgba", MaterialValueType::Float4, {}, {} },
                              { "rgb", MaterialValueType::Float3, {}, {} },
                              { "a", MaterialValueType::Float, {}, {} }};
                partDoc.Nodes.push_back(pc);
                partDoc.Connections.push_back({{ 50, "rgb" }, { 1, "BaseColor" }, {}});
                M24_CHECK(!MaterialGraphHLSL::ValidateDecalMaterialEligibility(partDoc, badElig, &diag) &&
                          badElig.DiagnosticCode == "DECAL_MAT_PARTICLE_NODE",
                          "M24-A2.2: Particle MaterialGraph rejected with DECAL_MAT_PARTICLE_NODE");
            }
            // Custom node lacking decal lowering (CustomHLSL registered extension)
            {
                MaterialNodeRegistry customReg = MaterialNodeRegistry::Builtins();
                MaterialNodeDefinition customDef;
                customDef.Type = "CustomDecalNode";
                customDef.Role = MaterialNodeRole::Operation;
                MaterialNodePinDefinition outPin;
                outPin.Name = "out"; outPin.Type = MaterialValueType::Float3;
                customDef.Signatures.push_back({ {}, { outPin } });
                M24_CHECK(customReg.Register(std::move(customDef)), "Register custom test node");
                auto customDoc = MaterialGraph::Create("CustomNodeGraph");
                MaterialGraphNode cn;
                cn.ID = 60; cn.Type = "CustomDecalNode";
                cn.Outputs = {{ "out", MaterialValueType::Float3, {}, {} }};
                customDoc.Nodes.push_back(cn);
                customDoc.Connections.push_back({{ 60, "out" }, { 1, "BaseColor" }, {}});
                M24_CHECK(!MaterialGraphHLSL::ValidateDecalMaterialEligibility(customDoc, badElig, &diag, customReg) &&
                          badElig.DiagnosticCode == "DECAL_MAT_CUSTOM_SHADER",
                          "M24-A2.2: Custom node without decal lowering rejected with DECAL_MAT_CUSTOM_SHADER");
            }

            // SceneExtraction: frustum culling + ascending (Priority, SortOrder, StableUUID, EntityID) + StorageMode + DecalReceiverMask
            {
                Scene scene;
                PerspectiveCamera cam(60.0f, 16.0f / 9.0f, 0.1f, 50.0f);
                cam.SetPosition(glm::vec3(0.0f, 0.0f, 0.0f));
                cam.SetRotation(glm::vec3(0.0f, 0.0f, 0.0f));

                auto addDecal = [&](const char* name, UUID uuid, glm::vec3 pos, int32_t prio, int32_t order,
                                    bool enabled = true, bool editorOnly = false) {
                    Entity e = scene.CreateEntityWithUUID(uuid, name);
                    e.GetComponent<TransformComponent>().Translation = pos;
                    auto& d = e.AddComponent<DecalVolumeComponent>();
                    d.Priority = prio;
                    d.SortOrder = order;
                    d.Enabled = enabled;
                    d.EditorOnly = editorOnly;
                    d.MaterialPath = "materials/M_DecalFlat.kiteasset";
                    d.BoxExtents = glm::vec3(2.0f, 2.0f, 2.0f);
                    return e;
                };

                addDecal("D_HighPrio", UUID(100), glm::vec3(0.0f, 0.0f, -10.0f), 5, 0);
                addDecal("D_LowTieUUID20", UUID(20), glm::vec3(0.0f, 0.0f, -12.0f), 1, 2);
                addDecal("D_LowTieUUID10", UUID(10), glm::vec3(0.0f, 0.0f, -14.0f), 1, 2);
                addDecal("D_Lowest", UUID(300), glm::vec3(0.0f, 0.0f, -8.0f), 1, -3);
                addDecal("D_BehindCam", UUID(400), glm::vec3(0.0f, 0.0f, 20.0f), 0, 0);
                addDecal("D_FarOutside", UUID(500), glm::vec3(500.0f, 0.0f, -10.0f), 0, 0);
                addDecal("D_Disabled", UUID(600), glm::vec3(0.0f, 0.0f, -10.0f), 0, 0, false, false);
                addDecal("D_EditorOnly", UUID(700), glm::vec3(0.0f, 0.0f, -10.0f), 2, 0, true, true);

                Entity receiverOff = scene.CreateEntity("Mesh_NoDecals");
                auto& mcOff = receiverOff.AddComponent<MeshInstance3D>();
                mcOff.AssetPath = "builtin://cube";
                mcOff.ReceiveDecals = false;
                mcOff.DecalReceiverMask = 0xFFFFFFFFu;

                Entity receiverMasked = scene.CreateEntity("Mesh_MaskedDecals");
                auto& mcMask = receiverMasked.AddComponent<MeshInstance3D>();
                mcMask.AssetPath = "builtin://cube";
                mcMask.ReceiveDecals = true;
                mcMask.DecalReceiverMask = 0x5u;

                Entity probeE = scene.CreateEntity("Probe_Octahedral");
                auto& pc = probeE.AddComponent<ReflectionProbeComponent>();
                pc.StorageMode = ReflectionProbeStorageMode::Octahedral;

                SceneExtractionOptions gameplayOpts;
                gameplayOpts.CameraOverride = &cam;
                gameplayOpts.IsGameplayViewOverride = true;
                const RenderWorld gpWorld = ExtractRenderWorld(scene, gameplayOpts);
                M24_CHECK(gpWorld.Decals.size() == 4u,
                          "M24-A2.2: Gameplay SceneExtraction keeps 4 in-frustum enabled runtime decals and culls behind/outside/disabled/editor-only");
                M24_CHECK(gpWorld.Decals[0].StableUUID == UUID(300) &&
                          gpWorld.Decals[1].StableUUID == UUID(10) &&
                          gpWorld.Decals[2].StableUUID == UUID(20) &&
                          gpWorld.Decals[3].StableUUID == UUID(100),
                          "M24-A2.2: Decals sorted in ascending (Priority, SortOrder, StableUUID, EntityID) order");
                const glm::vec4 roundTripPt = gpWorld.Decals[0].WorldToLocal * (gpWorld.Decals[0].WorldTransform * glm::vec4(0.5f, -0.5f, 0.25f, 1.0f));
                M24_CHECK(glm::distance(glm::vec3(roundTripPt), glm::vec3(0.5f, -0.5f, 0.25f)) < 1e-4f,
                          "M24-A2.2: RenderDecalVolume WorldToLocal is exact inverse of BoxExtents-scaled WorldTransform");
                M24_CHECK(gpWorld.ReflectionProbes.size() == 1u &&
                          gpWorld.ReflectionProbes[0].StorageMode == ReflectionProbeStorageMode::Octahedral,
                          "M24-A2.2: Extraction preserves ReflectionProbeComponent::StorageMode");
                bool foundOff = false, foundMask = false;
                for (const auto& m : gpWorld.Meshes) {
                    if (m.EntityID == static_cast<uint32_t>(receiverOff)) { foundOff = (m.DecalReceiverMask == 0u); }
                    if (m.EntityID == static_cast<uint32_t>(receiverMasked)) { foundMask = (m.DecalReceiverMask == 0x5u); }
                }
                M24_CHECK(foundOff && foundMask,
                          "M24-A2.2: Extraction maps MeshInstance3D ReceiveDecals/DecalReceiverMask cleanly");

                SceneExtractionOptions editorOpts;
                editorOpts.CameraOverride = &cam;
                editorOpts.IsGameplayViewOverride = false;
                const RenderWorld edWorld = ExtractRenderWorld(scene, editorOpts);
                M24_CHECK(edWorld.Decals.size() == 5u,
                          "M24-A2.2: Editor view retains EditorOnly decals while culling out-of-frustum/disabled ones");
            }
        }

        // 11. M24-B2.1 Derived POT Octahedral storage dimensions, byte budgets & precedence policy
        {
            using namespace ReflectionCaptureContract;
            M24_CHECK(ComputeOctahedralMip0Size(128u) == 256u &&
                      ComputeOctahedralMip0Size(64u) == 128u &&
                      ComputeOctahedralMip0Size(16u) == 32u &&
                      ComputeOctahedralMip0Size(48u) == 0u &&
                      ComputeOctahedralMipCount(256u, 5u) == 5u &&
                      ComputeOctahedralMipCount(128u, 5u) == 5u &&
                      ComputeOctahedralMipCount(32u, 5u) == 4u && // 32, 16, 8, 4 (coarsest >= 4x4)
                      ComputeOctahedralMipCount(2u, 5u) == 0u,
                      "M24-B2.1: Octahedral POT sizing enforces Cube N -> Oct 2*N and coarsest mip >= 4x4");

            const uint64_t cubeBytes128 = EstimateCubemapTextureBytes(128u, 5u, nri::Format::RGBA16_SFLOAT);
            const uint64_t octBytes128 = EstimateOctahedralTextureBytes(256u, 5u, nri::Format::RGBA16_SFLOAT);
            const double savingPct = 100.0 * (1.0 - static_cast<double>(octBytes128) / static_cast<double>(cubeBytes128));
            M24_CHECK(cubeBytes128 == 1047552ull &&
                      octBytes128 == 698368ull &&
                      savingPct >= 25.0,
                      "M24-B2.1: Derived POT Octahedral storage saves ~33.3% resident bytes (>= 25%) vs TextureCube");

            const auto glPolicy = RenderBackendPolicy::FromBackend(RendererBackendType::OpenGL_Compatibility);
            const auto vkPolicy = RenderBackendPolicy::FromBackend(RendererBackendType::ModernRHI_Vulkan);
            SceneRenderSettings globalOctSettings{};
            globalOctSettings.ProbeStorageMode = ReflectionProbeStorageMode::Octahedral;
            SceneRenderSettings globalCubeSettings{};
            globalCubeSettings.ProbeStorageMode = ReflectionProbeStorageMode::Cubemap;
            SceneRenderSettings globalAutoSettings{};
            globalAutoSettings.ProbeStorageMode = ReflectionProbeStorageMode::Auto;

            RenderReflectionProbe probeAuto{};
            probeAuto.StorageMode = ReflectionProbeStorageMode::Auto;
            RenderReflectionProbe probePinCube{};
            probePinCube.StorageMode = ReflectionProbeStorageMode::Cubemap;
            RenderReflectionProbe probePinOct{};
            probePinOct.StorageMode = ReflectionProbeStorageMode::Octahedral;

            std::string reason;
            M24_CHECK(ResolveProbeEffectiveStorageMode(vkPolicy, globalOctSettings, probeAuto, &reason) == ReflectionProbeStorageMode::Octahedral &&
                      reason.empty() &&
                      ResolveProbeEffectiveStorageMode(vkPolicy, globalOctSettings, probePinCube, &reason) == ReflectionProbeStorageMode::Cubemap &&
                      ResolveProbeEffectiveStorageMode(vkPolicy, globalCubeSettings, probePinOct, &reason) == ReflectionProbeStorageMode::Cubemap &&
                      reason == "global_settings_cubemap_override" &&
                      ResolveProbeEffectiveStorageMode(vkPolicy, globalAutoSettings, probePinOct, &reason) == ReflectionProbeStorageMode::Octahedral &&
                      ResolveProbeEffectiveStorageMode(glPolicy, globalOctSettings, probePinOct, &reason) == ReflectionProbeStorageMode::Cubemap &&
                      reason == "octahedral_unavailable_on_backend",
                      "M24-B2.1: ResolveProbeEffectiveStorageMode honors global/per-probe precedence and GL fallback reasons");
        }

        std::cout << "PASS M24ContractPolicyCPU\n";
        return true;
    }

    bool TestGPUContractsAndReflection(RHIType backendType) {
        const char* backendName = (backendType == RHIType::Vulkan) ? "vulkan" : "dx12";
        std::cout << "[M24-A1] Running GPU contract, shader parity & ViewTargets test on " << backendName << "...\n";

        RHIDeviceDesc desc{};
        desc.PreferredBackend = backendType;
        desc.EnableValidation = true;
        desc.Headless = true;
        auto& device = RHIDevice::Get();
        if (!device.Init(desc)) {
            std::cerr << "FAIL: Could not initialize " << backendName << " RHI device.\n";
            return false;
        }

        bool ok = true;
        auto finish = [&](bool result) {
            RHIMaterial::ReleaseDefaultTextures();
            device.Shutdown();
            return result;
        };

        // 1. DefaultTransparentBlackTexture upload & GPU readback == (0, 0, 0, 0)
        {
            auto transparentBlack = RHIMaterial::GetDefaultTransparentBlackTexture();
            if (!transparentBlack || !transparentBlack->IsValid() || !transparentBlack->GetSRV()) {
                std::cerr << "FAIL: GetDefaultTransparentBlackTexture returned invalid texture\n";
                return finish(false);
            }
            const auto& core = device.GetNRICore();
            const auto& alignment = core.GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment;
            auto alignUp = [](uint32_t value, uint32_t multiple) {
                return multiple > 1u ? ((value + multiple - 1u) / multiple * multiple) : value;
            };
            nri::TextureDataLayoutDesc dstLayout{};
            dstLayout.rowPitch = alignUp(4u, alignment.uploadBufferTextureRow);
            dstLayout.slicePitch = alignUp(dstLayout.rowPitch, alignment.uploadBufferTextureSlice);

            RHIBufferDesc rbDesc{};
            rbDesc.Size = dstLayout.slicePitch;
            rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "TransparentBlackReadback";
            RHIBuffer readback;
            if (!readback.Init(rbDesc)) {
                std::cerr << "FAIL: Could not init readback buffer\n";
                return finish(false);
            }
            RHICommandBuffer cmd;
            if (!cmd.Init() || !cmd.Begin()) return finish(false);
            cmd.TransitionTexture(transparentBlack->GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
            nri::TextureRegionDesc srcRegion{};
            srcRegion.width = 1u;
            srcRegion.height = 1u;
            srcRegion.depth = 1u;
            cmd.ReadbackTextureToBuffer(*readback.GetNative(), dstLayout, *transparentBlack->GetNative(), srcRegion);
            cmd.TransitionTexture(transparentBlack->GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
            if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
                std::cerr << "FAIL: Readback submit failed\n";
                return finish(false);
            }
            const auto* mapped = static_cast<const uint8_t*>(readback.Map(0ull, 4ull));
            if (!mapped) {
                std::cerr << "FAIL: Could not map readback buffer\n";
                return finish(false);
            }
            const bool isZero = (mapped[0] == 0u && mapped[1] == 0u && mapped[2] == 0u && mapped[3] == 0u);
            readback.Unmap();
            if (!isZero) {
                std::cerr << "FAIL: GetDefaultTransparentBlackTexture alpha/channels were non-zero\n";
                return finish(false);
            }
        }

        // 2. RHIViewTargets ReflectionEnvironment & ReflectionResponse Storage UAV enablement
        {
            RHIViewTargets vt;
            RHIViewTargetDesc vtd{};
            vtd.Width = 64u;
            vtd.Height = 64u;
            vtd.ColorFormat = RHITextureFormat::RGBA8_UNORM;
            vtd.DepthFormat = RHITextureFormat::D32_FLOAT;
            vtd.HDR = true;
            vtd.EnableDepth = true;
            vtd.EnableReflectionTerms = true;
            if (!vt.Configure(vtd) || !vt.Validate()) {
                std::cerr << "FAIL: RHIViewTargets Configure/Validate failed with EnableReflectionTerms\n";
                return finish(false);
            }
            auto* envTex = vt.Get(RHIViewTarget::ReflectionEnvironment);
            auto* respTex = vt.Get(RHIViewTarget::ReflectionResponse);
            const bool hasStorage = envTex && respTex &&
                ((static_cast<uint32_t>(envTex->GetDesc().Usage) & static_cast<uint32_t>(RHITextureUsage::Storage)) != 0u) &&
                ((static_cast<uint32_t>(respTex->GetDesc().Usage) & static_cast<uint32_t>(RHITextureUsage::Storage)) != 0u) &&
                envTex->GetUAV() != nullptr && respTex->GetUAV() != nullptr;
            if (!hasStorage) {
                std::cerr << "FAIL: ReflectionEnvironment/ReflectionResponse missing Storage UAV\n";
                return finish(false);
            }
        }

        // 3. DXIL + SPIR-V Shader Compilation & space4 / space8 / space2 parity
        {
            auto& compiler = RHIShaderCompiler::Get();
            if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
                std::cerr << "FAIL: RHIShaderCompiler init failed\n";
                return finish(false);
            }
            const std::filesystem::path shaderDir(KITE_SHADER_DIR);
            std::string fwdSrc, visSrc, visBinSrc, velSrc, octSrc;
            if (!ReadShaderText(shaderDir / "ForwardPBR.hlsl", fwdSrc) ||
                !ReadShaderText(shaderDir / "VisBufferResolve.hlsl", visSrc) ||
                !ReadShaderText(shaderDir / "VisBufferBinning.hlsl", visBinSrc) ||
                !ReadShaderText(shaderDir / "Velocity.hlsl", velSrc) ||
                !ReadShaderText(shaderDir / "OctahedralPrefilter.hlsl", octSrc)) {
                std::cerr << "FAIL: Could not load core HLSL shaders\n";
                return finish(false);
            }

            const std::vector<std::string> incDirs = { shaderDir.string() };
            auto compileBoth = [&](const std::string& src, const char* file, const char* entry, RHIShaderStage stage,
                                   RHIShaderCompileResult& outDxil, RHIShaderCompileResult& outSpv) -> bool {
                RHIShaderCompileDesc dx{};
                dx.Source = src;
                dx.SourcePath = (shaderDir / file).string();
                dx.EntryPoint = entry;
                dx.Stage = stage;
                dx.Format = RHIShaderFormat::DXIL;
                dx.ShaderModel = "6_0";
                dx.HLSLVersion = "2021";
                dx.IncludeDirs = incDirs;
                outDxil = compiler.Compile(dx);
                if (!outDxil.Success) {
                    std::cerr << "FAIL DXIL compile (" << file << ":" << entry << "): " << outDxil.ErrorMessage << "\n";
                    return false;
                }
                RHIShaderCompileDesc sp = dx;
                sp.Format = RHIShaderFormat::SPIRV;
                outSpv = compiler.Compile(sp);
                if (!outSpv.Success) {
                    std::cerr << "FAIL SPIRV compile (" << file << ":" << entry << "): " << outSpv.ErrorMessage << "\n";
                    return false;
                }
                if (outDxil.Reflection.ConstantBuffers.size() != outSpv.Reflection.ConstantBuffers.size()) {
                    std::cerr << "FAIL reflection parity CB count mismatch on " << file << "\n";
                    return false;
                }
                if (outDxil.Reflection.Resources.size() != outSpv.Reflection.Resources.size()) {
                    std::cerr << "FAIL reflection parity resource count mismatch on " << file
                              << " (dxil=" << outDxil.Reflection.Resources.size()
                              << ", spv=" << outSpv.Reflection.Resources.size() << ")\n";
                    return false;
                }
                for (const auto& dr : outDxil.Reflection.Resources) {
                    const auto* sr = outSpv.Reflection.FindResource(dr.Name);
                    if (!sr || sr->Space != dr.Space || sr->BindPoint != dr.BindPoint || sr->Type != dr.Type) {
                        std::cerr << "FAIL reflection parity across space0..9 for resource '" << dr.Name
                                  << "' on " << file << "\n";
                        return false;
                    }
                }
                return true;
            };

            RHIShaderCompileResult fwdDxil, fwdSpv, visDxil, visSpv, binClearDxil, binClearSpv, binClsDxil, binClsSpv, velDxil, velSpv;
            RHIShaderCompileResult octPreDxil, octPreSpv, octBdrDxil, octBdrSpv;
            if (!compileBoth(fwdSrc, "ForwardPBR.hlsl", "PSMain", RHIShaderStage::Fragment, fwdDxil, fwdSpv) ||
                !compileBoth(visSrc, "VisBufferResolve.hlsl", "CSMain", RHIShaderStage::Compute, visDxil, visSpv) ||
                !compileBoth(visBinSrc, "VisBufferBinning.hlsl", "CSBinClear", RHIShaderStage::Compute, binClearDxil, binClearSpv) ||
                !compileBoth(visBinSrc, "VisBufferBinning.hlsl", "CSBinClassify", RHIShaderStage::Compute, binClsDxil, binClsSpv) ||
                !compileBoth(velSrc, "Velocity.hlsl", "PSMesh", RHIShaderStage::Fragment, velDxil, velSpv) ||
                !compileBoth(octSrc, "OctahedralPrefilter.hlsl", "PrefilterOctahedralMipCS", RHIShaderStage::Compute, octPreDxil, octPreSpv) ||
                !compileBoth(octSrc, "OctahedralPrefilter.hlsl", "FillOctahedralBorderCS", RHIShaderStage::Compute, octBdrDxil, octBdrSpv)) {
                return finish(false);
            }

            // M24-B1.1: Verify out_ReflectionEnvironment (u11, space2) & out_ReflectionResponse (u12, space2)
            // exist consistently in both VisBufferResolve.hlsl and VisBufferBinning.hlsl
            for (const auto* refl : { &visDxil.Reflection, &visSpv.Reflection, &binClsDxil.Reflection, &binClsSpv.Reflection }) {
                const auto* envRes = refl->FindResource("out_ReflectionEnvironment");
                const auto* respRes = refl->FindResource("out_ReflectionResponse");
                if (!envRes || envRes->Space != 2u || envRes->BindPoint != 11u ||
                    !respRes || respRes->Space != 2u || respRes->BindPoint != 12u) {
                    std::cerr << "FAIL: VisBuffer space2 reflection output UAVs (u11/u12) missing or misbound\n";
                    return finish(false);
                }
            }

            // M24-C2.1: Verify Velocity.hlsl PSMesh binds space2 t0/t1 and VisBufferResolve.hlsl binds space8 t8 consistently
            for (const auto* refl : { &velDxil.Reflection, &velSpv.Reflection }) {
                const auto* currDec = refl->FindResource("u_CurrDecalCorrespondenceHash");
                const auto* prevDec = refl->FindResource("u_PrevDecalCorrespondenceHash");
                if (!currDec || currDec->Space != 2u || currDec->BindPoint != 0u ||
                    !prevDec || prevDec->Space != 2u || prevDec->BindPoint != 1u) {
                    std::cerr << "FAIL: Velocity.hlsl space2 decal correspondence SRVs (t0/t1) missing or misbound\n";
                    return finish(false);
                }
            }
            for (const auto* refl : { &visDxil.Reflection, &visSpv.Reflection }) {
                const auto* decCorr = refl->FindResource("g_DecalCorrespondenceHash");
                if (!decCorr || decCorr->Space != 8u || decCorr->BindPoint != 8u) {
                    std::cerr << "FAIL: VisBufferResolve.hlsl space8 t8 g_DecalCorrespondenceHash missing or misbound\n";
                    return finish(false);
                }
            }

            // Test MaterialSurfaceShader engine resource recognition on space4 t9..t15
            for (uint32_t bp = 9u; bp <= 15u; ++bp) {
                static constexpr const char* kExpected[7] = {
                    "u_ReflectionProbeOct0", "u_ReflectionProbeOct1",
                    "u_ReflectionProbeOct2", "u_ReflectionProbeOct3",
                    "u_DecalDBufferBaseColor", "u_DecalDBufferNormal", "u_DecalDBufferRoughMetalWeight"
                };
                RHIShaderResourceBinding b{};
                b.Type = RHIResourceType::Texture;
                b.Space = 4u;
                b.BindPoint = bp;
                b.Name = kExpected[bp - 9u];
                if (!IsMaterialSurfaceEngineResource(b)) {
                    std::cerr << "FAIL: IsMaterialSurfaceEngineResource rejected space4 t" << bp << "\n";
                    return finish(false);
                }
            }
        }

        // 4. VisibilityBufferPass live layout & M23 validation check on GPU backend
        {
            VisibilityBufferPass pass;
            if (!pass.Init()) {
                std::cerr << "FAIL: VisibilityBufferPass::Init failed: " << pass.GetDiagnostic() << "\n";
                return finish(false);
            }
            const auto& rVal = pass.GetResolveLayoutValidation();
            ok = rVal.Valid && rVal.RootDwords < MaxD3D12RootSignatureDwords;
            pass.Shutdown();
            if (!ok) {
                std::cerr << "FAIL: VisibilityBufferPass resolve validation failed (" << rVal.RootDwords << " DWORDs): "
                          << rVal.Diagnostic << "\n";
                return finish(false);
            }
        }

        std::cout << "PASS M24ContractPolicy_" << backendName << "\n";
        return finish(true);
    }
} // namespace

int main(int argc, char** argv) {
    const std::string mode = (argc > 1) ? argv[1] : "cpu";
    if (mode == "cpu") {
        return TestCPUContractsAndPolicy() ? 0 : 1;
    }
    if (mode == "dx12") {
        return TestGPUContractsAndReflection(Kite::RHI::RHIType::Direct3D12) ? 0 : 1;
    }
    if (mode == "vulkan") {
        return TestGPUContractsAndReflection(Kite::RHI::RHIType::Vulkan) ? 0 : 1;
    }
    std::cerr << "Usage: KiteM24ContractAndPolicyTests [cpu|dx12|vulkan]\n";
    return 1;
}
