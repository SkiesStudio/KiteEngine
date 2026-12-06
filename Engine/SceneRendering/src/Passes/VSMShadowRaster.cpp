#include "VSMShadowRaster.hpp"

#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <vector>

namespace Kite::Passes {

    namespace {

        struct alignas(16) VSMSWRasterPushConstants {
            uint32_t PoolDim = kVSMPhysicalPoolDim;
            uint32_t PageSizeTexels = kVSMPageSizeTexels;
            uint32_t TilesPerAxis = kVSMPhysicalPoolTilesPerAxis;
            uint32_t MaxSWBins = kVSMMaxTileBins;
        };
        static_assert(sizeof(VSMSWRasterPushConstants) == 16u, "VSMSWRasterPushConstants must be 16 bytes");

        struct alignas(16) VSMFinalizePageTablePush {
            uint32_t EntryCount = 0u;
            uint32_t ValidBit = kVSMPageFlagValid;
            uint32_t DirtyBit = kVSMPageFlagDirty;
            uint32_t Pad0 = 0u;
        };
        static_assert(sizeof(VSMFinalizePageTablePush) == 16u, "VSMFinalizePageTablePush must be 16 bytes");

        struct alignas(16) VSMHWRasterPushConstants {
            uint32_t PoolDim = kVSMPhysicalPoolDim;
            uint32_t PageSizeTexels = kVSMPageSizeTexels;
            uint32_t TilesPerAxis = kVSMPhysicalPoolTilesPerAxis;
            uint32_t MaxHWBins = kVSMMaxTileBins;
            uint32_t TimeSecBits = 0u;
            uint32_t Flags = 0u;
            uint32_t Pad0 = 0u;
            uint32_t Pad1 = 0u;
        };
        static_assert(sizeof(VSMHWRasterPushConstants) == 32u, "VSMHWRasterPushConstants must be 32 bytes");

        uint32_t PackShaderTimeBits(float seconds) noexcept {
            const float safe = std::isfinite(seconds) ? seconds : 0.0f;
            uint32_t bits = 0u;
            std::memcpy(&bits, &safe, sizeof(bits));
            return bits;
        }

        uint64_t ComputeCutoutMaterialGen(const RHI::RHIMaterial& mat) noexcept {
            const auto& d = mat.GetDesc();
            const uint32_t alphaBits = std::bit_cast<uint32_t>(d.AlphaCutoff);
            const uint32_t baseR = std::bit_cast<uint32_t>(d.BaseColor.r);
            const uint32_t baseA = std::bit_cast<uint32_t>(d.BaseColor.a);
            const uint32_t uvSx = std::bit_cast<uint32_t>(d.UVScale.x);
            const uint32_t uvSy = std::bit_cast<uint32_t>(d.UVScale.y);
            const uint32_t uvOx = std::bit_cast<uint32_t>(d.UVOffset.x);
            const uint32_t uvOy = std::bit_cast<uint32_t>(d.UVOffset.y);
            uint64_t h = static_cast<uint64_t>(d.SurfaceType) ^
                         (static_cast<uint64_t>(d.ShadingModel) << 8u) ^
                         (static_cast<uint64_t>(alphaBits) << 16u);
            h ^= (static_cast<uint64_t>(baseR) * 0x9E3779B97F4A7C15ull) ^
                 (static_cast<uint64_t>(baseA) * 0xBF58476D1CE4E5B9ull) ^
                 (static_cast<uint64_t>(uvSx ^ uvSy) * 0x94D049BB133111EBull) ^
                 static_cast<uint64_t>(uvOx ^ uvOy);
            return h == 0ull ? 1ull : h;
        }

    } // namespace

    VSMShadowRaster::VSMShadowRaster()
        : m_StagePass(*this) {}

    bool VSMShadowRaster::Init(RHI::RHIDevice& device) {
        if (m_Initialized && m_Device == &device && m_DeviceEpoch == device.GetEpoch()) {
            return true;
        }
        Shutdown();

        m_Device = &device;
        m_DeviceEpoch = device.GetEpoch();

        const auto policy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
        if (!device.CanCreateResources() || !policy.Supports(BackendFeature::VirtualShadowMaps)) {
            m_Diagnostic = "VSMShadowRaster: R32_UINT storage atomics unavailable; bypassed.";
            m_RasterReady = false;
            m_Initialized = true;
            return true;
        }

        auto& bindless = RHI::RHIBindlessRegistry::Get();
        m_Space9Budget = bindless.IsInitialized()
            ? bindless.GetTierBudget()
            : RHI::RHIBindlessRegistry::EvaluateTierBudget(device.GetCapabilities());
        m_HWSpace9Enabled = m_Space9Budget.Supported;

        const std::array<uint32_t, 64> zeros{};
        if (!m_FallbackSpace8Buffer.Init(RHI::RHIBufferDesc::Structured(
                1u, 256u, false, RHI::RHIMemoryLocation::HostUpload, "VSMSWRasterFallbackS8"), zeros.data())) {
            Shutdown();
            return false;
        }
        if (!CreateSWPipeline(device) || !CreateHWPipelines(device) || !InitSlots()) {
            Shutdown();
            return false;
        }

        m_RasterReady = true;
        m_Initialized = true;
        m_Diagnostic.clear();
        return true;
    }

    void VSMShadowRaster::ClearCutoutMaterialCache() {
        auto& reg = RHI::RHIBindlessRegistry::Get();
        if (reg.IsInitialized() && m_BindlessGeneration == reg.GetInitGeneration()) {
            RHI::RHICompletionToken retireToken{};
            for (const auto& s : m_Slots) {
                if (s.InFlight && s.Completion) {
                    retireToken = s.Completion;
                    break;
                }
            }
            for (const auto& kv : m_CutoutMaterialCache) {
                if (kv.second.MaterialBindless.IsValid()) {
                    (void)reg.UnregisterMaterialRecord(kv.second.MaterialBindless, retireToken);
                }
                if (kv.second.ParamBlockBindless.IsValid()) {
                    (void)reg.FreeMaterialGraphParamBlock(kv.second.ParamBlockBindless, retireToken);
                }
                if (kv.second.AlbedoBindless.IsValid()) {
                    (void)reg.UnregisterTextureDeferred(kv.second.AlbedoBindless, retireToken);
                }
                for (const auto& th : kv.second.ExtraTexBindless) {
                    if (th.IsValid()) {
                        (void)reg.UnregisterTextureDeferred(th, retireToken);
                    }
                }
            }
        }
        m_CutoutMaterialCache.clear();
        m_BindlessGeneration = 0ull;
    }

    void VSMShadowRaster::Shutdown() {
        ClearCutoutMaterialCache();
        for (auto& slot : m_Slots) {
            slot.WindCB.Shutdown();
            slot.InstanceMaterialIndexBuffer.Shutdown();
            slot.InstanceMaterialCapacity = 0u;
            slot.Pool.Shutdown();
            slot.SWSpace2Set = nullptr;
            slot.SWSpace8Set = nullptr;
            slot.FinalizeSpace2Set = nullptr;
            slot.HWFallbackSpace2Set = nullptr;
            slot.HWFallbackSpace8Set = nullptr;
            slot.HWFallbackSpace9Set = nullptr;
            slot.HWMeshSpace2Set = nullptr;
            slot.HWMeshSpace8Set = nullptr;
            slot.HWMeshSpace9Set = nullptr;
            slot.HWFallbackOpaqueSpace2Set = nullptr;
            slot.HWFallbackOpaqueSpace8Set = nullptr;
            slot.HWMeshOpaqueSpace2Set = nullptr;
            slot.HWMeshOpaqueSpace8Set = nullptr;
            slot.Completion = {};
            slot.InFlight = false;
            slot.ResetDescriptorCache();
        }
        m_FallbackSpace8Buffer.Shutdown();
        m_WPOGraphPSOs.clear();
        m_FrameWPOGraphPasses.clear();
        m_FrameGraphFingerprints.clear();
        m_RasterHWMeshOpaquePSO = nullptr;
        m_RasterHWFallbackOpaquePSO = nullptr;
        m_RasterHWMeshPSO = nullptr;
        m_RasterHWFallbackPSO = nullptr;
        m_FinalizePTPSO = nullptr;
        m_RasterSWPSO = nullptr;
        m_HWMeshOpaqueLayout.Shutdown();
        m_HWFallbackOpaqueLayout.Shutdown();
        m_HWMeshLayout.Shutdown();
        m_HWFallbackLayout.Shutdown();
        m_FinalizePTLayout.Shutdown();
        m_SWLayout.Shutdown();
        m_RasterHWMeshOpaqueMS = {};
        m_RasterHWMeshOpaquePS = {};
        m_RasterHWFallbackOpaqueVS = {};
        m_RasterHWFallbackOpaquePS = {};
        m_RasterHWMeshMS = {};
        m_RasterHWMeshPS = {};
        m_RasterHWFallbackVS = {};
        m_RasterHWFallbackPS = {};
        m_FinalizePTCS = {};
        m_RasterSWCS = {};
        m_Frame.reset();
        m_ActiveSlot = 0u;
        m_RecordedThisFrame = false;
        m_HWSpace9Enabled = false;
        m_Space9Budget = {};
        m_Device = nullptr;
        m_DeviceEpoch = 0ull;
        m_RasterReady = false;
        m_Initialized = false;
    }

    bool VSMShadowRaster::ReloadShaders(RHI::RHIDevice& device) {
        Shutdown();
        return Init(device);
    }

    bool VSMShadowRaster::CreateSWPipeline(RHI::RHIDevice& device) {
        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        {
            nri::RootConstantDesc rootConst{ 0u, sizeof(VSMSWRasterPushConstants), cs };
            std::array<nri::DescriptorRangeDesc, 2> s2Ranges{};
            s2Ranges[0] = { 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
            s2Ranges[1] = { 1u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
            nri::DescriptorRangeDesc s8Range{ 0u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

            std::array<nri::DescriptorSetDesc, 2> sets{};
            sets[0] = { 2u, s2Ranges.data(), static_cast<uint32_t>(s2Ranges.size()), nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET };
            sets[1] = { 8u, &s8Range, 1u, nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &rootConst;
            pl.rootConstantNum = 1u;
            pl.descriptorSets = sets.data();
            pl.descriptorSetNum = static_cast<uint32_t>(sets.size());
            pl.shaderStages = cs;

            RHI::RHIAutoPipelineLayout autoCheck{};
            autoCheck.ShaderStages = cs;
            autoCheck.RootConstants.push_back(rootConst);
            for (const auto& ds : sets) {
                RHI::RHIAutoPipelineLayout::DescriptorSetStorage storage{};
                storage.RegisterSpace = ds.registerSpace;
                storage.Ranges.assign(ds.ranges, ds.ranges + ds.rangeNum);
                autoCheck.DescriptorSets.push_back(std::move(storage));
            }
            const auto val = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::VSMShadowRasterSW);
            if (!val.Valid || !m_SWLayout.Init(pl)) {
                m_Diagnostic = std::string("VSMShadowRasterSW layout invalid: ") + val.Diagnostic;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
        }

        {
            nri::RootConstantDesc finConst{ 0u, sizeof(VSMFinalizePageTablePush), cs };
            nri::DescriptorRangeDesc finRange{ 0u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
            nri::DescriptorSetDesc finSet{ 2u, &finRange, 1u, nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET };
            nri::PipelineLayoutDesc fpl{};
            fpl.rootRegisterSpace = 0u;
            fpl.rootConstants = &finConst;
            fpl.rootConstantNum = 1u;
            fpl.descriptorSets = &finSet;
            fpl.descriptorSetNum = 1u;
            fpl.shaderStages = cs;

            RHI::RHIAutoPipelineLayout fAuto{};
            fAuto.ShaderStages = cs;
            fAuto.RootConstants.push_back(finConst);
            RHI::RHIAutoPipelineLayout::DescriptorSetStorage s2{};
            s2.RegisterSpace = 2u;
            s2.Ranges.push_back(finRange);
            fAuto.DescriptorSets.push_back(std::move(s2));
            const auto fval = ValidateM23PipelineRootSignature(fAuto, M23PipelineFamily::VSMShadowRasterSW);
            if (!fval.Valid || !m_FinalizePTLayout.Init(fpl)) {
                m_Diagnostic = std::string("VSMFinalizePageTable layout invalid: ") + fval.Diagnostic;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
        }

        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VSMClusterRasterSW.hlsl", loaded, &loadErr)) {
            m_Diagnostic = "VSMClusterRasterSW.hlsl load failed: " + loadErr;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        auto compileSW = [&](const char* entry, bool finalizeVariant, RHI::RHIShaderBytecode& outBytecode) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            if (finalizeVariant) {
                cd.Macros.push_back({ "KITE_VSM_FINALIZE_PAGE_TABLE", "1" });
            }
            const auto res = RHI::RHIShaderCompiler::Get().Compile(cd);
            if (!res.Success) {
                m_Diagnostic = std::string("VSMClusterRasterSW ") + entry + " compile failed: " + res.ErrorMessage;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
            outBytecode = res.Bytecode;
            return true;
        };

        if (!compileSW("CSRasterSW", false, m_RasterSWCS) ||
            !compileSW("CSFinalizePageTable", true, m_FinalizePTCS)) {
            return false;
        }

        RHI::RHIComputePipelineDesc pdesc{};
        pdesc.Layout = &m_SWLayout;
        pdesc.ComputeShader = m_RasterSWCS;
        m_RasterSWPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(pdesc);

        RHI::RHIComputePipelineDesc fdesc{};
        fdesc.Layout = &m_FinalizePTLayout;
        fdesc.ComputeShader = m_FinalizePTCS;
        m_FinalizePTPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(fdesc);
        if (!m_RasterSWPSO || !m_FinalizePTPSO) {
            m_Diagnostic = "VSMClusterRasterSW / CSFinalizePageTable PSO creation failed.";
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        return true;
    }

    bool VSMShadowRaster::CreateHWPipelines(RHI::RHIDevice& device) {
        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        auto buildHWLayout = [&](nri::StageBits stages, bool includeSpace9, RHI::RHIPipelineLayout& outLayout) -> bool {
            nri::RootConstantDesc rootConst{ 0u, sizeof(VSMHWRasterPushConstants), stages };
            nri::RootDescriptorDesc rootWindCB{ 12u, nri::DescriptorType::CONSTANT_BUFFER, stages };
            std::array<nri::DescriptorRangeDesc, 2> s2Ranges{};
            s2Ranges[0] = { 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
            s2Ranges[1] = { 1u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, stages, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
            nri::DescriptorRangeDesc s8Range{ 0u, 4u, nri::DescriptorType::STRUCTURED_BUFFER, stages, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

            std::array<nri::DescriptorRangeDesc, 4> s9Ranges{};
            std::array<nri::DescriptorSetDesc, 3> sets{};
            sets[0] = { 2u, s2Ranges.data(), static_cast<uint32_t>(s2Ranges.size()), nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET };
            sets[1] = { 8u, &s8Range, 1u, nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET };
            uint32_t setCount = 2u;
            if (includeSpace9) {
                RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(m_Space9Budget, s9Ranges, stages);
                sets[2] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()), nri::DescriptorSetBits::NONE };
                setCount = 3u;
            }

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &rootConst;
            pl.rootConstantNum = 1u;
            pl.rootDescriptors = &rootWindCB;
            pl.rootDescriptorNum = 1u;
            pl.descriptorSets = sets.data();
            pl.descriptorSetNum = setCount;
            pl.shaderStages = stages;

            RHI::RHIAutoPipelineLayout autoCheck{};
            autoCheck.ShaderStages = stages;
            autoCheck.RootConstants.push_back(rootConst);
            autoCheck.RootDescriptors.push_back(rootWindCB);
            for (uint32_t i = 0u; i < setCount; ++i) {
                RHI::RHIAutoPipelineLayout::DescriptorSetStorage storage{};
                storage.RegisterSpace = sets[i].registerSpace;
                storage.Ranges.assign(sets[i].ranges, sets[i].ranges + sets[i].rangeNum);
                autoCheck.DescriptorSets.push_back(std::move(storage));
            }
            const auto val = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::VSMShadowRasterHW);
            if (!val.Valid || !outLayout.Init(pl)) {
                m_Diagnostic = std::string("VSMShadowRasterHW layout invalid: ") + val.Diagnostic;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
            return true;
        };

        const nri::StageBits fallbackStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;
        if (!buildHWLayout(fallbackStages, m_HWSpace9Enabled, m_HWFallbackLayout)) {
            return false;
        }
        if (m_HWSpace9Enabled && !buildHWLayout(fallbackStages, false, m_HWFallbackOpaqueLayout)) {
            return false;
        }

        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VSMClusterRasterHW.hlsl", loaded, &loadErr)) {
            m_Diagnostic = "VSMClusterRasterHW.hlsl load failed: " + loadErr;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        auto compileHW = [&](const char* entry, RHI::RHIShaderStage stage, const char* sm,
                             const char* modeMacro, bool includeSpace9, RHI::RHIShaderBytecode& outBytecode) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = stage;
            cd.Format = fmt;
            cd.ShaderModel = sm;
            cd.HLSLVersion = "2021";
            if (modeMacro) {
                cd.Macros.push_back({ modeMacro, "1" });
            }
            if (includeSpace9) {
                cd.Macros.push_back({ "KITE_VSM_HW_USE_SPACE9", "1" });
            }
            const auto res = RHI::RHIShaderCompiler::Get().Compile(cd);
            if (!res.Success) {
                m_Diagnostic = std::string("VSMClusterRasterHW ") + entry + " compile failed: " + res.ErrorMessage;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
            outBytecode = res.Bytecode;
            return true;
        };

        if (!compileHW("VSFallbackMain", RHI::RHIShaderStage::Vertex, "6_0", "KITE_VSM_HW_VERTEX_FALLBACK", m_HWSpace9Enabled, m_RasterHWFallbackVS) ||
            !compileHW("PSMain", RHI::RHIShaderStage::Fragment, "6_0", nullptr, m_HWSpace9Enabled, m_RasterHWFallbackPS)) {
            return false;
        }

        auto createAttachmentlessPSO = [](const RHI::RHIPipelineLayout& layout,
                                          const RHI::RHIShaderBytecode& s0,
                                          const RHI::RHIShaderBytecode& ps) -> nri::Pipeline* {
            RHI::RHIGraphicsPipelineDesc gfx{};
            gfx.Layout = &layout;
            gfx.Shaders = { s0, ps };
            gfx.InputAssembly.Topology = nri::Topology::TRIANGLE_LIST;
            gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
            gfx.Rasterizer.CullMode = nri::CullMode::NONE;
            gfx.Rasterizer.DepthClamp = false;
            gfx.DepthStencil.DepthTestEnable = false;
            gfx.DepthStencil.DepthWriteEnable = false;
            gfx.DepthStencil.StencilEnable = false;
            gfx.DepthStencil.DepthStencilFormat = nri::Format::UNKNOWN;
            gfx.SampleCount = 1u;
            return RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        };

        m_RasterHWFallbackPSO = createAttachmentlessPSO(m_HWFallbackLayout, m_RasterHWFallbackVS, m_RasterHWFallbackPS);
        if (!m_RasterHWFallbackPSO) {
            m_Diagnostic = "VSMClusterRasterHW fallback PSO creation failed.";
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        if (m_HWSpace9Enabled) {
            if (!compileHW("VSFallbackMain", RHI::RHIShaderStage::Vertex, "6_0", "KITE_VSM_HW_VERTEX_FALLBACK", false, m_RasterHWFallbackOpaqueVS) ||
                !compileHW("PSMain", RHI::RHIShaderStage::Fragment, "6_0", nullptr, false, m_RasterHWFallbackOpaquePS)) {
                return false;
            }
            m_RasterHWFallbackOpaquePSO = createAttachmentlessPSO(
                m_HWFallbackOpaqueLayout, m_RasterHWFallbackOpaqueVS, m_RasterHWFallbackOpaquePS);
            if (!m_RasterHWFallbackOpaquePSO) {
                m_Diagnostic = "VSMClusterRasterHW fallback opaque PSO creation failed.";
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
        }

        if (device.GetCapabilities().SupportsMeshShaderInterface) {
            const nri::StageBits meshStages = nri::StageBits::MESH_SHADER | nri::StageBits::FRAGMENT_SHADER;
            if (buildHWLayout(meshStages, m_HWSpace9Enabled, m_HWMeshLayout) &&
                compileHW("MSMain", RHI::RHIShaderStage::Mesh, "6_5", "KITE_VSM_HW_MESH_SHADER", m_HWSpace9Enabled, m_RasterHWMeshMS) &&
                compileHW("PSMain", RHI::RHIShaderStage::Fragment, "6_5", nullptr, m_HWSpace9Enabled, m_RasterHWMeshPS)) {
                m_RasterHWMeshPSO = createAttachmentlessPSO(m_HWMeshLayout, m_RasterHWMeshMS, m_RasterHWMeshPS);
                if (!m_RasterHWMeshPSO) {
                    KITE_CORE_WARN("VSMShadowRaster: MeshShader PSO unavailable; falling back to VSFallback.");
                }
            }
            if (m_HWSpace9Enabled &&
                buildHWLayout(meshStages, false, m_HWMeshOpaqueLayout) &&
                compileHW("MSMain", RHI::RHIShaderStage::Mesh, "6_5", "KITE_VSM_HW_MESH_SHADER", false, m_RasterHWMeshOpaqueMS) &&
                compileHW("PSMain", RHI::RHIShaderStage::Fragment, "6_5", nullptr, false, m_RasterHWMeshOpaquePS)) {
                m_RasterHWMeshOpaquePSO = createAttachmentlessPSO(
                    m_HWMeshOpaqueLayout, m_RasterHWMeshOpaqueMS, m_RasterHWMeshOpaquePS);
            }
        }
        return true;
    }

    nri::Pipeline* VSMShadowRaster::GetOrCreateWPOGraphHWPipeline(uint32_t layoutHash32,
                                                                 bool meshShader,
                                                                 const RHI::RHIShaderBytecode& vsOrMs) {
        if (layoutHash32 == 0u || !vsOrMs.IsValid()) {
            return nullptr;
        }
        if (meshShader && (!m_HWMeshLayout.IsValid() || !m_RasterHWMeshPS.IsValid())) {
            return nullptr;
        }
        if (!meshShader && (!m_HWFallbackLayout.IsValid() || !m_RasterHWFallbackPS.IsValid())) {
            return nullptr;
        }

        const uint64_t key = (static_cast<uint64_t>(layoutHash32) << 1u) | (meshShader ? 1ull : 0ull);
        if (auto it = m_WPOGraphPSOs.find(key); it != m_WPOGraphPSOs.end()) {
            return it->second;
        }

        RHI::RHIGraphicsPipelineDesc gfx{};
        gfx.Layout = meshShader ? &m_HWMeshLayout : &m_HWFallbackLayout;
        gfx.Shaders = { vsOrMs, meshShader ? m_RasterHWMeshPS : m_RasterHWFallbackPS };
        gfx.InputAssembly.Topology = nri::Topology::TRIANGLE_LIST;
        gfx.Rasterizer.FillMode = nri::FillMode::SOLID;
        gfx.Rasterizer.CullMode = nri::CullMode::NONE;
        gfx.Rasterizer.DepthClamp = false;
        gfx.DepthStencil.DepthTestEnable = false;
        gfx.DepthStencil.DepthWriteEnable = false;
        gfx.DepthStencil.StencilEnable = false;
        gfx.DepthStencil.DepthStencilFormat = nri::Format::UNKNOWN;
        gfx.SampleCount = 1u;

        nri::Pipeline* pso = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfx);
        if (pso) {
            m_WPOGraphPSOs.emplace(key, pso);
        }
        return pso;
    }

    bool VSMShadowRaster::InitSlots() {
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            auto& slot = m_Slots[i];
            RHI::RHIDescriptorPoolDesc poolDesc{};
            if (m_HWSpace9Enabled) {
                poolDesc = RHI::RHIDescriptorPoolDesc::Tier2Bindless(
                    2u * (m_Space9Budget.MaxTextures2D + m_Space9Budget.MaxTexturesCube) + 64u,
                    24u);
                poolDesc.MaxSamplers = std::max(64u, 2u * m_Space9Budget.MaxSamplers + 16u);
            } else {
                poolDesc.MaxDescriptorSets = 24u;
            }
            poolDesc.MaxStorageTextures = std::max(poolDesc.MaxStorageTextures, 16u);
            poolDesc.MaxStructuredBuffers = std::max(poolDesc.MaxStructuredBuffers, 80u);
            poolDesc.MaxStorageStructuredBuffers = std::max(poolDesc.MaxStorageStructuredBuffers, 8u);
            poolDesc.Flags = nri::DescriptorPoolBits::ALLOW_UPDATE_AFTER_SET;
            poolDesc.DebugName = "VSMShadowRasterPool_" + std::to_string(i);
            if (!slot.Pool.Init(poolDesc)) {
                return false;
            }

            slot.SWSpace2Set = slot.Pool.AllocateDescriptorSet(m_SWLayout, 0u);
            slot.SWSpace8Set = slot.Pool.AllocateDescriptorSet(m_SWLayout, 1u);
            slot.FinalizeSpace2Set = slot.Pool.AllocateDescriptorSet(m_FinalizePTLayout, 0u);
            slot.HWFallbackSpace2Set = slot.Pool.AllocateDescriptorSet(m_HWFallbackLayout, 0u);
            slot.HWFallbackSpace8Set = slot.Pool.AllocateDescriptorSet(m_HWFallbackLayout, 1u);
            if (m_HWSpace9Enabled) {
                slot.HWFallbackSpace9Set = slot.Pool.AllocateDescriptorSet(m_HWFallbackLayout, 2u);
                slot.HWFallbackOpaqueSpace2Set = slot.Pool.AllocateDescriptorSet(m_HWFallbackOpaqueLayout, 0u);
                slot.HWFallbackOpaqueSpace8Set = slot.Pool.AllocateDescriptorSet(m_HWFallbackOpaqueLayout, 1u);
            }
            if (!slot.SWSpace2Set || !slot.SWSpace8Set || !slot.FinalizeSpace2Set ||
                !slot.HWFallbackSpace2Set || !slot.HWFallbackSpace8Set ||
                (m_HWSpace9Enabled && (!slot.HWFallbackSpace9Set || !slot.HWFallbackOpaqueSpace2Set || !slot.HWFallbackOpaqueSpace8Set))) {
                return false;
            }

            if (m_HWMeshLayout.IsValid() && m_RasterHWMeshPSO) {
                slot.HWMeshSpace2Set = slot.Pool.AllocateDescriptorSet(m_HWMeshLayout, 0u);
                slot.HWMeshSpace8Set = slot.Pool.AllocateDescriptorSet(m_HWMeshLayout, 1u);
                if (m_HWSpace9Enabled) {
                    slot.HWMeshSpace9Set = slot.Pool.AllocateDescriptorSet(m_HWMeshLayout, 2u);
                    if (m_HWMeshOpaqueLayout.IsValid() && m_RasterHWMeshOpaquePSO) {
                        slot.HWMeshOpaqueSpace2Set = slot.Pool.AllocateDescriptorSet(m_HWMeshOpaqueLayout, 0u);
                        slot.HWMeshOpaqueSpace8Set = slot.Pool.AllocateDescriptorSet(m_HWMeshOpaqueLayout, 1u);
                    }
                }
                if (!slot.HWMeshSpace2Set || !slot.HWMeshSpace8Set ||
                    (m_HWSpace9Enabled && !slot.HWMeshSpace9Set)) {
                    return false;
                }
            }

            if (!EnsureSlotMaterialBufferCapacity(slot, 256u)) {
                return false;
            }
            const RenderWindEnvironment defaultWind{};
            std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
            std::memcpy(paddedWind.data(), &defaultWind, sizeof(RenderWindEnvironment));
            if (!slot.WindCB.Init(RHI::RHIBufferDesc::Constant(
                    paddedWind.size(), RHI::RHIMemoryLocation::HostUpload, "VSMWindCB_" + std::to_string(i))) ||
                !slot.WindCB.UpdateData(paddedWind.data(), paddedWind.size())) {
                return false;
            }
            slot.Completion = {};
            slot.InFlight = false;
            slot.ResetDescriptorCache();
        }
        return true;
    }

    bool VSMShadowRaster::EnsureSlotMaterialBufferCapacity(RasterSlot& slot, uint32_t instanceCount) {
        const uint32_t needed = std::max(256u, instanceCount);
        if (slot.InstanceMaterialIndexBuffer.IsValid() && slot.InstanceMaterialCapacity >= needed) {
            return true;
        }
        uint32_t newCap = std::max(256u, slot.InstanceMaterialCapacity);
        while (newCap < needed) {
            newCap *= 2u;
        }
        const std::vector<uint32_t> zeros(newCap, 0u);
        slot.InstanceMaterialIndexBuffer.Shutdown();
        if (!slot.InstanceMaterialIndexBuffer.Init(RHI::RHIBufferDesc::Structured(
                newCap, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload, "VSMInstMatIdx"), zeros.data())) {
            slot.InstanceMaterialCapacity = 0u;
            return false;
        }
        slot.InstanceMaterialCapacity = newCap;
        return true;
    }

    bool VSMShadowRaster::AcquireSlot(size_t& outSlot) {
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!m_Slots[i].InFlight || !m_Slots[i].Completion || m_Device->IsCompleted(m_Slots[i].Completion)) {
                m_Slots[i].InFlight = false;
                outSlot = i;
                return true;
            }
        }
        (void)m_Device->WaitIdle();
        for (auto& s : m_Slots) s.InFlight = false;
        outSlot = 0u;
        return true;
    }

    void VSMShadowRaster::MarkSubmitted(RHI::RHICompletionToken completion) {
        if (m_RecordedThisFrame && m_ActiveSlot < m_Slots.size()) {
            m_Slots[m_ActiveSlot].Completion = completion;
            m_Slots[m_ActiveSlot].InFlight = true;
        }
        m_RecordedThisFrame = false;
    }

    uint32_t VSMShadowRaster::ResolveCutoutMaterialIndex(const RHI::RHIMaterial& mat) {
        auto& reg = RHI::RHIBindlessRegistry::Get();
        if (!reg.IsInitialized()) {
            return 0u;
        }
        if (m_BindlessGeneration != reg.GetInitGeneration()) {
            m_CutoutMaterialCache.clear();
            m_BindlessGeneration = reg.GetInitGeneration();
        }

        const auto albedo = mat.GetTexture(RHI::RHITextureSlot::Albedo);
        const RHI::RHITexture* albedoPtr = (albedo && albedo->IsValid() && albedo->GetSRV()) ? albedo.get() : nullptr;
        const RHI::RHIResourceHandle albedoHandle = albedoPtr ? albedoPtr->GetHandle() : RHI::RHIResourceHandle{};
        const uint64_t matGen = ComputeCutoutMaterialGen(mat);

        const uintptr_t key = reinterpret_cast<uintptr_t>(&mat);
        if (auto it = m_CutoutMaterialCache.find(key); it != m_CutoutMaterialCache.end()) {
            auto& entry = it->second;
            if (entry.Generation == matGen &&
                entry.AlbedoTex == albedoPtr &&
                entry.AlbedoTexHandle.Slot == albedoHandle.Slot &&
                entry.AlbedoTexHandle.Generation == albedoHandle.Generation &&
                entry.MaterialBindless.IsValid()) {
                return reg.ResolveMaterialIndex(entry.MaterialBindless);
            }
            if (entry.MaterialBindless.IsValid()) {
                (void)reg.UnregisterMaterialRecord(entry.MaterialBindless, {});
            }
            if (entry.AlbedoBindless.IsValid()) {
                (void)reg.UnregisterTextureDeferred(entry.AlbedoBindless, {});
            }
            m_CutoutMaterialCache.erase(it);
        }

        CachedCutoutMaterial entry{};
        entry.Generation = matGen;
        entry.AlbedoTex = albedoPtr;
        entry.AlbedoTexHandle = albedoHandle;

        uint32_t albedoIdx = reg.GetFallbackWhiteIndex();
        uint16_t texFlags = 0u;
        if (albedoPtr) {
            entry.AlbedoBindless = reg.RegisterTextureHandle(*albedoPtr);
            if (entry.AlbedoBindless.IsValid()) {
                albedoIdx = reg.ResolveTexture2DIndex(entry.AlbedoBindless);
                texFlags |= 8u; // kVisMaterialFlagHasAlbedoTex
            }
        }

        const auto& desc = mat.GetDesc();
        const uint8_t shadingMode = static_cast<uint8_t>(std::min<uint32_t>(static_cast<uint32_t>(desc.ShadingModel), 6u));
        RHI::GPUBindlessMaterialRecord rec{};
        rec.BaseColor = desc.BaseColor;
        rec.UVAndCoat = glm::vec4(desc.UVScale.x, desc.UVScale.y, desc.UVOffset.x, desc.UVOffset.y);
        rec.SheenAndSSS.w = std::clamp(desc.AlphaCutoff, 0.0f, 1.0f);
        rec.TextureIndices0 = { albedoIdx, reg.GetFallbackFlatNormalIndex(), reg.GetFallbackHalfRoughnessIndex(), reg.GetFallbackBlackIndex() };
        rec.TextureIndices1AndMeta = {
            reg.GetFallbackWhiteIndex(),
            reg.GetFallbackBlackIndex(),
            RHI::PackBindlessMaterialMeta(RHI::RHIBindlessRegistry::SamplerAniso16xIndex, shadingMode, texFlags),
            1u
        };
        entry.MaterialBindless = reg.RegisterMaterialRecord(rec);
        if (!entry.MaterialBindless.IsValid()) {
            if (entry.AlbedoBindless.IsValid()) {
                (void)reg.UnregisterTextureDeferred(entry.AlbedoBindless, {});
            }
            return 0u;
        }
        const uint32_t matIdx = reg.ResolveMaterialIndex(entry.MaterialBindless);
        m_CutoutMaterialCache.emplace(key, std::move(entry));
        return matIdx;
    }

    uint32_t VSMShadowRaster::ResolveGraphMaterialIndex(const RenderMaterialData& matData,
                                                        bool& outHasWPO,
                                                        ActiveVSMWPOGraphPass& outPass) {
        outHasWPO = false;
        outPass = {};
        if (!matData.UseMaterialGraph || !m_Frame || !m_Frame->ProgramCache || !m_Device || matData.MaterialPath.empty()) {
            return 0u;
        }
        auto& reg = RHI::RHIBindlessRegistry::Get();
        if (!reg.IsInitialized()) {
            return 0u;
        }
        if (m_BindlessGeneration != reg.GetInitGeneration()) {
            m_CutoutMaterialCache.clear();
            m_BindlessGeneration = reg.GetInitGeneration();
        }

        const auto selected = m_Frame->ProgramCache->SelectMaterialGraph(
            matData.MaterialPath, *m_Device, m_FrameGraphFingerprints, matData.GraphPermutationKey);
        if (!selected.Generation || !selected.Generation->Native) {
            return 0u;
        }
        const auto& gen = *selected.Generation;
        const auto& native = *gen.Native;
        const bool isCutout = (gen.Program.SurfaceType == "Cutout" || gen.Program.SurfaceType == "AlphaCutout");
        const bool hasWPO = (native.HasVisWPOPass || gen.Program.Graph.UsesWPO) &&
                            native.VisMaterialEvalLayoutHash32 != 0u &&
                            native.VSMWPORasterVSBytecode.IsValid();
        if (!hasWPO && !isCutout) {
            return 0u;
        }

        outHasWPO = hasWPO;
        if (hasWPO) {
            outPass.LayoutHash32 = native.VisMaterialEvalLayoutHash32;
            outPass.WPOVS = native.VSMWPORasterVSBytecode;
            outPass.WPOMS = native.VSMWPOMeshMSBytecode;
        }

        MaterialGraphInstance instance{};
        for (const auto& ov : matData.GraphOverrides) {
            MaterialValue val{};
            val.Type = static_cast<MaterialValueType>(ov.Type);
            const size_t count = static_cast<size_t>(ov.Type) + 1u;
            val.Components.assign(ov.Value.begin(), ov.Value.begin() + count);
            instance.Overrides.emplace(ov.Name, std::move(val));
        }

        ResolvedSurface baseSurface{};
        baseSurface.Surface = StringToSurfaceType(gen.Program.SurfaceType);
        baseSurface.RenderQueue = (baseSurface.Surface == SurfaceType::Transparent) ? 3000
            : (baseSurface.Surface == SurfaceType::Additive) ? 3100
            : (baseSurface.Surface == SurfaceType::Cutout) ? 2450 : 2000;

        EngineMaterialValues engineVals{};
        engineVals.Time = m_Frame->TimeSeconds;
        engineVals.PrevTime = m_Frame->TimeSeconds;

        auto resolved = MaterialGraphRuntime::ResolveSurface(
            gen, baseSurface, instance, engineVals,
            matData.ProceduralTextureOverrides, matData.GraphTextureOverrides);
        auto* surface = std::get_if<ResolvedShaderSurface>(&resolved);
        if (!surface || surface->Surface.Fallback) {
            return 0u;
        }

        const uint32_t payloadBytes = (std::max)(uint32_t{ 64u }, native.VisMaterialEvalParamPayloadBytes);
        std::vector<uint8_t> paramBlock(payloadBytes, 0u);
        uint32_t header[16]{};
        for (uint32_t slot = 0u; slot < 8u; ++slot) {
            header[slot] = reg.GetFallbackWhiteIndex();
            header[8u + slot] = RHI::RHIBindlessRegistry::SamplerAniso16xIndex;
        }

        const RHI::RHITexture* firstAlbedoTex = nullptr;
        uint32_t firstAlbedoIdx = reg.GetFallbackWhiteIndex();
        uint16_t texFlags = 0u;
        std::array<std::shared_ptr<const RHI::RHITexture>, 8u> resolvedTexPtrs{};

        for (size_t i = 0u; i < surface->Textures.size() && i < 8u; ++i) {
            const auto& req = surface->Textures[i];
            const uint32_t slot = std::min<uint32_t>(req.Address.RegisterIndex, 7u);
            std::shared_ptr<const RHI::RHITexture> texPtr = req.Native;
            if ((!texPtr || !texPtr->IsValid()) && !req.ResolvedPath.empty() && m_Frame->MaterialTextures) {
                texPtr = m_Frame->MaterialTextures->Get(req.ResolvedPath, req.Role == TextureRole::Color);
            }
            if ((!texPtr || !texPtr->IsValid()) && req.FallbackNative && req.FallbackNative->IsValid()) {
                texPtr = req.FallbackNative;
            }
            if (texPtr && texPtr->IsValid() && texPtr->GetSRV()) {
                resolvedTexPtrs[slot] = texPtr;
                if (!firstAlbedoTex) {
                    firstAlbedoTex = texPtr.get();
                    texFlags |= 8u;
                }
            }

            uint32_t smpIdx = RHI::RHIBindlessRegistry::SamplerAniso16xIndex;
            for (const auto& sp : gen.Program.BindingPlan.Samplers) {
                if (sp.Address == ShaderAddress{ 1u, req.Address.RegisterIndex }) {
                    switch (sp.Policy) {
                        case ShaderSamplerPolicy::LinearClamp:  smpIdx = RHI::RHIBindlessRegistry::SamplerLinearClampIndex; break;
                        case ShaderSamplerPolicy::LinearRepeat: smpIdx = RHI::RHIBindlessRegistry::SamplerLinearRepeatIndex; break;
                        case ShaderSamplerPolicy::PointClamp:   smpIdx = RHI::RHIBindlessRegistry::SamplerPointClampIndex; break;
                        case ShaderSamplerPolicy::PointRepeat:  smpIdx = RHI::RHIBindlessRegistry::SamplerPointRepeatIndex; break;
                        default:                                smpIdx = RHI::RHIBindlessRegistry::SamplerAniso16xIndex; break;
                    }
                    break;
                }
            }
            header[8u + slot] = smpIdx;
        }

        // Pack CB payload before computing cache key (texture slots in header hashed by pointer identity)
        for (size_t i = 0u; i < 8u; ++i) {
            const auto& tp = resolvedTexPtrs[i];
            const uint64_t ptrVal = tp ? reinterpret_cast<uint64_t>(tp.get()) : 0ull;
            header[i] = static_cast<uint32_t>(ptrVal ^ (ptrVal >> 32u));
        }
        std::memcpy(paramBlock.data(), header, sizeof(header));
        for (const auto& cb : surface->Constants.Buffers) {
            if (cb.Address == ShaderAddress{ 0u, 2u } && !cb.Bytes.empty() && payloadBytes > 64u) {
                const size_t copyBytes = std::min<size_t>(cb.Bytes.size(), payloadBytes - 64u);
                std::memcpy(paramBlock.data() + 64u, cb.Bytes.data(), copyBytes);
                break;
            }
        }

        const float alphaCutoff = matData.RHIMaterialAsset
            ? std::clamp(matData.RHIMaterialAsset->GetDesc().AlphaCutoff, 0.0f, 1.0f)
            : 0.5f;

        uint64_t paramHash = 14695981039346656037ull;
        auto mixU64 = [&](uint64_t v) {
            paramHash ^= v;
            paramHash *= 1099511628211ull;
        };
        mixU64(gen.ID);
        mixU64(native.VisMaterialEvalLayoutHash32);
        for (uint8_t b : paramBlock) {
            paramHash ^= b;
            paramHash *= 1099511628211ull;
        }
        mixU64(std::bit_cast<uint32_t>(alphaCutoff));

        const uintptr_t key = reinterpret_cast<uintptr_t>(&matData);
        if (auto it = m_CutoutMaterialCache.find(key); it != m_CutoutMaterialCache.end()) {
            auto& existing = it->second;
            if (existing.Generation == paramHash &&
                existing.AlbedoTex == firstAlbedoTex &&
                existing.MaterialBindless.IsValid()) {
                return reg.ResolveMaterialIndex(existing.MaterialBindless);
            }
            if (existing.MaterialBindless.IsValid()) {
                (void)reg.UnregisterMaterialRecord(existing.MaterialBindless, {});
            }
            if (existing.ParamBlockBindless.IsValid()) {
                (void)reg.FreeMaterialGraphParamBlock(existing.ParamBlockBindless, {});
            }
            for (const auto& th : existing.ExtraTexBindless) {
                if (th.IsValid()) {
                    (void)reg.UnregisterTextureDeferred(th, {});
                }
            }
            m_CutoutMaterialCache.erase(it);
        }

        CachedCutoutMaterial entry{};
        entry.Generation = paramHash;
        entry.AlbedoTex = firstAlbedoTex;
        for (size_t i = 0u; i < 8u; ++i) {
            uint32_t texIdx = reg.GetFallbackWhiteIndex();
            if (i < resolvedTexPtrs.size() && resolvedTexPtrs[i]) {
                const auto th = reg.RegisterTextureHandle(*resolvedTexPtrs[i]);
                if (th.IsValid()) {
                    texIdx = reg.ResolveTexture2DIndex(th);
                    entry.ExtraTexBindless.push_back(th);
                    if (resolvedTexPtrs[i].get() == firstAlbedoTex) {
                        firstAlbedoIdx = texIdx;
                    }
                }
            }
            header[i] = texIdx;
        }
        std::memcpy(paramBlock.data(), header, sizeof(header));
        entry.ParamBlockBindless = reg.AllocateMaterialGraphParamBlock(paramBlock.data(), static_cast<uint32_t>(paramBlock.size()));
        if (!entry.ParamBlockBindless.IsValid()) {
            for (const auto& th : entry.ExtraTexBindless) {
                (void)reg.UnregisterTextureDeferred(th, {});
            }
            return 0u;
        }

        RHI::GPUBindlessMaterialRecord rec{};
        rec.BaseColor = matData.AlbedoColor;
        rec.UVAndCoat = glm::vec4(matData.UVScale.x, matData.UVScale.y,
                                  matData.UVOffset.x, matData.UVOffset.y);
        rec.SheenAndSSS.w = isCutout ? alphaCutoff : 0.0f;
        rec.TextureIndices0 = {
            firstAlbedoIdx,
            reg.GetFallbackFlatNormalIndex(),
            reg.GetFallbackHalfRoughnessIndex(),
            reg.GetFallbackBlackIndex()
        };
        rec.TextureIndices1AndMeta = {
            entry.ParamBlockBindless.Index,
            native.VisMaterialEvalLayoutHash32,
            RHI::PackBindlessMaterialMeta(RHI::RHIBindlessRegistry::SamplerAniso16xIndex, 5u, texFlags),
            1u
        };
        entry.MaterialBindless = reg.RegisterMaterialRecord(rec);
        if (!entry.MaterialBindless.IsValid()) {
            (void)reg.FreeMaterialGraphParamBlock(entry.ParamBlockBindless, {});
            for (const auto& th : entry.ExtraTexBindless) {
                (void)reg.UnregisterTextureDeferred(th, {});
            }
            return 0u;
        }
        const uint32_t matIdx = reg.ResolveMaterialIndex(entry.MaterialBindless);
        m_CutoutMaterialCache.emplace(key, std::move(entry));
        return matIdx;
    }

    RenderPassResult VSMShadowRaster::ShadowRasterStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner->m_Initialized || !m_Owner->m_RasterReady ||
            !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->Manager->IsInitialized() ||
            !m_Owner->m_Frame->ClusterCull || !m_Owner->m_Frame->ClusterCull->IsComputeReady() ||
            m_Owner->m_Frame->Manager->GetDirtyTileCount() == 0u ||
            !context.Capabilities.Compute) {
            return { RenderPassStatus::Disabled, "VSMShadowRaster bypassed (no dirty tiles)" };
        }
        return {};
    }

    void VSMShadowRaster::ShadowRasterStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->ClusterCull) {
            return;
        }
        size_t slotIdx = 0u;
        if (m_Owner->AcquireSlot(slotIdx)) {
            m_Owner->m_ActiveSlot = slotIdx;
        }
        auto& slot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto* cull = f.ClusterCull;
        auto& mgrSlot = mgr->GetActiveSlot();

        (void)m_Owner->EnsureSlotMaterialBufferCapacity(slot, f.InstanceCount);

        const auto physPoolRes = graph.Import(
            "VSMPhysicalPagePool",
            mgr->GetPhysicalPagePoolTexture().GetNative(),
            mgr->IsPhysicalPoolInitializedOnGPU());
        graph.AddPass(
            GetName(),
            { { physPoolRes, RHI::RHIResourceLayout::ShaderResourceStorage, RenderGraph::Access::ReadWrite } },
            { "VSMClusterCull" });

        (void)graph.DeclareBuffer(GetName(), mgrSlot.ViewDescUploadBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(GetName(), mgr->GetVirtualPageTableBuffer().AcquireLease(),
                                  RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::ShaderResourceRead,
                                  RenderGraph::Access::ReadWrite, true);
        (void)graph.DeclareBuffer(GetName(), cull->GetSWQueueBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), cull->GetHWQueueBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), cull->GetSelectedClustersBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), cull->GetIndirectArgsBuffer().AcquireLease(), RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(GetName(), slot.InstanceMaterialIndexBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        if (f.WindCBV) {
            (void)graph.DeclareRead(GetName(), f.WindCBV);
        } else if (slot.WindCB.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), slot.WindCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer);
        }

        if (f.GeometryArenaBuffer && f.GeometryArenaBuffer->IsValid() &&
            f.InstancesBuffer && f.InstancesBuffer->IsValid() && f.InstanceCount > 0u) {
            (void)graph.DeclareBuffer(GetName(), f.InstancesBuffer->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            (void)graph.DeclareBuffer(GetName(), f.GeometryArenaBuffer->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            if (f.DeformedArenaBuffer && f.DeformedArenaBuffer->IsValid() && f.DeformedArenaBuffer != f.GeometryArenaBuffer) {
                (void)graph.DeclareBuffer(GetName(), f.DeformedArenaBuffer->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            } else {
                (void)graph.DeclareBuffer(
                    GetName(), m_Owner->m_FallbackSpace8Buffer.AcquireLease(),
                    RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
            }
        } else {
            (void)graph.DeclareBuffer(
                GetName(), m_Owner->m_FallbackSpace8Buffer.AcquireLease(),
                RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        }

        m_Owner->m_FrameInstMatIndices.assign(f.InstanceCount, 0u);
        m_Owner->m_FrameWPOGraphPasses.clear();
        m_Owner->m_FrameGraphFingerprints.clear();
        m_Owner->m_FrameHasSpace9Casters = false;
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (m_Owner->m_HWSpace9Enabled && bindless.IsInitialized()) {
            if (f.InstanceCount > 0u && f.World && f.InstanceSlice && f.InstanceSlice->Valid) {
                const auto& map = f.InstanceSlice->WorldMeshToInstanceIndex;
                for (size_t mi = 0u; mi < f.World->Meshes.size() && mi < map.size(); ++mi) {
                    const uint32_t gpuInst = map[mi];
                    if (gpuInst >= f.InstanceCount) continue;
                    const auto& matData = f.World->GetMaterialRecord(f.World->Meshes[mi]);
                    if (matData.UseMaterialGraph) {
                        bool hasWPO = false;
                        ActiveVSMWPOGraphPass pass{};
                        const uint32_t matIdx = m_Owner->ResolveGraphMaterialIndex(matData, hasWPO, pass);
                        if (matIdx != 0u) {
                            m_Owner->m_FrameInstMatIndices[gpuInst] = matIdx | (hasWPO ? 0x40000000u : 0u);
                            m_Owner->m_FrameHasSpace9Casters = true;
                            if (hasWPO && pass.LayoutHash32 != 0u) {
                                bool found = false;
                                for (const auto& existing : m_Owner->m_FrameWPOGraphPasses) {
                                    if (existing.LayoutHash32 == pass.LayoutHash32) {
                                        found = true;
                                        break;
                                    }
                                }
                                if (!found) {
                                    m_Owner->m_FrameWPOGraphPasses.push_back(std::move(pass));
                                }
                            }
                        }
                    } else {
                        const auto& rhiMat = matData.RHIMaterialAsset;
                        if (rhiMat && rhiMat->GetSurfaceType() == SurfaceType::Cutout) {
                            const uint32_t cutoutIdx = m_Owner->ResolveCutoutMaterialIndex(*rhiMat);
                            m_Owner->m_FrameInstMatIndices[gpuInst] = cutoutIdx;
                            if (cutoutIdx != 0u) {
                                m_Owner->m_FrameHasSpace9Casters = true;
                            }
                        }
                    }
                }
            }
            if (m_Owner->m_FrameHasSpace9Casters) {
                (void)bindless.FlushMaterialHeap();
                (void)graph.DeclareBuffer(
                    GetName(), bindless.GetMaterialHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
                if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
                    (void)graph.DeclareBuffer(
                        GetName(), bindless.GetMaterialGraphParamHeapBuffer().AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
                }
                for (nri::Descriptor* texSRV : bindless.CollectActiveTextureSRVs()) {
                    if (texSRV) {
                        (void)graph.DeclareRead(GetName(), texSRV);
                    }
                }
            }
        }
    }

    RenderPassResult VSMShadowRaster::ShadowRasterStagePass::Prepare(const RenderPassContext&) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->ClusterCull) {
            return RenderPassResult::Failed("VSMShadowRaster: missing frame binding");
        }
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto* cull = f.ClusterCull;
        auto& mgrSlot = mgr->GetActiveSlot();
        auto& slot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];

        if (f.InstanceCount > 0u) {
            if (!slot.InstanceMaterialIndexBuffer.UpdateData(
                    m_Owner->m_FrameInstMatIndices.data(), m_Owner->m_FrameInstMatIndices.size() * sizeof(uint32_t))) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating instance material indices");
            }
        }
        if (!f.WindCBV && slot.WindCB.IsValid()) {
            const RenderWindEnvironment wind = f.World ? f.World->Wind : RenderWindEnvironment{};
            std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
            std::memcpy(paddedWind.data(), &wind, sizeof(RenderWindEnvironment));
            if (!slot.WindCB.UpdateData(paddedWind.data(), paddedWind.size())) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating fallback WindCB");
            }
        }

        const std::vector<nri::Descriptor*> poolUav = { mgr->GetPhysicalPagePoolTexture().GetUAV() };
        const std::vector<nri::Descriptor*> swS2Srvs = {
            mgrSlot.ViewDescUploadBuffer.GetSRV(),
            cull->GetSWQueueBuffer().GetSRV(),
            cull->GetSelectedClustersBuffer().GetSRV()
        };
        const std::vector<nri::Descriptor*> hwS2Srvs = {
            mgrSlot.ViewDescUploadBuffer.GetSRV(),
            cull->GetHWQueueBuffer().GetSRV(),
            cull->GetSelectedClustersBuffer().GetSRV()
        };
        const std::vector<nri::Descriptor*> finUavs = { mgr->GetVirtualPageTableBuffer().GetUAV() };
        if (!poolUav[0] || !swS2Srvs[0] || !swS2Srvs[1] || !swS2Srvs[2] || !hwS2Srvs[1] || !finUavs[0]) {
            return RenderPassResult::Failed("VSMShadowRaster: missing SW/Finalize descriptor handles");
        }
        if (slot.LastSWPoolUAV != poolUav[0]) {
            if (!slot.Pool.UpdateTextureRange(slot.SWSpace2Set, 0u, 0u, poolUav)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating SW pool UAV descriptor");
            }
            slot.LastSWPoolUAV = poolUav[0];
        }
        if (slot.LastSWS2SRVs[0] != swS2Srvs[0] || slot.LastSWS2SRVs[1] != swS2Srvs[1] || slot.LastSWS2SRVs[2] != swS2Srvs[2]) {
            if (!slot.Pool.UpdateBufferRange(slot.SWSpace2Set, 1u, 0u, swS2Srvs)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating SW space2 SRVs");
            }
            for (size_t i = 0u; i < 3u; ++i) slot.LastSWS2SRVs[i] = swS2Srvs[i];
        }
        if (slot.LastFinUAV != finUavs[0]) {
            if (!slot.Pool.UpdateBufferRange(slot.FinalizeSpace2Set, 0u, 0u, finUavs)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating Finalize UAV");
            }
            slot.LastFinUAV = finUavs[0];
        }

        const bool useLiveGeo = f.GeometryArenaBuffer && f.GeometryArenaBuffer->IsValid() &&
                                f.InstancesBuffer && f.InstancesBuffer->IsValid() && f.InstanceCount > 0u;
        const bool useLiveDeform = useLiveGeo && f.DeformedArenaBuffer && f.DeformedArenaBuffer->IsValid();
        nri::Descriptor* deformSrv = useLiveDeform ? f.DeformedArenaBuffer->GetSRV() : m_Owner->m_FallbackSpace8Buffer.GetSRV();
        const std::vector<nri::Descriptor*> swS8Srvs = {
            useLiveGeo ? f.InstancesBuffer->GetSRV() : m_Owner->m_FallbackSpace8Buffer.GetSRV(),
            useLiveGeo ? f.GeometryArenaBuffer->GetSRV() : m_Owner->m_FallbackSpace8Buffer.GetSRV(),
            deformSrv
        };
        const std::vector<nri::Descriptor*> hwS8Srvs = {
            swS8Srvs[0],
            swS8Srvs[1],
            slot.InstanceMaterialIndexBuffer.GetSRV(),
            deformSrv
        };
        if (!swS8Srvs[0] || !swS8Srvs[1] || !swS8Srvs[2] || !hwS8Srvs[2] || !hwS8Srvs[3]) {
            return RenderPassResult::Failed("VSMShadowRaster: missing space8 descriptor handles");
        }
        if (slot.LastSWS8SRVs[0] != swS8Srvs[0] || slot.LastSWS8SRVs[1] != swS8Srvs[1] || slot.LastSWS8SRVs[2] != swS8Srvs[2]) {
            if (!slot.Pool.UpdateBufferRange(slot.SWSpace8Set, 0u, 0u, swS8Srvs)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating SW space8 descriptor set");
            }
            for (size_t i = 0u; i < 3u; ++i) slot.LastSWS8SRVs[i] = swS8Srvs[i];
        }

        const bool useMeshHW = !f.ForceHWIndexedFallback && (m_Owner->m_RasterHWMeshPSO != nullptr) &&
                               slot.HWMeshSpace2Set && slot.HWMeshSpace8Set;
        const bool useOpaqueHW = m_Owner->m_HWSpace9Enabled && !m_Owner->m_FrameHasSpace9Casters &&
                                 (useMeshHW
                                     ? (m_Owner->m_RasterHWMeshOpaquePSO != nullptr && slot.HWMeshOpaqueSpace2Set && slot.HWMeshOpaqueSpace8Set)
                                     : (m_Owner->m_RasterHWFallbackOpaquePSO != nullptr && slot.HWFallbackOpaqueSpace2Set && slot.HWFallbackOpaqueSpace8Set));
        const size_t hwMode = (useMeshHW ? 1u : 0u) + (useOpaqueHW ? 2u : 0u);
        nri::DescriptorSet* hwS2 = useOpaqueHW
            ? (useMeshHW ? slot.HWMeshOpaqueSpace2Set : slot.HWFallbackOpaqueSpace2Set)
            : (useMeshHW ? slot.HWMeshSpace2Set : slot.HWFallbackSpace2Set);
        nri::DescriptorSet* hwS8 = useOpaqueHW
            ? (useMeshHW ? slot.HWMeshOpaqueSpace8Set : slot.HWFallbackOpaqueSpace8Set)
            : (useMeshHW ? slot.HWMeshSpace8Set : slot.HWFallbackSpace8Set);
        nri::DescriptorSet* hwS9 = useOpaqueHW ? nullptr : (useMeshHW ? slot.HWMeshSpace9Set : slot.HWFallbackSpace9Set);
        if (slot.LastHWS2PoolUAV[hwMode] != poolUav[0]) {
            if (!slot.Pool.UpdateTextureRange(hwS2, 0u, 0u, poolUav)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating HW pool UAV descriptor");
            }
            slot.LastHWS2PoolUAV[hwMode] = poolUav[0];
        }
        if (slot.LastHWS2SRVs[hwMode][0] != hwS2Srvs[0] || slot.LastHWS2SRVs[hwMode][1] != hwS2Srvs[1] || slot.LastHWS2SRVs[hwMode][2] != hwS2Srvs[2]) {
            if (!slot.Pool.UpdateBufferRange(hwS2, 1u, 0u, hwS2Srvs)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating HW space2 SRVs");
            }
            for (size_t i = 0u; i < 3u; ++i) slot.LastHWS2SRVs[hwMode][i] = hwS2Srvs[i];
        }
        if (slot.LastHWS8SRVs[hwMode][0] != hwS8Srvs[0] || slot.LastHWS8SRVs[hwMode][1] != hwS8Srvs[1] ||
            slot.LastHWS8SRVs[hwMode][2] != hwS8Srvs[2] || slot.LastHWS8SRVs[hwMode][3] != hwS8Srvs[3]) {
            if (!slot.Pool.UpdateBufferRange(hwS8, 0u, 0u, hwS8Srvs)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed updating HW space8 descriptor set");
            }
            for (size_t i = 0u; i < 4u; ++i) slot.LastHWS8SRVs[hwMode][i] = hwS8Srvs[i];
        }
        if (m_Owner->m_HWSpace9Enabled && m_Owner->m_FrameHasSpace9Casters && hwS9 && RHI::RHIBindlessRegistry::Get().IsInitialized()) {
            const auto& reg = RHI::RHIBindlessRegistry::Get();
            const uint64_t initGen = reg.GetInitGeneration();
            const uint64_t resGen = reg.GetResourceGeneration();
            const size_t s9Mode = useMeshHW ? 1u : 0u;
            const bool needsInit = (slot.HWSpace9InitGen[s9Mode] != initGen);
            const bool needsRefresh = (slot.HWSpace9ResGen[s9Mode] != resGen);
            if (needsInit || needsRefresh) {
                if (!RHI::RHIBindlessRegistry::Get().PopulateSpace9DescriptorSet(slot.Pool, hwS9)) {
                    return RenderPassResult::Failed("VSMShadowRaster: failed populating HW space9 descriptor set");
                }
                slot.HWSpace9InitGen[s9Mode] = initGen;
                slot.HWSpace9ResGen[s9Mode] = resGen;
            }
        }
        return {};
    }

    RenderPassResult VSMShadowRaster::ShadowRasterStagePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Owner->m_Frame.has_value() ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->ClusterCull) {
            return RenderPassResult::Failed("VSMShadowRaster: missing command buffer or frame binding");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VSMShadowRaster: RenderGraph BeginPass failed");
        }

        auto& cmd = *context.Commands;
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto* cull = f.ClusterCull;
        auto& mgrSlot = mgr->GetActiveSlot();
        auto& slot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];

        slot.InFlight = true;
        slot.Completion = {};
        m_Owner->m_RecordedThisFrame = true;

        cmd.KeepAlive(slot.Pool.AcquireLease());
        cmd.KeepAlive(mgr->GetPhysicalPagePoolTexture().AcquireLease());
        cmd.KeepAlive(mgrSlot.ViewDescUploadBuffer.AcquireLease());
        cmd.KeepAlive(mgr->GetVirtualPageTableBuffer().AcquireLease());
        cmd.KeepAlive(cull->GetSWQueueBuffer().AcquireLease());
        cmd.KeepAlive(cull->GetHWQueueBuffer().AcquireLease());
        cmd.KeepAlive(cull->GetSelectedClustersBuffer().AcquireLease());
        cmd.KeepAlive(cull->GetIndirectArgsBuffer().AcquireLease());
        cmd.KeepAlive(slot.InstanceMaterialIndexBuffer.AcquireLease());
        if (!f.WindCBV && slot.WindCB.IsValid()) {
            cmd.KeepAlive(slot.WindCB.AcquireLease());
        }
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        const bool space9Ready = m_Owner->m_HWSpace9Enabled && bindless.IsInitialized();
        const bool space9Required = m_Owner->m_HWSpace9Enabled && m_Owner->m_FrameHasSpace9Casters;
        if (space9Ready && space9Required) {
            cmd.KeepAlive(bindless.GetMaterialHeapBuffer().AcquireLease());
            if (bindless.GetMaterialGraphParamHeapBuffer().IsValid()) {
                cmd.KeepAlive(bindless.GetMaterialGraphParamHeapBuffer().AcquireLease());
            }
        }
        if (f.GeometryArenaBuffer && f.GeometryArenaBuffer->IsValid() &&
            f.InstancesBuffer && f.InstancesBuffer->IsValid() && f.InstanceCount > 0u) {
            cmd.KeepAlive(f.InstancesBuffer->AcquireLease());
            cmd.KeepAlive(f.GeometryArenaBuffer->AcquireLease());
            if (f.DeformedArenaBuffer && f.DeformedArenaBuffer->IsValid()) {
                cmd.KeepAlive(f.DeformedArenaBuffer->AcquireLease());
            } else {
                cmd.KeepAlive(m_Owner->m_FallbackSpace8Buffer.AcquireLease());
            }
        } else {
            cmd.KeepAlive(m_Owner->m_FallbackSpace8Buffer.AcquireLease());
        }

        const auto& cfg = mgr->GetPoolConfig();
        const bool canDrawHW = !m_Owner->m_HWSpace9Enabled || space9Ready;
        if (f.InstanceCount > 0u && !mgr->GetViews().empty()) {
            // 1. Compute SW micro-cluster raster
            const VSMSWRasterPushConstants swPc{ cfg.PoolDim, cfg.PageSizeTexels, cfg.TilesPerAxis, kVSMMaxTileBins };
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_SWLayout);
            slot.Pool.Bind(cmd.GetNative());
            RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.SWSpace2Set, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, slot.SWSpace8Set, nri::BindPoint::COMPUTE);
            cmd.SetPipeline(m_Owner->m_RasterSWPSO);
            cmd.SetRootConstants(0u, &swPc, sizeof(swPc), nri::BindPoint::COMPUTE);
            cmd.DispatchIndirect(cull->GetIndirectArgsBuffer(), 8ull * sizeof(uint32_t));

            // 2. UAV sync CS -> FS on VSMPhysicalPagePool before attachmentless HW pass
            if (canDrawHW) {
                RHI::RHIBarrierGroup csToFs;
                csToFs.AddTexture({
                    mgr->GetPhysicalPagePoolTexture().GetNative(),
                    RHI::RHIResourceLayout::ShaderResourceStorage,
                    RHI::RHIResourceLayout::ShaderResourceStorage,
                    RHI::RHIAccess::ShaderResourceStorage,
                    RHI::RHIAccess::ShaderResourceStorage,
                    RHI::RHIPipelineStage::ComputeShader,
                    RHI::RHIPipelineStage::FragmentShader });
                cmd.PipelineBarrier(csToFs);

                // 3. Attachmentless UAV-only HW tile raster (MeshShader preferred, VS fallback supported; Opaque PSO skips space9)
                const bool useMeshHW = !f.ForceHWIndexedFallback && (m_Owner->m_RasterHWMeshPSO != nullptr) &&
                                       slot.HWMeshSpace2Set && slot.HWMeshSpace8Set;
                const bool useOpaqueHW = m_Owner->m_HWSpace9Enabled && !m_Owner->m_FrameHasSpace9Casters &&
                                         (useMeshHW
                                             ? (m_Owner->m_RasterHWMeshOpaquePSO != nullptr && slot.HWMeshOpaqueSpace2Set && slot.HWMeshOpaqueSpace8Set)
                                             : (m_Owner->m_RasterHWFallbackOpaquePSO != nullptr && slot.HWFallbackOpaqueSpace2Set && slot.HWFallbackOpaqueSpace8Set));
                const auto& hwLayout = useOpaqueHW
                    ? (useMeshHW ? m_Owner->m_HWMeshOpaqueLayout : m_Owner->m_HWFallbackOpaqueLayout)
                    : (useMeshHW ? m_Owner->m_HWMeshLayout : m_Owner->m_HWFallbackLayout);
                nri::Pipeline* hwPSO = useOpaqueHW
                    ? (useMeshHW ? m_Owner->m_RasterHWMeshOpaquePSO : m_Owner->m_RasterHWFallbackOpaquePSO)
                    : (useMeshHW ? m_Owner->m_RasterHWMeshPSO : m_Owner->m_RasterHWFallbackPSO);
                nri::DescriptorSet* hwS2 = useOpaqueHW
                    ? (useMeshHW ? slot.HWMeshOpaqueSpace2Set : slot.HWFallbackOpaqueSpace2Set)
                    : (useMeshHW ? slot.HWMeshSpace2Set : slot.HWFallbackSpace2Set);
                nri::DescriptorSet* hwS8 = useOpaqueHW
                    ? (useMeshHW ? slot.HWMeshOpaqueSpace8Set : slot.HWFallbackOpaqueSpace8Set)
                    : (useMeshHW ? slot.HWMeshSpace8Set : slot.HWFallbackSpace8Set);
                nri::DescriptorSet* hwS9 = useOpaqueHW ? nullptr : (useMeshHW ? slot.HWMeshSpace9Set : slot.HWFallbackSpace9Set);

                const VSMHWRasterPushConstants hwPc{
                    cfg.PoolDim, cfg.PageSizeTexels, cfg.TilesPerAxis, kVSMMaxTileBins,
                    PackShaderTimeBits(f.TimeSeconds), (space9Ready && !useOpaqueHW && m_Owner->m_FrameHasSpace9Casters) ? 1u : 0u, 0u, 0u
                };

                const nri::RenderingDesc emptyRender{};
                cmd.BeginRendering(emptyRender);
                cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(cfg.PoolDim), static_cast<float>(cfg.PoolDim), 0.0f, 1.0f });
                cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(cfg.PoolDim), static_cast<nri::Dim_t>(cfg.PoolDim) });
                cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, hwLayout);
                cmd.SetRootDescriptor(0u, f.WindCBV ? f.WindCBV : slot.WindCB.GetCBV(), 0u, nri::BindPoint::GRAPHICS);
                slot.Pool.Bind(cmd.GetNative());
                RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, hwS2, nri::BindPoint::GRAPHICS);
                RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, hwS8, nri::BindPoint::GRAPHICS);
                if (!useOpaqueHW && m_Owner->m_HWSpace9Enabled && hwS9) {
                    RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 2u, hwS9, nri::BindPoint::GRAPHICS);
                }
                cmd.SetPipeline(hwPSO);
                cmd.SetRootConstants(0u, &hwPc, sizeof(hwPc), nri::BindPoint::GRAPHICS);
                if (useMeshHW) {
                    (void)cmd.DrawMeshTasksIndirect(
                        cull->GetIndirectArgsBuffer(), 12ull * sizeof(uint32_t), 1u, sizeof(nri::DrawMeshTasksDesc));
                } else {
                    (void)cmd.RecordDrawIndirect(
                        cull->GetIndirectArgsBuffer(), 16ull * sizeof(uint32_t), 1u, sizeof(nri::DrawDesc));
                }
                for (const auto& wpoPass : m_Owner->m_FrameWPOGraphPasses) {
                    const auto& shaderCode = useMeshHW ? wpoPass.WPOMS : wpoPass.WPOVS;
                    if (wpoPass.LayoutHash32 == 0u || !shaderCode.IsValid()) {
                        continue;
                    }
                    nri::Pipeline* wpoPSO = m_Owner->GetOrCreateWPOGraphHWPipeline(
                        wpoPass.LayoutHash32, useMeshHW, shaderCode);
                    if (!wpoPSO) {
                        continue;
                    }
                    auto wpoPc = hwPc;
                    wpoPc.Pad0 = wpoPass.LayoutHash32;
                    cmd.SetPipeline(wpoPSO);
                    cmd.SetRootConstants(0u, &wpoPc, sizeof(wpoPc), nri::BindPoint::GRAPHICS);
                    if (useMeshHW) {
                        (void)cmd.DrawMeshTasksIndirect(
                            cull->GetIndirectArgsBuffer(), 12ull * sizeof(uint32_t), 1u, sizeof(nri::DrawMeshTasksDesc));
                    } else {
                        (void)cmd.RecordDrawIndirect(
                            cull->GetIndirectArgsBuffer(), 16ull * sizeof(uint32_t), 1u, sizeof(nri::DrawDesc));
                    }
                    if (f.DispatchCount) {
                        *f.DispatchCount += 1u;
                    }
                }
                cmd.EndRendering();
            }

            if (f.DispatchCount) {
                *f.DispatchCount += canDrawHW ? 2u : 1u;
            }
        }

        // 4. Flip Dirty -> Valid on GPU VSMVirtualPageTable so downstream readers see Valid==1, Dirty==0
        const uint32_t ptEntryCount = static_cast<uint32_t>(
            std::min<size_t>(mgr->GetCPUPageTable().size(), kVSMPageTableMaxEntries));
        if (ptEntryCount > 0u) {
            const VSMFinalizePageTablePush finPc{ ptEntryCount, kVSMPageFlagValid, kVSMPageFlagDirty, 0u };
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_FinalizePTLayout);
            slot.Pool.Bind(cmd.GetNative());
            RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.FinalizeSpace2Set, nri::BindPoint::COMPUTE);
            cmd.SetPipeline(m_Owner->m_FinalizePTPSO);
            cmd.SetRootConstants(0u, &finPc, sizeof(finPc), nri::BindPoint::COMPUTE);
            cmd.Dispatch((ptEntryCount + 63u) / 64u, 1u, 1u);
            if (f.DispatchCount) {
                *f.DispatchCount += 1u;
            }
        }
        cmd.TransitionBuffer(
            mgr->GetVirtualPageTableBuffer().GetNative(),
            RHI::RHIAccess::ShaderResourceStorage,
            RHI::RHIAccess::ShaderResourceRead,
            RHI::RHIPipelineStage::ComputeShader,
            RHI::RHIPipelineStage::ComputeShader | RHI::RHIPipelineStage::FragmentShader);

        mgr->MarkDirtyPagesRasterized();

        if (!cmd.IsRecording()) {
            return RenderPassResult::Failed("VSMShadowRaster: command recording failed: " + context.Graph->GetError());
        }
        return {};
    }

    void VSMShadowRaster::ShadowRasterStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

} // namespace Kite::Passes
