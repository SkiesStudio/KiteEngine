#include "VSMShadowRaster.hpp"

#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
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
                if (kv.second.AlbedoBindless.IsValid()) {
                    (void)reg.UnregisterTextureDeferred(kv.second.AlbedoBindless, retireToken);
                }
            }
        }
        m_CutoutMaterialCache.clear();
        m_BindlessGeneration = 0ull;
    }

    void VSMShadowRaster::Shutdown() {
        ClearCutoutMaterialCache();
        for (auto& slot : m_Slots) {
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
            slot.Completion = {};
            slot.InFlight = false;
        }
        m_FallbackSpace8Buffer.Shutdown();
        m_RasterHWMeshPSO = nullptr;
        m_RasterHWFallbackPSO = nullptr;
        m_FinalizePTPSO = nullptr;
        m_RasterSWPSO = nullptr;
        m_HWMeshLayout.Shutdown();
        m_HWFallbackLayout.Shutdown();
        m_FinalizePTLayout.Shutdown();
        m_SWLayout.Shutdown();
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

        auto buildHWLayout = [&](nri::StageBits stages, RHI::RHIPipelineLayout& outLayout) -> bool {
            nri::RootConstantDesc rootConst{ 0u, sizeof(VSMHWRasterPushConstants), stages };
            std::array<nri::DescriptorRangeDesc, 2> s2Ranges{};
            s2Ranges[0] = { 0u, 1u, nri::DescriptorType::STORAGE_TEXTURE, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
            s2Ranges[1] = { 1u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, stages, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
            nri::DescriptorRangeDesc s8Range{ 0u, 4u, nri::DescriptorType::STRUCTURED_BUFFER, stages, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

            std::array<nri::DescriptorRangeDesc, 4> s9Ranges{};
            std::array<nri::DescriptorSetDesc, 3> sets{};
            sets[0] = { 2u, s2Ranges.data(), static_cast<uint32_t>(s2Ranges.size()), nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET };
            sets[1] = { 8u, &s8Range, 1u, nri::DescriptorSetBits::ALLOW_UPDATE_AFTER_SET };
            uint32_t setCount = 2u;
            if (m_HWSpace9Enabled) {
                RHI::RHIBindlessRegistry::FillSpace9DescriptorRanges(m_Space9Budget, s9Ranges, nri::StageBits::FRAGMENT_SHADER);
                sets[2] = { 9u, s9Ranges.data(), static_cast<uint32_t>(s9Ranges.size()), nri::DescriptorSetBits::NONE };
                setCount = 3u;
            }

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &rootConst;
            pl.rootConstantNum = 1u;
            pl.descriptorSets = sets.data();
            pl.descriptorSetNum = setCount;
            pl.shaderStages = stages;

            RHI::RHIAutoPipelineLayout autoCheck{};
            autoCheck.ShaderStages = stages;
            autoCheck.RootConstants.push_back(rootConst);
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
        if (!buildHWLayout(fallbackStages, m_HWFallbackLayout)) {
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
                             const char* modeMacro, RHI::RHIShaderBytecode& outBytecode) -> bool {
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
            if (m_HWSpace9Enabled) {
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

        if (!compileHW("VSFallbackMain", RHI::RHIShaderStage::Vertex, "6_0", "KITE_VSM_HW_VERTEX_FALLBACK", m_RasterHWFallbackVS) ||
            !compileHW("PSMain", RHI::RHIShaderStage::Fragment, "6_0", nullptr, m_RasterHWFallbackPS)) {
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

        if (device.GetCapabilities().SupportsMeshShaderInterface) {
            const nri::StageBits meshStages = nri::StageBits::MESH_SHADER | nri::StageBits::FRAGMENT_SHADER;
            if (buildHWLayout(meshStages, m_HWMeshLayout) &&
                compileHW("MSMain", RHI::RHIShaderStage::Mesh, "6_5", "KITE_VSM_HW_MESH_SHADER", m_RasterHWMeshMS) &&
                compileHW("PSMain", RHI::RHIShaderStage::Fragment, "6_5", nullptr, m_RasterHWMeshPS)) {
                m_RasterHWMeshPSO = createAttachmentlessPSO(m_HWMeshLayout, m_RasterHWMeshMS, m_RasterHWMeshPS);
                if (!m_RasterHWMeshPSO) {
                    KITE_CORE_WARN("VSMShadowRaster: MeshShader PSO unavailable; falling back to VSFallback.");
                }
            }
        }
        return true;
    }

    bool VSMShadowRaster::InitSlots() {
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            auto& slot = m_Slots[i];
            RHI::RHIDescriptorPoolDesc poolDesc{};
            if (m_HWSpace9Enabled) {
                poolDesc = RHI::RHIDescriptorPoolDesc::Tier2Bindless(
                    2u * (m_Space9Budget.MaxTextures2D + m_Space9Budget.MaxTexturesCube) + 64u,
                    16u);
                poolDesc.MaxSamplers = std::max(64u, 2u * m_Space9Budget.MaxSamplers + 16u);
            } else {
                poolDesc.MaxDescriptorSets = 16u;
            }
            poolDesc.MaxStorageTextures = std::max(poolDesc.MaxStorageTextures, 8u);
            poolDesc.MaxStructuredBuffers = std::max(poolDesc.MaxStructuredBuffers, 48u);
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
            }
            if (!slot.SWSpace2Set || !slot.SWSpace8Set || !slot.FinalizeSpace2Set ||
                !slot.HWFallbackSpace2Set || !slot.HWFallbackSpace8Set ||
                (m_HWSpace9Enabled && !slot.HWFallbackSpace9Set)) {
                return false;
            }

            if (m_HWMeshLayout.IsValid() && m_RasterHWMeshPSO) {
                slot.HWMeshSpace2Set = slot.Pool.AllocateDescriptorSet(m_HWMeshLayout, 0u);
                slot.HWMeshSpace8Set = slot.Pool.AllocateDescriptorSet(m_HWMeshLayout, 1u);
                if (m_HWSpace9Enabled) {
                    slot.HWMeshSpace9Set = slot.Pool.AllocateDescriptorSet(m_HWMeshLayout, 2u);
                }
                if (!slot.HWMeshSpace2Set || !slot.HWMeshSpace8Set ||
                    (m_HWSpace9Enabled && !slot.HWMeshSpace9Set)) {
                    return false;
                }
            }

            if (!EnsureSlotMaterialBufferCapacity(slot, 256u)) {
                return false;
            }
            slot.Completion = {};
            slot.InFlight = false;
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
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        if (m_Owner->m_HWSpace9Enabled && bindless.IsInitialized()) {
            if (f.InstanceCount > 0u && f.World && f.InstanceSlice && f.InstanceSlice->Valid) {
                const auto& map = f.InstanceSlice->WorldMeshToInstanceIndex;
                for (size_t mi = 0u; mi < f.World->Meshes.size() && mi < map.size(); ++mi) {
                    const uint32_t gpuInst = map[mi];
                    const auto& rhiMat = f.World->GetMaterialRecord(f.World->Meshes[mi]).RHIMaterialAsset;
                    if (gpuInst < f.InstanceCount && rhiMat && rhiMat->GetSurfaceType() == SurfaceType::Cutout) {
                        m_Owner->m_FrameInstMatIndices[gpuInst] = m_Owner->ResolveCutoutMaterialIndex(*rhiMat);
                    }
                }
            }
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
        if (!poolUav[0] || !swS2Srvs[0] || !swS2Srvs[1] || !swS2Srvs[2] || !hwS2Srvs[1] || !finUavs[0] ||
            !slot.Pool.UpdateTextureRange(slot.SWSpace2Set, 0u, 0u, poolUav) ||
            !slot.Pool.UpdateBufferRange(slot.SWSpace2Set, 1u, 0u, swS2Srvs) ||
            !slot.Pool.UpdateBufferRange(slot.FinalizeSpace2Set, 0u, 0u, finUavs)) {
            return RenderPassResult::Failed("VSMShadowRaster: failed updating SW/Finalize descriptor sets");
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
        if (!swS8Srvs[0] || !swS8Srvs[1] || !swS8Srvs[2] || !hwS8Srvs[2] || !hwS8Srvs[3] ||
            !slot.Pool.UpdateBufferRange(slot.SWSpace8Set, 0u, 0u, swS8Srvs)) {
            return RenderPassResult::Failed("VSMShadowRaster: failed updating space8 descriptor sets");
        }

        const bool useMeshHW = !f.ForceHWIndexedFallback && (m_Owner->m_RasterHWMeshPSO != nullptr) &&
                               slot.HWMeshSpace2Set && slot.HWMeshSpace8Set;
        nri::DescriptorSet* hwS2 = useMeshHW ? slot.HWMeshSpace2Set : slot.HWFallbackSpace2Set;
        nri::DescriptorSet* hwS8 = useMeshHW ? slot.HWMeshSpace8Set : slot.HWFallbackSpace8Set;
        nri::DescriptorSet* hwS9 = useMeshHW ? slot.HWMeshSpace9Set : slot.HWFallbackSpace9Set;
        if (!slot.Pool.UpdateTextureRange(hwS2, 0u, 0u, poolUav) ||
            !slot.Pool.UpdateBufferRange(hwS2, 1u, 0u, hwS2Srvs) ||
            !slot.Pool.UpdateBufferRange(hwS8, 0u, 0u, hwS8Srvs)) {
            return RenderPassResult::Failed("VSMShadowRaster: failed updating HW space2/8 descriptor sets");
        }
        if (m_Owner->m_HWSpace9Enabled && hwS9 && RHI::RHIBindlessRegistry::Get().IsInitialized()) {
            if (!RHI::RHIBindlessRegistry::Get().PopulateSpace9DescriptorSet(slot.Pool, hwS9)) {
                return RenderPassResult::Failed("VSMShadowRaster: failed populating HW space9 descriptor set");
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
        auto& bindless = RHI::RHIBindlessRegistry::Get();
        const bool space9Ready = m_Owner->m_HWSpace9Enabled && bindless.IsInitialized();
        if (space9Ready) {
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

                // 3. Attachmentless UAV-only HW tile raster (MeshShader preferred, VS fallback supported)
                const bool useMeshHW = !f.ForceHWIndexedFallback && (m_Owner->m_RasterHWMeshPSO != nullptr) &&
                                       slot.HWMeshSpace2Set && slot.HWMeshSpace8Set;
                const auto& hwLayout = useMeshHW ? m_Owner->m_HWMeshLayout : m_Owner->m_HWFallbackLayout;
                nri::Pipeline* hwPSO = useMeshHW ? m_Owner->m_RasterHWMeshPSO : m_Owner->m_RasterHWFallbackPSO;
                nri::DescriptorSet* hwS2 = useMeshHW ? slot.HWMeshSpace2Set : slot.HWFallbackSpace2Set;
                nri::DescriptorSet* hwS8 = useMeshHW ? slot.HWMeshSpace8Set : slot.HWFallbackSpace8Set;
                nri::DescriptorSet* hwS9 = useMeshHW ? slot.HWMeshSpace9Set : slot.HWFallbackSpace9Set;

                const VSMHWRasterPushConstants hwPc{
                    cfg.PoolDim, cfg.PageSizeTexels, cfg.TilesPerAxis, kVSMMaxTileBins,
                    PackShaderTimeBits(f.TimeSeconds), space9Ready ? 1u : 0u, 0u, 0u
                };

                const nri::RenderingDesc emptyRender{};
                cmd.BeginRendering(emptyRender);
                cmd.SetViewport({ 0.0f, 0.0f, static_cast<float>(cfg.PoolDim), static_cast<float>(cfg.PoolDim), 0.0f, 1.0f });
                cmd.SetScissor({ 0, 0, static_cast<nri::Dim_t>(cfg.PoolDim), static_cast<nri::Dim_t>(cfg.PoolDim) });
                cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, hwLayout);
                slot.Pool.Bind(cmd.GetNative());
                RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, hwS2, nri::BindPoint::GRAPHICS);
                RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, hwS8, nri::BindPoint::GRAPHICS);
                if (m_Owner->m_HWSpace9Enabled && hwS9) {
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
