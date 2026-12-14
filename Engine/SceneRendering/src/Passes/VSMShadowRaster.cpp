#include "VSMShadowRaster.hpp"

#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include "VSMShadowRasterInternal.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <vector>

namespace Kite::Passes {

    using namespace Kite::Passes::Detail;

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
                if (kv.second.HeightBindless.IsValid()) {
                    (void)reg.UnregisterTextureDeferred(kv.second.HeightBindless, retireToken);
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
            nri::DescriptorRangeDesc s8Range{ 0u, 4u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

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
            nri::DescriptorRangeDesc s8Range{ 0u, 5u, nri::DescriptorType::STRUCTURED_BUFFER, stages, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

            std::array<nri::DescriptorRangeDesc, RHI::kBindlessSpace9RangeCount> s9Ranges{};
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
                    2u * RHI::ComputeSpace9TextureDescriptorCount(m_Space9Budget) + 64u,
                    24u);
                poolDesc.MaxSamplers = std::max(64u, 2u * m_Space9Budget.MaxSamplers + 16u);
            } else {
                poolDesc.MaxDescriptorSets = 24u;
            }
            poolDesc.MaxStorageTextures = std::max(poolDesc.MaxStorageTextures, 16u);
            poolDesc.MaxStructuredBuffers = std::max(poolDesc.MaxStructuredBuffers, 128u);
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

} // namespace Kite::Passes
