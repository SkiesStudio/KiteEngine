#include <Kite/DecalData.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/MaterialSurfaceShader.hpp>
#include <Kite/ReflectionService.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderCapabilities.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderTransientGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/Types.hpp>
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
            std::string fwdSrc, visSrc, velSrc;
            if (!ReadShaderText(shaderDir / "ForwardPBR.hlsl", fwdSrc) ||
                !ReadShaderText(shaderDir / "VisBufferResolve.hlsl", visSrc) ||
                !ReadShaderText(shaderDir / "Velocity.hlsl", velSrc)) {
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

            RHIShaderCompileResult fwdDxil, fwdSpv, visDxil, visSpv, velDxil, velSpv;
            if (!compileBoth(fwdSrc, "ForwardPBR.hlsl", "PSMain", RHIShaderStage::Fragment, fwdDxil, fwdSpv) ||
                !compileBoth(visSrc, "VisBufferResolve.hlsl", "CSMain", RHIShaderStage::Compute, visDxil, visSpv) ||
                !compileBoth(velSrc, "Velocity.hlsl", "PSMesh", RHIShaderStage::Fragment, velDxil, velSpv)) {
                return finish(false);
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
