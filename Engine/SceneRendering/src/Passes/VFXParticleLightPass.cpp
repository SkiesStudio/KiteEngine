#include "VFXParticleLightPass.hpp"
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <algorithm>
#include <array>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        constexpr uint32_t kNumSlots = 4u;
        constexpr uint32_t kInitialSlicesPerSlot = 32u;
        constexpr uint32_t kInitialEmitterSetsPerSlot = 16u;
        constexpr const char* kCopyPassName = "VFXParticleLightCopy";
        constexpr const char* kMergePassName = "VFXParticleLightMerge";
    } // namespace

    bool VFXParticleLightPass::Init(RHIDevice& device) {
        Shutdown();
        m_Device = &device;

        nri::RootDescriptorDesc rootCBV{ 0u, nri::DescriptorType::CONSTANT_BUFFER, nri::StageBits::COMPUTE_SHADER };

        nri::DescriptorRangeDesc srvRange{};
        srvRange.baseRegisterIndex = 0u;
        srvRange.descriptorNum = 3u; // t0=RenderParticles, t1=AliveIndices, t2=PoolCounters
        srvRange.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        srvRange.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc uavRange{};
        uavRange.baseRegisterIndex = 0u;
        uavRange.descriptorNum = 4u; // u0=MergedHeader, u1=MergedLights, u2=StagingLights, u3=StagingCount
        uavRange.descriptorType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
        uavRange.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorSetDesc sets[2]{};
        sets[0] = { 1u, &srvRange, 1u };
        sets[1] = { 2u, &uavRange, 1u };

        nri::PipelineLayoutDesc plDesc{};
        plDesc.rootRegisterSpace = 0u;
        plDesc.rootConstants = nullptr;
        plDesc.rootConstantNum = 0u;
        plDesc.rootDescriptors = &rootCBV;
        plDesc.rootDescriptorNum = 1u;
        plDesc.descriptorSets = sets;
        plDesc.descriptorSetNum = 2u;
        plDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_ComputeLayout.Init(plDesc) ||
            !CompileComputePipelines(device) ||
            !CreateSharedResources()) {
            Shutdown();
            return false;
        }

        m_Initialized = true;
        return true;
    }

    bool VFXParticleLightPass::CompileComputePipelines(RHIDevice& device) {
        std::string source;
        std::filesystem::path sourcePath;
        if (!LoadSceneShaderSource("VFXMergeParticleLights.hlsl", sourcePath, source, "VFXParticleLightPass")) {
            return false;
        }

        std::vector<SceneShaderBatchItem> items = {
            { &source, sourcePath, "ClearParticleLightStagingCS", RHIShaderStage::Compute, "6_0", {}, &m_ClearStagingCS, "VFXParticleLightPass" },
            { &source, sourcePath, "ExtractGpuParticleLightsCS",  RHIShaderStage::Compute, "6_0", {}, &m_ExtractLightsCS, "VFXParticleLightPass" },
            { &source, sourcePath, "VFXMergeParticleLightsCS",    RHIShaderStage::Compute, "6_0", {}, &m_MergeLightsCS,   "VFXParticleLightPass" }
        };
        if (!CompileSceneShaderBatch(device, items)) {
            return false;
        }

        auto makePSO = [&](const RHIShaderBytecode& bc) -> nri::Pipeline* {
            RHIComputePipelineDesc desc{};
            desc.Layout = &m_ComputeLayout;
            desc.ComputeShader = bc;
            return RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        };
        m_ClearStagingPipeline = makePSO(m_ClearStagingCS);
        m_ExtractLightsPipeline = makePSO(m_ExtractLightsCS);
        m_MergeLightsPipeline = makePSO(m_MergeLightsCS);
        return m_ClearStagingPipeline && m_ExtractLightsPipeline && m_MergeLightsPipeline;
    }

    bool VFXParticleLightPass::CreateSharedResources() {
        const VFXRenderParticle zeroParticle{};
        const uint32_t zeroIdx = 0u;
        const std::array<uint32_t, 8> zeroCounters{};
        if (!m_DummyParticlesBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(VFXRenderParticle), false, RHIMemoryLocation::Device, "VFXPL_DummyParticles"),
                &zeroParticle) ||
            !m_DummyAliveIndicesBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(uint32_t), false, RHIMemoryLocation::Device, "VFXPL_DummyAlive"),
                &zeroIdx) ||
            !m_DummyCountersBuffer.Init(RHIBufferDesc::Structured(
                8u, sizeof(uint32_t), false, RHIMemoryLocation::Device, "VFXPL_DummyCounters"),
                zeroCounters.data())) {
            return false;
        }

        m_Slots.resize(kNumSlots);
        for (uint32_t i = 0u; i < kNumSlots; ++i) {
            auto& slot = m_Slots[i];
            if (!slot.StagingLightsBuffer.Init(RHIBufferDesc::Structured(
                    kVFXMaxParticleLightsPerFrame, sizeof(VFXGpuParticleLight), true,
                    RHIMemoryLocation::Device, "VFXPL_StagingLights_" + std::to_string(i))) ||
                !slot.StagingCountBuffer.Init(RHIBufferDesc::Structured(
                    1u, sizeof(uint32_t), true,
                    RHIMemoryLocation::Device, "VFXPL_StagingCount_" + std::to_string(i)))) {
                return false;
            }
            if (!EnsureSlotCapacity(slot, kInitialSlicesPerSlot, kInitialEmitterSetsPerSlot)) {
                return false;
            }
        }
        return true;
    }

    bool VFXParticleLightPass::EnsureSlotCapacity(FrameSlot& slot, uint32_t sliceCount, uint32_t emitterCount) {
        const uint32_t reqSlices = std::max(kInitialSlicesPerSlot, sliceCount);
        if (!slot.ParamsCBVBuffer.IsValid() || slot.ParamsSliceCapacity < reqSlices) {
            uint32_t cap = std::max(reqSlices, slot.ParamsSliceCapacity * 2u);
            if (!slot.ParamsCBVBuffer.Init(RHIBufferDesc::DynamicConstantPool(
                    cap, sizeof(VFXParticleLightCB), RHIMemoryLocation::HostUpload, "VFXPL_CBV"))) {
                return false;
            }
            slot.ParamsSliceCapacity = cap;
        }

        const uint32_t reqSets = std::max(kInitialEmitterSetsPerSlot, emitterCount);
        if (!slot.DescriptorPool.IsValid() || slot.EmitterSetCapacity < reqSets) {
            slot.EmitterSrvSets.clear();
            slot.UavSet = nullptr;
            slot.DummySrvSet = nullptr;
            slot.DescriptorPool.Shutdown();

            const uint32_t newCap = std::max(reqSets, slot.EmitterSetCapacity * 2u);
            RHIDescriptorPoolDesc poolDesc{};
            poolDesc.MaxDescriptorSets = newCap + 4u;
            poolDesc.MaxStructuredBuffers = (newCap + 2u) * 3u;
            poolDesc.MaxStorageStructuredBuffers = 8u;
            poolDesc.DebugName = "VFXPL_DescPool";
            if (!slot.DescriptorPool.Init(poolDesc)) {
                return false;
            }
            slot.UavSet = slot.DescriptorPool.AllocateDescriptorSet(m_ComputeLayout, 1u);
            slot.DummySrvSet = slot.DescriptorPool.AllocateDescriptorSet(m_ComputeLayout, 0u);
            if (!slot.UavSet || !slot.DummySrvSet ||
                !slot.DescriptorPool.UpdateBufferRange(slot.DummySrvSet, 0u, 0u, {
                    m_DummyParticlesBuffer.GetSRV(),
                    m_DummyAliveIndicesBuffer.GetSRV(),
                    m_DummyCountersBuffer.GetSRV()
                })) {
                return false;
            }
            slot.EmitterSrvSets.resize(newCap, nullptr);
            for (uint32_t i = 0u; i < newCap; ++i) {
                slot.EmitterSrvSets[i] = slot.DescriptorPool.AllocateDescriptorSet(m_ComputeLayout, 0u);
                if (!slot.EmitterSrvSets[i]) return false;
            }
            slot.EmitterSetCapacity = newCap;
        }
        return true;
    }

    void VFXParticleLightPass::Shutdown() {
        m_Recorder.Reset();
        m_PendingInputs = {};
        ClearPendingWork();
        for (auto& slot : m_Slots) {
            slot.ParamsCBVBuffer.Shutdown();
            slot.StagingLightsBuffer.Shutdown();
            slot.StagingCountBuffer.Shutdown();
            slot.DescriptorPool.Shutdown();
            slot.UavSet = nullptr;
            slot.DummySrvSet = nullptr;
            slot.EmitterSrvSets.clear();
            slot.ParamsSliceCapacity = 0u;
            slot.EmitterSetCapacity = 0u;
        }
        m_Slots.clear();
        m_DummyParticlesBuffer.Shutdown();
        m_DummyAliveIndicesBuffer.Shutdown();
        m_DummyCountersBuffer.Shutdown();
        m_ClearStagingPipeline = nullptr;
        m_ExtractLightsPipeline = nullptr;
        m_MergeLightsPipeline = nullptr;
        m_ComputeLayout.Shutdown();
        m_ClearStagingCS = {};
        m_ExtractLightsCS = {};
        m_MergeLightsCS = {};
        m_ActiveSlot = 0u;
        m_Device = nullptr;
        m_Initialized = false;
    }

    void VFXParticleLightPass::ClearPendingWork() {
        m_Steps.clear();
        m_ScratchCBSlices.clear();
        m_MergeSliceOffsetBytes = 0u;
        m_UploadHeaderBuffer = nullptr;
        m_UploadLightsBuffer = nullptr;
        m_MergedHeaderBuffer = nullptr;
        m_MergedLightsBuffer = nullptr;
        m_StaticLightCount = 0u;
        m_MergedLightCapacity = 0u;
    }

    bool VFXParticleLightPass::PrepareFrame(const RenderWorld& world,
                                            const VFXSimulationPass& simPass,
                                            const ClusterLightCuller& clusterCuller) {
        ClearPendingWork();
        if (!m_Initialized || !m_Device) return false;
        if (!clusterCuller.UsesMergedBuffers()) return true;

        const RHIBuffer* upHdr = clusterCuller.GetActiveUploadHeaderBuffer();
        const RHIBuffer* upLights = clusterCuller.GetActiveUploadLightsBuffer();
        const RHIBuffer* mgHdr = clusterCuller.GetActiveMergedHeaderBuffer();
        const RHIBuffer* mgLights = clusterCuller.GetActiveMergedLightsBuffer();
        if (!upHdr || !upHdr->IsValid() || !upLights || !upLights->IsValid() ||
            !mgHdr || !mgHdr->IsValid() || !mgLights || !mgLights->IsValid()) {
            return false;
        }

        const uint32_t mergedCap = std::max(1u, clusterCuller.GetActiveMergedLightCapacity());
        const uint32_t staticCount = clusterCuller.GetActiveStaticLightCount();
        const uint32_t cpuParticleLightsUsed = static_cast<uint32_t>(
            std::min<size_t>(world.VFX.CpuParticleLights.size(), kVFXMaxParticleLightsPerFrame));
        const uint32_t gpuLightBudget = (cpuParticleLightsUsed < kVFXMaxParticleLightsPerFrame)
            ? (kVFXMaxParticleLightsPerFrame - cpuParticleLightsUsed)
            : 0u;

        for (const auto& gpuStep : world.VFX.GpuEmitters) {
            if (!gpuStep.LightConfig.Enabled || gpuStep.LightConfig.MaxLights == 0u ||
                gpuStep.LightConfig.Range <= 0.0f || gpuStep.LightConfig.Intensity <= 0.0f) {
                continue;
            }
            const auto simView = simPass.GetEmitterRenderView(gpuStep.PersistentPoolKey);
            if (!simView.RenderParticlesBuffer || !simView.RenderParticlesBuffer->IsValid() ||
                !simView.AliveIndicesBuffer || !simView.AliveIndicesBuffer->IsValid() ||
                !simView.CountersBuffer || !simView.CountersBuffer->IsValid()) {
                continue;
            }

            VFXParticleLightCB cb{};
            cb.LocalToWorld = gpuStep.LightConfig.LocalToWorld;
            cb.LightParams0 = {
                gpuStep.LightConfig.Range,
                gpuStep.LightConfig.Intensity,
                std::clamp(gpuStep.LightConfig.Ratio, 0.0f, 1.0f),
                0.0f
            };
            cb.ColorTint = glm::vec4(gpuStep.LightConfig.ColorTint, 0.0f);
            uint32_t flags = 0u;
            if (gpuStep.LightConfig.SimulationSpace == VFXSimulationSpaceMode::Local) flags |= 1u;
            if (gpuStep.LightConfig.UseParticleColor) flags |= 2u;
            if (gpuStep.LightConfig.SizeAffectsRange) flags |= 4u;
            if (gpuStep.LightConfig.AlphaAffectsIntensity) flags |= 8u;
            cb.ConfigU32 = {
                std::min(std::max(1u, gpuStep.LightConfig.MaxLights), kVFXMaxParticleLightsPerEmitter),
                flags,
                gpuLightBudget,
                mergedCap
            };

            EmitterStep step{};
            step.CBSlicesOffsetBytes = static_cast<uint32_t>(m_ScratchCBSlices.size() * sizeof(VFXParticleLightCB));
            step.RenderParticlesBuffer = simView.RenderParticlesBuffer;
            step.AliveIndicesBuffer = simView.AliveIndicesBuffer;
            step.CountersBuffer = simView.CountersBuffer;
            m_ScratchCBSlices.push_back(cb);
            m_Steps.push_back(step);
        }

        if (m_Steps.empty()) {
            // Still need to copy static cluster lights into Merged* since ClusterLightCuller bound Merged*!
            VFXParticleLightCB mergeOnly{};
            mergeOnly.ConfigU32 = { 0u, 0u, gpuLightBudget, mergedCap };
            m_MergeSliceOffsetBytes = 0u;
            m_ScratchCBSlices.push_back(mergeOnly);
        } else {
            VFXParticleLightCB mergeCB{};
            mergeCB.ConfigU32 = { 0u, 0u, gpuLightBudget, mergedCap };
            m_MergeSliceOffsetBytes = static_cast<uint32_t>(m_ScratchCBSlices.size() * sizeof(VFXParticleLightCB));
            m_ScratchCBSlices.push_back(mergeCB);
        }

        m_UploadHeaderBuffer = upHdr;
        m_UploadLightsBuffer = upLights;
        m_MergedHeaderBuffer = mgHdr;
        m_MergedLightsBuffer = mgLights;
        m_StaticLightCount = staticCount;
        m_MergedLightCapacity = mergedCap;

        m_Device->PollCompletedSubmissions();
        uint32_t chosenSlot = m_ActiveSlot;
        bool foundIdle = false;
        for (uint32_t off = 0u; off < kNumSlots; ++off) {
            const uint32_t idx = (m_ActiveSlot + off) % kNumSlots;
            const auto& sl = m_Slots[idx];
            if ((!sl.LastUsedToken || m_Device->IsCompleted(sl.LastUsedToken)) &&
                (!sl.DescriptorPool.IsValid() || !sl.DescriptorPool.IsInUse())) {
                chosenSlot = idx;
                foundIdle = true;
                break;
            }
        }
        if (!foundIdle) {
            chosenSlot = (m_ActiveSlot + 1u) % kNumSlots;
            if (m_Slots[chosenSlot].LastUsedToken) {
                m_Device->WaitForCompletion(m_Slots[chosenSlot].LastUsedToken);
            }
        }
        m_ActiveSlot = chosenSlot;

        auto& slot = m_Slots[m_ActiveSlot];
        if (!EnsureSlotCapacity(
                slot,
                static_cast<uint32_t>(m_ScratchCBSlices.size()),
                static_cast<uint32_t>(std::max<size_t>(1u, m_Steps.size())))) {
            ClearPendingWork();
            return false;
        }
        if (!slot.ParamsCBVBuffer.UpdateData(
                m_ScratchCBSlices.data(),
                m_ScratchCBSlices.size() * sizeof(VFXParticleLightCB), 0u)) {
            ClearPendingWork();
            return false;
        }
        if (!slot.DescriptorPool.UpdateBufferRange(slot.UavSet, 0u, 0u, {
                m_MergedHeaderBuffer->GetUAV(),
                m_MergedLightsBuffer->GetUAV(),
                slot.StagingLightsBuffer.GetUAV(),
                slot.StagingCountBuffer.GetUAV() })) {
            ClearPendingWork();
            return false;
        }
        for (size_t i = 0u; i < m_Steps.size(); ++i) {
            if (!slot.DescriptorPool.UpdateBufferRange(slot.EmitterSrvSets[i], 0u, 0u, {
                    m_Steps[i].RenderParticlesBuffer->GetSRV(),
                    m_Steps[i].AliveIndicesBuffer->GetSRV(),
                    m_Steps[i].CountersBuffer->GetSRV() })) {
                ClearPendingWork();
                return false;
            }
        }
        return true;
    }

    RenderPassResult VFXParticleLightPass::Configure(const RenderPassContext& context) {
        if (!m_Initialized) {
            return RenderPassResult::Failed("VFXParticleLight: uninitialized");
        }
        if (!m_PendingInputs.Enabled || !m_MergedHeaderBuffer || !m_MergedLightsBuffer) {
            return { RenderPassStatus::Disabled, "VFXParticleLight: disabled" };
        }
        if (!context.Capabilities.Compute) {
            return RenderPassResult::Failed("VFXParticleLight: compute capability unavailable");
        }
        return {};
    }

    void VFXParticleLightPass::Declare(RenderGraph& graph) {
        if (!m_PendingInputs.Enabled || !m_UploadHeaderBuffer || !m_UploadLightsBuffer ||
            !m_MergedHeaderBuffer || !m_MergedLightsBuffer) {
            return;
        }

        graph.AddPass(kCopyPassName, RenderGraph::PassQueue::AsyncCompute, {});
        (void)graph.DeclareBuffer(kCopyPassName, m_UploadHeaderBuffer->AcquireLease(), RHIAccess::CopySource, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(kCopyPassName, m_UploadLightsBuffer->AcquireLease(), RHIAccess::CopySource, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(kCopyPassName, m_MergedHeaderBuffer->AcquireLease(), RHIAccess::CopyDest, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(kCopyPassName, m_MergedLightsBuffer->AcquireLease(), RHIAccess::CopyDest, RenderGraph::Access::Write, false);

        if (m_Steps.empty()) {
            return;
        }

        const auto& slot = m_Slots[m_ActiveSlot];
        graph.AddPass(kMergePassName, RenderGraph::PassQueue::AsyncCompute, {}, { kCopyPassName });
        (void)graph.DeclareBuffer(kMergePassName, slot.ParamsCBVBuffer.AcquireLease(), RHIAccess::ConstantBuffer, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(kMergePassName, m_MergedHeaderBuffer->AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, true);
        (void)graph.DeclareBuffer(kMergePassName, m_MergedLightsBuffer->AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, true);
        (void)graph.DeclareBuffer(kMergePassName, slot.StagingLightsBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(kMergePassName, slot.StagingCountBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
        (void)graph.DeclareBuffer(kMergePassName, m_DummyParticlesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(kMergePassName, m_DummyAliveIndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        (void)graph.DeclareBuffer(kMergePassName, m_DummyCountersBuffer.AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        for (const auto& step : m_Steps) {
            (void)graph.DeclareBuffer(kMergePassName, step.RenderParticlesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
            (void)graph.DeclareBuffer(kMergePassName, step.AliveIndicesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
            (void)graph.DeclareBuffer(kMergePassName, step.CountersBuffer->AcquireLease(), RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        }
    }

    RenderPassResult VFXParticleLightPass::Prepare(const RenderPassContext& context) {
        m_Recorder.Reset(&context);
        return {};
    }

    RenderPassResult VFXParticleLightPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !m_PendingInputs.Enabled || !m_UploadHeaderBuffer || !m_MergedHeaderBuffer) {
            return RenderPassResult::Failed("VFXParticleLight: missing frame inputs");
        }
        m_Recorder.SetContext(&context);

        if (!m_Recorder.BeginPass(kCopyPassName)) {
            return RenderPassResult::Failed("VFXParticleLightCopy: BeginPass failed");
        }
        auto& copyCmd = m_Recorder.Commands();
        const uint64_t copyLightsBytes =
            static_cast<uint64_t>(std::max(1u, m_StaticLightCount)) * sizeof(ClusteredLightRecord);
        copyCmd.CopyBuffer(
            *m_MergedHeaderBuffer->GetNative(), 0ull,
            *m_UploadHeaderBuffer->GetNative(), 0ull,
            sizeof(ClusterLightHeader));
        copyCmd.CopyBuffer(
            *m_MergedLightsBuffer->GetNative(), 0ull,
            *m_UploadLightsBuffer->GetNative(), 0ull,
            copyLightsBytes);

        if (m_Steps.empty()) {
            return copyCmd.IsRecording()
                ? RenderPassResult{}
                : RenderPassResult::Failed("VFXParticleLightCopy: command recording error");
        }

        if (!m_Recorder.BeginPass(kMergePassName)) {
            return RenderPassResult::Failed("VFXParticleLightMerge: BeginPass failed");
        }

        auto& cmd = m_Recorder.Commands();
        auto& slot = m_Slots[m_ActiveSlot];
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_ComputeLayout);
        slot.DescriptorPool.Bind(cmd.GetNative());
        if (!m_Recorder.BindDescriptor(1u, slot.UavSet, nri::BindPoint::COMPUTE) ||
            !m_Recorder.BindDescriptor(0u, slot.DummySrvSet, nri::BindPoint::COMPUTE)) {
            return RenderPassResult::Failed("VFXParticleLightMerge: initial descriptor bind failed");
        }

        RHIBarrierGroup uavBarrier;
        uavBarrier.AddGlobal({
            RHIAccess::ShaderResourceStorage,
            RHIAccess::ShaderResourceStorage,
            RHIPipelineStage::ComputeShader,
            RHIPipelineStage::ComputeShader
        });

        // 1. Clear staging counter
        cmd.SetPipeline(m_ClearStagingPipeline);
        cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), m_MergeSliceOffsetBytes);
        cmd.Dispatch(1u, 1u, 1u);
        cmd.PipelineBarrier(uavBarrier);

        // 2. Extract particle lights per GPU emitter (capped at <= 16/emitter, <= 64/frame)
        cmd.SetPipeline(m_ExtractLightsPipeline);
        for (size_t i = 0u; i < m_Steps.size(); ++i) {
            cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), m_Steps[i].CBSlicesOffsetBytes);
            if (!m_Recorder.BindDescriptor(0u, slot.EmitterSrvSets[i], nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("VFXParticleLightMerge: emitter SRV bind failed");
            }
            cmd.Dispatch(1u, 1u, 1u);
        }
        cmd.PipelineBarrier(uavBarrier);

        // 3. Transform WS -> VS and tail-append into MergedLights + increment LightAndMode.x
        cmd.SetPipeline(m_MergeLightsPipeline);
        cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), m_MergeSliceOffsetBytes);
        if (!m_Recorder.BindDescriptor(0u, slot.DummySrvSet, nri::BindPoint::COMPUTE)) {
            return RenderPassResult::Failed("VFXParticleLightMerge: dummy SRV bind failed");
        }
        cmd.Dispatch(1u, 1u, 1u);

        if (m_PendingInputs.DispatchCount) {
            *m_PendingInputs.DispatchCount += 2u + static_cast<uint32_t>(m_Steps.size());
        }
        return cmd.IsRecording()
            ? RenderPassResult{}
            : RenderPassResult::Failed("VFXParticleLightMerge: command recording error");
    }

    void VFXParticleLightPass::Finalize(const RenderPassContext&, const RenderPassResult&) {
        m_Recorder.Reset();
        m_PendingInputs = {};
    }

    void VFXParticleLightPass::StampCompletion(const RHICompletionToken& token) {
        if (!m_Initialized || m_Slots.empty() || !token) return;
        m_Slots[m_ActiveSlot].LastUsedToken = token;
    }

} // namespace Kite::Passes
