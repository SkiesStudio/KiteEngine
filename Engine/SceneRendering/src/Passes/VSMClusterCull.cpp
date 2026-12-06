#include "VSMClusterCull.hpp"

#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/Log.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Kite::Passes {

    namespace {

        struct alignas(16) VSMCullPushConstants {
            uint32_t InstanceCount = 0u;
            uint32_t ViewCount = 0u;
            uint32_t MaxQueueNodes = kVSMMaxCullQueueNodes;
            uint32_t MaxSelectedClusters = kVSMMaxSelectedClusters;
            uint32_t MaxTileBins = kVSMMaxTileBins;
            uint32_t TilesPerAxis = kVSMPhysicalPoolTilesPerAxis;
            uint32_t SrcQueue = 0u;
            uint32_t FlagsAndSWThresh = 0u;
        };
        static_assert(sizeof(VSMCullPushConstants) == 32u, "VSMCullPushConstants must be 32 bytes");

        struct VSMCullQueueNodeCPU {
            uint32_t InstanceIndex = 0u;
            uint32_t ViewIndex = 0u;
            uint32_t BVHNodeOrTag = 0u;
            uint32_t LevelPass = 0u;
        };
        static_assert(sizeof(VSMCullQueueNodeCPU) == 16u, "VSMCullQueueNodeCPU must be 16 bytes");

        uint32_t EncodeFlagsAndSWThresh(float swThresholdPx, bool hasVpagBuffer) noexcept {
            const uint32_t sw = static_cast<uint32_t>(std::clamp(std::lround(std::max(0.0f, swThresholdPx)), 0l, 255l));
            return (sw & 0xFFu) | (hasVpagBuffer ? 0x100u : 0u);
        }

    } // namespace

    VSMClusterCull::VSMClusterCull()
        : m_StagePass(*this) {}

    bool VSMClusterCull::Init(RHI::RHIDevice& device) {
        if (m_Initialized && m_Device == &device && m_DeviceEpoch == device.GetEpoch()) {
            return true;
        }
        Shutdown();

        m_Device = &device;
        m_DeviceEpoch = device.GetEpoch();

        const auto policy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
        if (!device.CanCreateResources() || !policy.Supports(BackendFeature::VirtualShadowMaps)) {
            m_Diagnostic = "VSMClusterCull: R32_UINT storage atomics unavailable; bypassed.";
            m_ComputeReady = false;
            m_Initialized = true;
            return true;
        }

        if (!CreatePipelines(device) || !CreateBuffers() || !InitSlots()) {
            Shutdown();
            return false;
        }

        m_ComputeReady = true;
        m_Initialized = true;
        m_Diagnostic.clear();
        return true;
    }

    void VSMClusterCull::Shutdown() {
        for (auto& slot : m_Slots) {
            slot.Pool.Shutdown();
            slot.CountersReadbackBuffer.Shutdown();
            slot.CullSpace2Set = nullptr;
            slot.CullSpace8Set = nullptr;
            slot.TraverseSpace2Set = nullptr;
            slot.TraverseSpace8Set = nullptr;
            slot.Completion = {};
            slot.InFlight = false;
            slot.HasReadback = false;
            slot.ResetDescriptorCache();
        }

        m_IndirectArgsBuffer.Shutdown();
        m_FallbackSpace8Buffer.Shutdown();
        m_DummyFoliageMetaBuffer.Shutdown();
        m_DummyVGInstDescBuffer.Shutdown();
        m_DummyVGUintBuffer.Shutdown();
        m_DummyVGPageTableBuffer.Shutdown();
        m_DummyVPAGRequestBuffer.Shutdown();
        m_CullCountersBuffer.Shutdown();
        m_HWQueueBuffer.Shutdown();
        m_SWQueueBuffer.Shutdown();
        m_SelectedClustersBuffer.Shutdown();
        m_NodeQueueB.Shutdown();
        m_NodeQueueA.Shutdown();

        m_ClearPSO = nullptr;
        m_SeedRootsPSO = nullptr;
        m_PrepArgsPSO = nullptr;
        m_FinalizeArgsPSO = nullptr;
        m_TraversePSO = nullptr;
        m_CullLayout.Shutdown();
        m_TraverseLayout.Shutdown();
        m_ClearCS = {};
        m_SeedRootsCS = {};
        m_PrepArgsCS = {};
        m_FinalizeArgsCS = {};
        m_TraverseCS = {};

        m_Frame.reset();
        m_LastTelemetry = {};
        m_ActiveSlot = 0u;
        m_RecordedThisFrame = false;
        m_BypassedLastFrame = false;
        m_Device = nullptr;
        m_DeviceEpoch = 0ull;
        m_ComputeReady = false;
        m_Initialized = false;
    }

    bool VSMClusterCull::ReloadShaders(RHI::RHIDevice& device) {
        Shutdown();
        return Init(device);
    }

    bool VSMClusterCull::CreatePipelines(RHI::RHIDevice& device) {
        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        nri::RootConstantDesc rootConst{ 0u, sizeof(VSMCullPushConstants), cs };

        auto buildLayout = [&](uint32_t uavCount, RHI::RHIPipelineLayout& outLayout) -> bool {
            std::array<nri::DescriptorRangeDesc, 2> s2Ranges{};
            s2Ranges[0] = { 0u, 3u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };
            s2Ranges[1] = { 3u, uavCount, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

            nri::DescriptorRangeDesc s8Range{ 0u, 9u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::ALLOW_UPDATE_AFTER_SET };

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
            const auto val = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::VSMClusterCullCompute);
            if (!val.Valid || !outLayout.Init(pl)) {
                m_Diagnostic = std::string("VSMClusterCull layout invalid: ") + val.Diagnostic;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
            return true;
        };

        if (!buildLayout(9u, m_CullLayout) || !buildLayout(8u, m_TraverseLayout)) {
            return false;
        }

        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VSMClusterCull.hlsl", loaded, &loadErr)) {
            m_Diagnostic = "VSMClusterCull.hlsl load failed: " + loadErr;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        const bool useWaveOps = device.GetCapabilities().SupportsWaveOpsCompute;
        auto& compiler = RHI::RHIShaderCompiler::Get();
        auto compileEntry = [&](const char* entry, bool traversePass, RHI::RHIShaderBytecode& outCode) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            if (traversePass) {
                cd.Macros.push_back({ "KITE_VSM_TRAVERSE_PASS", "1" });
            }
            if (useWaveOps) {
                cd.Macros.push_back({ "KITE_VSM_USE_WAVE_OPS", "1" });
            }
            const auto res = compiler.Compile(cd);
            if (!res.Success) {
                m_Diagnostic = std::string("VSMClusterCull ") + entry + " compile failed: " + res.ErrorMessage;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
            outCode = std::move(res.Bytecode);
            return outCode.IsValid();
        };

        if (!compileEntry("CSClearCullState", false, m_ClearCS) ||
            !compileEntry("CSSeedRoots", false, m_SeedRootsCS) ||
            !compileEntry("CSPrepareTraverseArgs", false, m_PrepArgsCS) ||
            !compileEntry("CSFinalizeIndirectArgs", false, m_FinalizeArgsCS) ||
            !compileEntry("CSTraverseBVHLevel", true, m_TraverseCS)) {
            return false;
        }

        auto createPSO = [&](const RHI::RHIPipelineLayout& layout, const RHI::RHIShaderBytecode& code, nri::Pipeline*& outPSO) {
            RHI::RHIComputePipelineDesc pdesc{};
            pdesc.Layout = &layout;
            pdesc.ComputeShader = code;
            outPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(pdesc);
            return outPSO != nullptr;
        };

        if (!createPSO(m_CullLayout, m_ClearCS, m_ClearPSO) ||
            !createPSO(m_CullLayout, m_SeedRootsCS, m_SeedRootsPSO) ||
            !createPSO(m_CullLayout, m_PrepArgsCS, m_PrepArgsPSO) ||
            !createPSO(m_CullLayout, m_FinalizeArgsCS, m_FinalizeArgsPSO) ||
            !createPSO(m_TraverseLayout, m_TraverseCS, m_TraversePSO)) {
            m_Diagnostic = "VSMClusterCull PSO creation failed.";
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        return true;
    }

    bool VSMClusterCull::CreateBuffers() {
        RHI::RHIBufferDesc argsDesc{};
        argsDesc.Size = 20ull * sizeof(uint32_t);
        argsDesc.StructureStride = sizeof(uint32_t);
        argsDesc.Usage = RHI::RHIBufferUsage::ShaderResource |
                         RHI::RHIBufferUsage::ShaderResourceStorage |
                         RHI::RHIBufferUsage::Argument;
        argsDesc.MemoryLocation = RHI::RHIMemoryLocation::Device;
        argsDesc.DebugName = "VSMCullIndirectArgs";

        const GPUFoliageInstanceMeta dummyFoliageMeta{};
        if (!m_NodeQueueA.Init(RHI::RHIBufferDesc::Structured(
                kVSMMaxCullQueueNodes, sizeof(VSMCullQueueNodeCPU), true, RHI::RHIMemoryLocation::Device, "VSMCullQueueA")) ||
            !m_NodeQueueB.Init(RHI::RHIBufferDesc::Structured(
                kVSMMaxCullQueueNodes, sizeof(VSMCullQueueNodeCPU), true, RHI::RHIMemoryLocation::Device, "VSMCullQueueB")) ||
            !m_SelectedClustersBuffer.Init(RHI::RHIBufferDesc::Structured(
                kVSMMaxSelectedClusters, 32u, true, RHI::RHIMemoryLocation::Device, "VSMSelectedClusters")) ||
            !m_SWQueueBuffer.Init(RHI::RHIBufferDesc::Structured(
                kVSMMaxTileBins, sizeof(VSMTileBinRecord), true, RHI::RHIMemoryLocation::Device, "VSMSWQueue")) ||
            !m_HWQueueBuffer.Init(RHI::RHIBufferDesc::Structured(
                kVSMMaxTileBins, sizeof(VSMTileBinRecord), true, RHI::RHIMemoryLocation::Device, "VSMHWQueue")) ||
            !m_CullCountersBuffer.Init(RHI::RHIBufferDesc::Structured(
                8u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "VSMCullCounters")) ||
            !m_DummyVPAGRequestBuffer.Init(RHI::RHIBufferDesc::Structured(
                4u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device, "VSMDummyVPAGReq")) ||
            !m_DummyVGPageTableBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUPageTableEntry), false, RHI::RHIMemoryLocation::Device, "VSMDummyVGPageTable")) ||
            !m_DummyVGUintBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(uint32_t), false, RHI::RHIMemoryLocation::Device, "VSMDummyVGUint")) ||
            !m_DummyVGInstDescBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUInstanceStreamingDesc), false, RHI::RHIMemoryLocation::Device, "VSMDummyVGInstDesc")) ||
            !m_DummyFoliageMetaBuffer.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUFoliageInstanceMeta), false, RHI::RHIMemoryLocation::HostUpload, "VSMDummyFoliageMeta"), &dummyFoliageMeta) ||
            !m_FallbackSpace8Buffer.Init(RHI::RHIBufferDesc::Structured(
                1u, 256u, false, RHI::RHIMemoryLocation::Device, "VSMFallbackSpace8")) ||
            !m_IndirectArgsBuffer.Init(argsDesc)) {
            m_Diagnostic = "VSMClusterCull: failed allocating device queues/indirect buffers.";
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }
        return true;
    }

    bool VSMClusterCull::InitSlots() {
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            auto& slot = m_Slots[i];
            RHI::RHIDescriptorPoolDesc poolDesc{};
            poolDesc.MaxDescriptorSets = 8u;
            poolDesc.MaxStructuredBuffers = 48u;
            poolDesc.MaxStorageStructuredBuffers = 48u;
            poolDesc.Flags = nri::DescriptorPoolBits::ALLOW_UPDATE_AFTER_SET;
            poolDesc.DebugName = "VSMClusterCullPool_" + std::to_string(i);
            if (!slot.Pool.Init(poolDesc)) {
                return false;
            }
            slot.CullSpace2Set = slot.Pool.AllocateDescriptorSet(m_CullLayout, 0u);
            slot.CullSpace8Set = slot.Pool.AllocateDescriptorSet(m_CullLayout, 1u);
            slot.TraverseSpace2Set = slot.Pool.AllocateDescriptorSet(m_TraverseLayout, 0u);
            slot.TraverseSpace8Set = slot.Pool.AllocateDescriptorSet(m_TraverseLayout, 1u);
            if (!slot.CullSpace2Set || !slot.CullSpace8Set ||
                !slot.TraverseSpace2Set || !slot.TraverseSpace8Set) {
                return false;
            }

            RHI::RHIBufferDesc rbDesc{};
            rbDesc.Size = 8ull * sizeof(uint32_t);
            rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "VSMCullCountersReadback_" + std::to_string(i);
            if (!slot.CountersReadbackBuffer.Init(rbDesc)) {
                return false;
            }
            slot.Completion = {};
            slot.InFlight = false;
            slot.HasReadback = false;
            slot.ResetDescriptorCache();
        }
        return true;
    }

    void VSMClusterCull::PollCompletedTelemetry() {
        if (!m_Initialized || !m_Device) return;
        for (auto& slot : m_Slots) {
            if (!slot.HasReadback) continue;
            if (slot.Completion && !m_Device->IsCompleted(slot.Completion)) continue;
            if (void* mapped = slot.CountersReadbackBuffer.Map()) {
                uint32_t c[8]{};
                std::memcpy(c, mapped, sizeof(c));
                slot.CountersReadbackBuffer.Unmap();
                m_LastTelemetry.SurvivedClusters = std::min(c[2], kVSMMaxSelectedClusters);
                m_LastTelemetry.SWBinnedTiles = std::min(c[3], kVSMMaxTileBins);
                m_LastTelemetry.HWBinnedTiles = std::min(c[4], kVSMMaxTileBins);
                m_LastTelemetry.CulledNodes = c[5];
                m_LastTelemetry.DirtyPyramidRejected = c[6];
                m_LastTelemetry.VPAGRequestsEmitted = c[7];
            }
            slot.HasReadback = false;
            slot.InFlight = false;
        }
    }

    bool VSMClusterCull::ReadbackLastTelemetryNowForTest(VSMCullTelemetry& outTelemetry) {
        if (!m_Initialized || !m_Device) return false;
        (void)m_Device->WaitIdle();
        PollCompletedTelemetry();
        if (m_BypassedLastFrame) {
            m_LastTelemetry = {};
        }
        outTelemetry = m_LastTelemetry;
        return true;
    }

    bool VSMClusterCull::AcquireSlot(size_t& outSlot) {
        PollCompletedTelemetry();
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!m_Slots[i].InFlight || !m_Slots[i].Completion || m_Device->IsCompleted(m_Slots[i].Completion)) {
                m_Slots[i].InFlight = false;
                outSlot = i;
                return true;
            }
        }
        (void)m_Device->WaitIdle();
        PollCompletedTelemetry();
        for (auto& s : m_Slots) s.InFlight = false;
        outSlot = 0u;
        return true;
    }

    void VSMClusterCull::MarkSubmitted(RHI::RHICompletionToken completion) {
        if (m_RecordedThisFrame && m_ActiveSlot < m_Slots.size()) {
            m_Slots[m_ActiveSlot].Completion = completion;
            m_Slots[m_ActiveSlot].InFlight = true;
            m_Slots[m_ActiveSlot].HasReadback = true;
        }
        m_RecordedThisFrame = false;
    }

    RenderPassResult VSMClusterCull::ClusterCullStagePass::Configure(const RenderPassContext& context) {
        if (!m_Owner->m_Initialized || !m_Owner->m_ComputeReady ||
            !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled ||
            !m_Owner->m_Frame->Manager || !m_Owner->m_Frame->Manager->IsInitialized() ||
            !context.Capabilities.Compute) {
            m_Owner->m_BypassedLastFrame = true;
            m_Owner->m_LastTelemetry = {};
            return { RenderPassStatus::Disabled, "VSMClusterCull bypassed" };
        }
        if (m_Owner->m_Frame->Manager->GetDirtyTileCount() == 0u) {
            m_Owner->m_BypassedLastFrame = true;
            m_Owner->m_LastTelemetry = {};
            return { RenderPassStatus::Disabled, "VSMClusterCull bypassed (no dirty tiles)" };
        }
        m_Owner->m_BypassedLastFrame = false;
        return {};
    }

    void VSMClusterCull::ClusterCullStagePass::Declare(RenderGraph& graph) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled || !m_Owner->m_Frame->Manager) {
            return;
        }
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto& mgrSlot = mgr->GetActiveSlot();

        graph.AddPass(GetName(), std::vector<RenderGraph::Use>{}, { "VSMDirtyPyramid" });

        (void)graph.DeclareBuffer(GetName(), mgrSlot.ViewDescUploadBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
        (void)graph.DeclareBuffer(
            GetName(), mgr->GetVirtualPageTableBuffer().AcquireLease(),
            RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, mgr->HasUploadedPageTable());
        (void)graph.DeclareBuffer(
            GetName(), mgr->GetDirtyPyramidBuffer().AcquireLease(),
            RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, mgr->IsDirtyPyramidInitializedOnGPU());

        (void)graph.DeclareBuffer(GetName(), m_Owner->m_NodeQueueA.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(GetName(), m_Owner->m_NodeQueueB.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(GetName(), m_Owner->m_SelectedClustersBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(GetName(), m_Owner->m_SWQueueBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(GetName(), m_Owner->m_HWQueueBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(
            GetName(), m_Owner->m_CullCountersBuffer.AcquireLease(),
            RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopySource, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(
            GetName(), m_Owner->m_IndirectArgsBuffer.AcquireLease(),
            RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::ArgumentBuffer, RenderGraph::Access::Write, false);

        const bool hasLiveVG = f.VGBindings && f.VGBindings->Active &&
            f.VGBindings->PageTable && f.VGBindings->PageTable->IsValid() &&
            f.VGBindings->GroupResidencyMask && f.VGBindings->GroupResidencyMask->IsValid() &&
            f.VGBindings->ClusterPageMap && f.VGBindings->ClusterPageMap->IsValid() &&
            f.VGBindings->GroupPageMap && f.VGBindings->GroupPageMap->IsValid() &&
            f.VGBindings->InstanceStreaming && f.VGBindings->InstanceStreaming->IsValid() &&
            f.VGBindings->PageReqHashKeys && f.VGBindings->PageReqHashKeys->IsValid() &&
            f.VGBindings->PageReqHashPriorities && f.VGBindings->PageReqHashPriorities->IsValid();

        if (hasLiveVG) {
            (void)graph.DeclareBuffer(GetName(), f.VGBindings->PageTable->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            (void)graph.DeclareBuffer(GetName(), f.VGBindings->GroupResidencyMask->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            (void)graph.DeclareBuffer(GetName(), f.VGBindings->ClusterPageMap->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            (void)graph.DeclareBuffer(GetName(), f.VGBindings->GroupPageMap->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            (void)graph.DeclareBuffer(GetName(), f.VGBindings->InstanceStreaming->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            (void)graph.DeclareBuffer(
                GetName(), f.VGBindings->PageReqHashKeys->AcquireLease(),
                RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
            (void)graph.DeclareBuffer(
                GetName(), f.VGBindings->PageReqHashPriorities->AcquireLease(),
                RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
        } else {
            (void)graph.DeclareBuffer(GetName(), m_Owner->m_DummyVGPageTableBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            (void)graph.DeclareBuffer(GetName(), m_Owner->m_DummyVGUintBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            (void)graph.DeclareBuffer(GetName(), m_Owner->m_DummyVGInstDescBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            if (f.VPAGPageRequestBuffer && f.VPAGPageRequestBuffer->IsValid()) {
                (void)graph.DeclareBuffer(
                    GetName(), f.VPAGPageRequestBuffer->AcquireLease(),
                    RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            } else {
                (void)graph.DeclareBuffer(
                    GetName(), m_Owner->m_DummyVPAGRequestBuffer.AcquireLease(),
                    RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
            }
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
            if (f.FoliageMetaBuffer && f.FoliageMetaBuffer->IsValid()) {
                (void)graph.DeclareBuffer(GetName(), f.FoliageMetaBuffer->AcquireLease(), RHI::RHIAccess::ShaderResourceRead);
            } else {
                (void)graph.DeclareBuffer(
                    GetName(), m_Owner->m_DummyFoliageMetaBuffer.AcquireLease(),
                    RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
            }
        } else {
            (void)graph.DeclareBuffer(
                GetName(), m_Owner->m_FallbackSpace8Buffer.AcquireLease(),
                RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
            (void)graph.DeclareBuffer(
                GetName(), m_Owner->m_DummyFoliageMetaBuffer.AcquireLease(),
                RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        }

        size_t slotIdx = 0u;
        if (m_Owner->AcquireSlot(slotIdx)) {
            m_Owner->m_ActiveSlot = slotIdx;
            (void)graph.DeclareBuffer(
                GetName(), m_Owner->m_Slots[slotIdx].CountersReadbackBuffer.AcquireLease(),
                RHI::RHIAccess::CopyDest, RenderGraph::Access::Write, false);
        }
    }

    RenderPassResult VSMClusterCull::ClusterCullStagePass::Prepare(const RenderPassContext&) {
        if (!m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Enabled || !m_Owner->m_Frame->Manager) {
            return RenderPassResult::Failed("VSMClusterCull: missing frame binding");
        }
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto& mgrSlot = mgr->GetActiveSlot();
        auto& slot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];

        const std::array<nri::Descriptor*, 3> s2Srvs = {
            mgrSlot.ViewDescUploadBuffer.GetSRV(),
            mgr->GetVirtualPageTableBuffer().GetSRV(),
            mgr->GetDirtyPyramidBuffer().GetSRV()
        };
        const bool hasLiveVG = f.VGBindings && f.VGBindings->Active &&
            f.VGBindings->PageTable && f.VGBindings->PageTable->IsValid() &&
            f.VGBindings->GroupResidencyMask && f.VGBindings->GroupResidencyMask->IsValid() &&
            f.VGBindings->ClusterPageMap && f.VGBindings->ClusterPageMap->IsValid() &&
            f.VGBindings->GroupPageMap && f.VGBindings->GroupPageMap->IsValid() &&
            f.VGBindings->InstanceStreaming && f.VGBindings->InstanceStreaming->IsValid() &&
            f.VGBindings->PageReqHashKeys && f.VGBindings->PageReqHashKeys->IsValid() &&
            f.VGBindings->PageReqHashPriorities && f.VGBindings->PageReqHashPriorities->IsValid();

        nri::Descriptor* vpagKeysUav = hasLiveVG
            ? f.VGBindings->PageReqHashKeys->GetUAV()
            : ((f.VPAGPageRequestBuffer && f.VPAGPageRequestBuffer->IsValid())
                ? f.VPAGPageRequestBuffer->GetUAV()
                : m_Owner->m_DummyVPAGRequestBuffer.GetUAV());
        nri::Descriptor* vpagPrioUav = hasLiveVG
            ? f.VGBindings->PageReqHashPriorities->GetUAV()
            : m_Owner->m_DummyVPAGRequestBuffer.GetUAV();

        const std::array<nri::Descriptor*, 9> s2CullUavs = {
            m_Owner->m_NodeQueueA.GetUAV(),
            m_Owner->m_NodeQueueB.GetUAV(),
            m_Owner->m_SelectedClustersBuffer.GetUAV(),
            m_Owner->m_SWQueueBuffer.GetUAV(),
            m_Owner->m_HWQueueBuffer.GetUAV(),
            m_Owner->m_CullCountersBuffer.GetUAV(),
            vpagKeysUav,
            vpagPrioUav,
            m_Owner->m_IndirectArgsBuffer.GetUAV()
        };
        const std::span<nri::Descriptor* const> s2TravUavs(s2CullUavs.data(), 8u);

        if (!s2Srvs[0] || !s2Srvs[1] || !s2Srvs[2] ||
            !s2CullUavs[0] || !s2CullUavs[1] || !s2CullUavs[2] || !s2CullUavs[3] ||
            !s2CullUavs[4] || !s2CullUavs[5] || !s2CullUavs[6] || !s2CullUavs[7] || !s2CullUavs[8]) {
            return RenderPassResult::Failed("VSMClusterCull: missing space2 descriptor handles");
        }
        const bool s2SrvDirty = (slot.LastS2SRVs[0] != s2Srvs[0] || slot.LastS2SRVs[1] != s2Srvs[1] || slot.LastS2SRVs[2] != s2Srvs[2]);
        if (s2SrvDirty) {
            if (!slot.Pool.UpdateBufferRange(slot.CullSpace2Set, 0u, 0u, s2Srvs) ||
                !slot.Pool.UpdateBufferRange(slot.TraverseSpace2Set, 0u, 0u, s2Srvs)) {
                return RenderPassResult::Failed("VSMClusterCull: failed updating space2 SRVs");
            }
            for (size_t i = 0u; i < 3u; ++i) slot.LastS2SRVs[i] = s2Srvs[i];
        }
        bool s2UavDirty = false;
        for (size_t i = 0u; i < 9u; ++i) {
            if (slot.LastS2CullUAVs[i] != s2CullUavs[i]) {
                s2UavDirty = true;
                break;
            }
        }
        if (s2UavDirty) {
            if (!slot.Pool.UpdateBufferRange(slot.CullSpace2Set, 1u, 0u, s2CullUavs) ||
                !slot.Pool.UpdateBufferRange(slot.TraverseSpace2Set, 1u, 0u, s2TravUavs)) {
                return RenderPassResult::Failed("VSMClusterCull: failed updating space2 UAVs");
            }
            for (size_t i = 0u; i < 9u; ++i) slot.LastS2CullUAVs[i] = s2CullUavs[i];
        }

        const bool useLiveGeo = f.GeometryArenaBuffer && f.GeometryArenaBuffer->IsValid() &&
                                f.InstancesBuffer && f.InstancesBuffer->IsValid() && f.InstanceCount > 0u;
        const bool useLiveDeform = useLiveGeo && f.DeformedArenaBuffer && f.DeformedArenaBuffer->IsValid();
        const bool useLiveFoliageMeta = useLiveGeo && f.FoliageMetaBuffer && f.FoliageMetaBuffer->IsValid();
        const std::array<nri::Descriptor*, 9> s8Srvs = {
            useLiveGeo ? f.InstancesBuffer->GetSRV() : m_Owner->m_FallbackSpace8Buffer.GetSRV(),
            useLiveGeo ? f.GeometryArenaBuffer->GetSRV() : m_Owner->m_FallbackSpace8Buffer.GetSRV(),
            useLiveDeform ? f.DeformedArenaBuffer->GetSRV() : m_Owner->m_FallbackSpace8Buffer.GetSRV(),
            hasLiveVG ? f.VGBindings->PageTable->GetSRV() : m_Owner->m_DummyVGPageTableBuffer.GetSRV(),
            hasLiveVG ? f.VGBindings->GroupResidencyMask->GetSRV() : m_Owner->m_DummyVGUintBuffer.GetSRV(),
            hasLiveVG ? f.VGBindings->ClusterPageMap->GetSRV() : m_Owner->m_DummyVGUintBuffer.GetSRV(),
            hasLiveVG ? f.VGBindings->GroupPageMap->GetSRV() : m_Owner->m_DummyVGUintBuffer.GetSRV(),
            hasLiveVG ? f.VGBindings->InstanceStreaming->GetSRV() : m_Owner->m_DummyVGInstDescBuffer.GetSRV(),
            useLiveFoliageMeta ? f.FoliageMetaBuffer->GetSRV() : m_Owner->m_DummyFoliageMetaBuffer.GetSRV()
        };
        bool s8Missing = false;
        for (auto* d : s8Srvs) {
            if (!d) s8Missing = true;
        }
        if (s8Missing) {
            return RenderPassResult::Failed("VSMClusterCull: missing space8 descriptor handles");
        }
        bool s8Dirty = false;
        for (size_t i = 0u; i < 9u; ++i) {
            if (slot.LastS8SRVs[i] != s8Srvs[i]) {
                s8Dirty = true;
                break;
            }
        }
        if (s8Dirty) {
            if (!slot.Pool.UpdateBufferRange(slot.CullSpace8Set, 0u, 0u, s8Srvs) ||
                !slot.Pool.UpdateBufferRange(slot.TraverseSpace8Set, 0u, 0u, s8Srvs)) {
                return RenderPassResult::Failed("VSMClusterCull: failed updating space8 descriptor sets");
            }
            for (size_t i = 0u; i < 9u; ++i) slot.LastS8SRVs[i] = s8Srvs[i];
        }
        return {};
    }

    RenderPassResult VSMClusterCull::ClusterCullStagePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_Owner->m_Frame.has_value() || !m_Owner->m_Frame->Manager) {
            return RenderPassResult::Failed("VSMClusterCull: missing command buffer or frame binding");
        }
        m_Recorder.SetContext(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VSMClusterCull: RenderGraph BeginPass failed");
        }

        auto& cmd = *context.Commands;
        const auto& f = *m_Owner->m_Frame;
        auto* mgr = f.Manager;
        auto& mgrSlot = mgr->GetActiveSlot();
        auto& slot = m_Owner->m_Slots[m_Owner->m_ActiveSlot];

        slot.InFlight = true;
        slot.Completion = {};
        m_Owner->m_RecordedThisFrame = true;

        cmd.KeepAlive(slot.Pool.AcquireLease());
        cmd.KeepAlive(slot.CountersReadbackBuffer.AcquireLease());
        cmd.KeepAlive(mgrSlot.ViewDescUploadBuffer.AcquireLease());
        cmd.KeepAlive(mgr->GetVirtualPageTableBuffer().AcquireLease());
        cmd.KeepAlive(mgr->GetDirtyPyramidBuffer().AcquireLease());
        cmd.KeepAlive(m_Owner->m_NodeQueueA.AcquireLease());
        cmd.KeepAlive(m_Owner->m_NodeQueueB.AcquireLease());
        cmd.KeepAlive(m_Owner->m_SelectedClustersBuffer.AcquireLease());
        cmd.KeepAlive(m_Owner->m_SWQueueBuffer.AcquireLease());
        cmd.KeepAlive(m_Owner->m_HWQueueBuffer.AcquireLease());
        cmd.KeepAlive(m_Owner->m_CullCountersBuffer.AcquireLease());
        cmd.KeepAlive(m_Owner->m_IndirectArgsBuffer.AcquireLease());
        const bool hasLiveVG = f.VGBindings && f.VGBindings->Active &&
            f.VGBindings->PageTable && f.VGBindings->PageTable->IsValid() &&
            f.VGBindings->GroupResidencyMask && f.VGBindings->GroupResidencyMask->IsValid() &&
            f.VGBindings->ClusterPageMap && f.VGBindings->ClusterPageMap->IsValid() &&
            f.VGBindings->GroupPageMap && f.VGBindings->GroupPageMap->IsValid() &&
            f.VGBindings->InstanceStreaming && f.VGBindings->InstanceStreaming->IsValid() &&
            f.VGBindings->PageReqHashKeys && f.VGBindings->PageReqHashKeys->IsValid() &&
            f.VGBindings->PageReqHashPriorities && f.VGBindings->PageReqHashPriorities->IsValid();
        if (hasLiveVG) {
            cmd.KeepAlive(f.VGBindings->PageTable->AcquireLease());
            cmd.KeepAlive(f.VGBindings->GroupResidencyMask->AcquireLease());
            cmd.KeepAlive(f.VGBindings->ClusterPageMap->AcquireLease());
            cmd.KeepAlive(f.VGBindings->GroupPageMap->AcquireLease());
            cmd.KeepAlive(f.VGBindings->InstanceStreaming->AcquireLease());
            cmd.KeepAlive(f.VGBindings->PageReqHashKeys->AcquireLease());
            cmd.KeepAlive(f.VGBindings->PageReqHashPriorities->AcquireLease());
        } else {
            cmd.KeepAlive(m_Owner->m_DummyVGPageTableBuffer.AcquireLease());
            cmd.KeepAlive(m_Owner->m_DummyVGUintBuffer.AcquireLease());
            cmd.KeepAlive(m_Owner->m_DummyVGInstDescBuffer.AcquireLease());
            if (f.VPAGPageRequestBuffer && f.VPAGPageRequestBuffer->IsValid()) {
                cmd.KeepAlive(f.VPAGPageRequestBuffer->AcquireLease());
            } else {
                cmd.KeepAlive(m_Owner->m_DummyVPAGRequestBuffer.AcquireLease());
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
            if (f.FoliageMetaBuffer && f.FoliageMetaBuffer->IsValid()) {
                cmd.KeepAlive(f.FoliageMetaBuffer->AcquireLease());
            } else {
                cmd.KeepAlive(m_Owner->m_DummyFoliageMetaBuffer.AcquireLease());
            }
        } else {
            cmd.KeepAlive(m_Owner->m_FallbackSpace8Buffer.AcquireLease());
            cmd.KeepAlive(m_Owner->m_DummyFoliageMetaBuffer.AcquireLease());
        }

        const uint32_t viewCount = static_cast<uint32_t>(std::min<size_t>(mgr->GetViews().size(), kVSMMaxTotalViews));
        const bool hasVPAG = hasLiveVG;
        VSMCullPushConstants pc{};
        pc.InstanceCount = f.InstanceCount;
        pc.ViewCount = viewCount;
        pc.MaxQueueNodes = kVSMMaxCullQueueNodes;
        pc.MaxSelectedClusters = kVSMMaxSelectedClusters;
        pc.MaxTileBins = kVSMMaxTileBins;
        pc.TilesPerAxis = std::max(1u, mgr->GetPoolConfig().TilesPerAxis);
        pc.SrcQueue = 0u;
        pc.FlagsAndSWThresh = EncodeFlagsAndSWThresh(f.SWThresholdPx, hasVPAG);

        auto bindCullLayout = [&]() {
            cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_CullLayout);
            slot.Pool.Bind(cmd.GetNative());
            RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.CullSpace2Set, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, slot.CullSpace8Set, nri::BindPoint::COMPUTE);
        };

        auto addComputeUAVBuffer = [](RHI::RHIBarrierGroup& bg, nri::Buffer* buf) {
            if (buf) {
                bg.AddBuffer(
                    buf,
                    RHI::RHIAccess::ShaderResourceStorage,
                    RHI::RHIAccess::ShaderResourceStorage,
                    RHI::RHIPipelineStage::ComputeShader,
                    RHI::RHIPipelineStage::ComputeShader);
            }
        };

        bindCullLayout();
        cmd.SetPipeline(m_Owner->m_ClearPSO);
        cmd.SetRootConstants(0u, &pc, sizeof(pc), nri::BindPoint::COMPUTE);
        cmd.Dispatch(1u, 1u, 1u);
        {
            RHI::RHIBarrierGroup b;
            addComputeUAVBuffer(b, m_Owner->m_CullCountersBuffer.GetNative());
            addComputeUAVBuffer(b, m_Owner->m_IndirectArgsBuffer.GetNative());
            cmd.PipelineBarrier(b);
        }

        const bool hasGeo = (f.GeometryArenaBuffer && f.GeometryArenaBuffer->IsValid() &&
                             f.InstancesBuffer && f.InstancesBuffer->IsValid() &&
                             f.InstanceCount > 0u && viewCount > 0u);
        const uint32_t maxLevels = std::max(1u, std::min(f.MaxActiveBVHDepth, kVSMMaxBVHDepth));
        if (hasGeo) {
            const uint32_t pairs = f.InstanceCount * viewCount;
            cmd.SetPipeline(m_Owner->m_SeedRootsPSO);
            cmd.SetRootConstants(0u, &pc, sizeof(pc), nri::BindPoint::COMPUTE);
            cmd.Dispatch((pairs + 63u) / 64u, 1u, 1u);
            {
                RHI::RHIBarrierGroup b;
                addComputeUAVBuffer(b, m_Owner->m_CullCountersBuffer.GetNative());
                addComputeUAVBuffer(b, m_Owner->m_NodeQueueA.GetNative());
                addComputeUAVBuffer(b, m_Owner->m_SelectedClustersBuffer.GetNative());
                addComputeUAVBuffer(b, m_Owner->m_SWQueueBuffer.GetNative());
                addComputeUAVBuffer(b, m_Owner->m_HWQueueBuffer.GetNative());
                if (hasVPAG) {
                    addComputeUAVBuffer(b, f.VGBindings->PageReqHashKeys->GetNative());
                    addComputeUAVBuffer(b, f.VGBindings->PageReqHashPriorities->GetNative());
                }
                cmd.PipelineBarrier(b);
            }

            for (uint32_t level = 0u; level < maxLevels; ++level) {
                const uint32_t src = level & 1u;
                pc.SrcQueue = src;

                bindCullLayout();
                cmd.SetPipeline(m_Owner->m_PrepArgsPSO);
                cmd.SetRootConstants(0u, &pc, sizeof(pc), nri::BindPoint::COMPUTE);
                cmd.Dispatch(1u, 1u, 1u);

                {
                    RHI::RHIBarrierGroup prepBarrier;
                    prepBarrier.AddBuffer(
                        m_Owner->m_IndirectArgsBuffer.GetNative(),
                        RHI::RHIAccess::ShaderResourceStorage,
                        RHI::RHIAccess::ArgumentBuffer,
                        RHI::RHIPipelineStage::ComputeShader,
                        RHI::RHIPipelineStage::Indirect);
                    addComputeUAVBuffer(prepBarrier, m_Owner->m_CullCountersBuffer.GetNative());
                    cmd.PipelineBarrier(prepBarrier);
                }

                cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Owner->m_TraverseLayout);
                slot.Pool.Bind(cmd.GetNative());
                RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 0u, slot.TraverseSpace2Set, nri::BindPoint::COMPUTE);
                RHI::RHIDescriptorPool::BindDescriptorSet(cmd.GetNative(), 1u, slot.TraverseSpace8Set, nri::BindPoint::COMPUTE);
                cmd.SetPipeline(m_Owner->m_TraversePSO);
                cmd.SetRootConstants(0u, &pc, sizeof(pc), nri::BindPoint::COMPUTE);
                cmd.DispatchIndirect(m_Owner->m_IndirectArgsBuffer, static_cast<uint64_t>(src) * 16ull);

                {
                    RHI::RHIBarrierGroup postTraverse;
                    postTraverse.AddBuffer(
                        m_Owner->m_IndirectArgsBuffer.GetNative(),
                        RHI::RHIAccess::ArgumentBuffer,
                        RHI::RHIAccess::ShaderResourceStorage,
                        RHI::RHIPipelineStage::Indirect,
                        RHI::RHIPipelineStage::ComputeShader);
                    addComputeUAVBuffer(postTraverse, m_Owner->m_CullCountersBuffer.GetNative());
                    addComputeUAVBuffer(postTraverse, m_Owner->m_NodeQueueA.GetNative());
                    addComputeUAVBuffer(postTraverse, m_Owner->m_NodeQueueB.GetNative());
                    if (level + 1u == maxLevels) {
                        addComputeUAVBuffer(postTraverse, m_Owner->m_SelectedClustersBuffer.GetNative());
                        addComputeUAVBuffer(postTraverse, m_Owner->m_SWQueueBuffer.GetNative());
                        addComputeUAVBuffer(postTraverse, m_Owner->m_HWQueueBuffer.GetNative());
                        if (hasVPAG) {
                            addComputeUAVBuffer(postTraverse, f.VGBindings->PageReqHashKeys->GetNative());
                            addComputeUAVBuffer(postTraverse, f.VGBindings->PageReqHashPriorities->GetNative());
                        }
                    }
                    cmd.PipelineBarrier(postTraverse);
                }
            }

            bindCullLayout();
            cmd.SetPipeline(m_Owner->m_FinalizeArgsPSO);
            cmd.SetRootConstants(0u, &pc, sizeof(pc), nri::BindPoint::COMPUTE);
            cmd.Dispatch(1u, 1u, 1u);
        }

        {
            RHI::RHIBarrierGroup endBarrier;
            endBarrier.AddBuffer(
                m_Owner->m_IndirectArgsBuffer.GetNative(),
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIAccess::ArgumentBuffer,
                RHI::RHIPipelineStage::ComputeShader,
                RHI::RHIPipelineStage::Indirect);
            endBarrier.AddBuffer(
                m_Owner->m_CullCountersBuffer.GetNative(),
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIAccess::CopySource,
                RHI::RHIPipelineStage::ComputeShader,
                RHI::RHIPipelineStage::Copy);
            cmd.PipelineBarrier(endBarrier);
        }

        const uint64_t cntBytes = 8ull * sizeof(uint32_t);
        cmd.CopyBuffer(*slot.CountersReadbackBuffer.GetNative(), 0ull, *m_Owner->m_CullCountersBuffer.GetNative(), 0ull, cntBytes);
        cmd.TransitionBuffer(m_Owner->m_CullCountersBuffer.GetNative(), RHI::RHIAccess::CopySource, RHI::RHIAccess::ShaderResourceStorage);

        if (f.DispatchCount) {
            *f.DispatchCount += hasGeo ? (2u + maxLevels * 2u + 1u) : 1u;
        }
        if (!cmd.IsRecording()) {
            return RenderPassResult::Failed("VSMClusterCull: command recording failed: " + context.Graph->GetError());
        }
        return {};
    }

    void VSMClusterCull::ClusterCullStagePass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
    }

} // namespace Kite::Passes
