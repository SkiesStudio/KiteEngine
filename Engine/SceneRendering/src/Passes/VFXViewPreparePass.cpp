#include "VFXViewPreparePass.hpp"
#include <Axle/Log.hpp>
#include <Axle/RenderWorld.hpp>
#include <Axle/RHI/RHIBarrier.hpp>
#include <Axle/RHI/RHIMesh.hpp>
#include <algorithm>
#include <cstring>

namespace Axle::Passes {
    using namespace Axle::RHI;

    namespace {
        constexpr uint32_t kFrameSlotCount = 3u;
        constexpr uint32_t kCullThreadGroupSize = 256u;
        constexpr uint32_t kLocalSortBlockSize = 512u;
        constexpr uint32_t kMaxViewSortCapacity = 131072u; // 128K M20-C2.2 requirement

        struct alignas(16) VFXViewPrepareParamsCB {
            glm::mat4 LocalToWorld{1.0f};
            glm::vec4 CameraPosAndFlags{0.0f};
            glm::vec4 FrustumPlanes[6]{};
            glm::uvec4 SortParams{512u, 6u, 0u, 0u};
            glm::uvec4 Reserved[4]{};
        };
        static_assert(sizeof(VFXViewPrepareParamsCB) == 256, "VFXViewPrepareParamsCB must be 256 bytes");

        uint32_t NextPow2(uint32_t v, uint32_t minCap) {
            uint32_t cap = std::max(minCap, 1u);
            while (cap < v && cap < (1u << 28)) {
                cap *= 2u;
            }
            return std::max(cap, v);
        }
    } // namespace

    bool VFXViewPreparePass::Init(RHIDevice& device) {
        Shutdown();
        m_Device = &device;
        m_DeviceEpoch = device.GetEpoch();

        if (!CompileComputePipelines(device) || !CreateFrameResources()) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void VFXViewPreparePass::Shutdown() {
        for (auto& [key, vp] : m_ViewPools) {
            DestroyViewPool(vp);
        }
        m_ViewPools.clear();
        m_PreparedSteps.clear();

        for (auto& slot : m_Slots) {
            slot.DescriptorPool.Shutdown();
            slot.ParamsCBVBuffer.Shutdown();
            slot.UavSets.clear();
            slot.SrvSets.clear();
            slot.ParamsSliceCapacity = 0u;
            slot.SetPairCapacity = 0u;
        }
        m_Slots.clear();

        m_ResetCountersPipeline = nullptr;
        m_ViewCullAndKeyPipeline = nullptr;
        m_BitonicLocalPipeline = nullptr;
        m_BitonicGlobalStepPipeline = nullptr;
        m_BitonicLocalMergePipeline = nullptr;
        m_EmitIndirectPipeline = nullptr;
        m_PipelineLayout.Shutdown();

        m_ResetCountersCS = {};
        m_ViewCullAndKeyCS = {};
        m_BitonicLocalCS = {};
        m_BitonicGlobalStepCS = {};
        m_BitonicLocalMergeCS = {};
        m_EmitIndirectCS = {};

        m_PendingInputs = {};
        m_Initialized = false;
        m_DeviceEpoch = 0ull;
        m_Device = nullptr;
    }

    bool VFXViewPreparePass::CompileComputePipelines(RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("VFXViewPrepareCS.hlsl", shaderPath, shaderSource, "VFXViewPreparePass")) {
            return false;
        }

        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "ResetViewCountersCS", RHIShaderStage::Compute, m_ResetCountersCS, "VFXViewPrepare ResetViewCountersCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "ViewCullAndKeyCS", RHIShaderStage::Compute, m_ViewCullAndKeyCS, "VFXViewPrepare ViewCullAndKeyCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "BitonicSortLocalCS", RHIShaderStage::Compute, m_BitonicLocalCS, "VFXViewPrepare BitonicSortLocalCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "BitonicSortGlobalStepCS", RHIShaderStage::Compute, m_BitonicGlobalStepCS, "VFXViewPrepare BitonicSortGlobalStepCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "BitonicSortLocalMergeCS", RHIShaderStage::Compute, m_BitonicLocalMergeCS, "VFXViewPrepare BitonicSortLocalMergeCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "EmitSortedIndirectCS", RHIShaderStage::Compute, m_EmitIndirectCS, "VFXViewPrepare EmitSortedIndirectCS")) {
            return false;
        }

        nri::RootDescriptorDesc rootCBV{};
        rootCBV.registerIndex = 0u;
        rootCBV.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootCBV.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc uavRange{};
        uavRange.baseRegisterIndex = 0u;
        uavRange.descriptorNum = 4u;
        uavRange.descriptorType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
        uavRange.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc srvRange{};
        srvRange.baseRegisterIndex = 0u;
        srvRange.descriptorNum = 3u;
        srvRange.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        srvRange.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorSetDesc sets[2]{};
        sets[0].registerSpace = 1u;
        sets[0].ranges = &uavRange;
        sets[0].rangeNum = 1u;
        sets[1].registerSpace = 2u;
        sets[1].ranges = &srvRange;
        sets[1].rangeNum = 1u;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0u;
        layoutDesc.rootDescriptors = &rootCBV;
        layoutDesc.rootDescriptorNum = 1u;
        layoutDesc.descriptorSets = sets;
        layoutDesc.descriptorSetNum = 2u;
        layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
        if (!m_PipelineLayout.Init(layoutDesc)) {
            return false;
        }

        auto& cache = RHIPipelineCache::Get();
        auto makeComp = [&](const RHIShaderBytecode& cs) -> nri::Pipeline* {
            RHIComputePipelineDesc desc{};
            desc.Layout = &m_PipelineLayout;
            desc.ComputeShader = cs;
            return cache.GetOrCreateComputePipeline(desc);
        };

        m_ResetCountersPipeline = makeComp(m_ResetCountersCS);
        m_ViewCullAndKeyPipeline = makeComp(m_ViewCullAndKeyCS);
        m_BitonicLocalPipeline = makeComp(m_BitonicLocalCS);
        m_BitonicGlobalStepPipeline = makeComp(m_BitonicGlobalStepCS);
        m_BitonicLocalMergePipeline = makeComp(m_BitonicLocalMergeCS);
        m_EmitIndirectPipeline = makeComp(m_EmitIndirectCS);

        return m_ResetCountersPipeline && m_ViewCullAndKeyPipeline && m_BitonicLocalPipeline &&
               m_BitonicGlobalStepPipeline && m_BitonicLocalMergePipeline && m_EmitIndirectPipeline;
    }

    bool VFXViewPreparePass::CreateFrameResources() {
        m_Slots.resize(kFrameSlotCount);
        for (uint32_t i = 0u; i < kFrameSlotCount; ++i) {
            if (!EnsureSlotParamsCapacity(m_Slots[i], 64u) ||
                !EnsureSlotDescriptorSets(m_Slots[i], 16u)) {
                return false;
            }
        }
        return true;
    }

    bool VFXViewPreparePass::EnsureSlotParamsCapacity(FrameSlot& slot, uint32_t sliceCount) {
        if (sliceCount <= slot.ParamsSliceCapacity && slot.ParamsCBVBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(sliceCount, 64u);
        slot.ParamsCBVBuffer.Shutdown();
        if (!slot.ParamsCBVBuffer.Init(RHIBufferDesc::DynamicConstantPool(
                newCap, sizeof(VFXViewPrepareParamsCB), RHIMemoryLocation::HostUpload, "VFXView_ParamsCBV"))) {
            slot.ParamsSliceCapacity = 0u;
            return false;
        }
        slot.ParamsSliceCapacity = newCap;
        return true;
    }

    bool VFXViewPreparePass::EnsureSlotDescriptorSets(FrameSlot& slot, uint32_t emitterCount) {
        if (emitterCount <= slot.SetPairCapacity && slot.DescriptorPool.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(emitterCount, 16u);
        slot.DescriptorPool.Shutdown();
        slot.UavSets.clear();
        slot.SrvSets.clear();
        slot.SetPairCapacity = 0u;

        RHIDescriptorPoolDesc poolDesc{};
        poolDesc.MaxDescriptorSets = newCap * 2u + 4u;
        poolDesc.MaxStorageStructuredBuffers = newCap * 4u;
        poolDesc.MaxStructuredBuffers = newCap * 3u;
        poolDesc.DebugName = "VFXViewPrepareDescriptorPool";
        if (!slot.DescriptorPool.Init(poolDesc)) {
            return false;
        }

        for (uint32_t i = 0u; i < newCap; ++i) {
            nri::DescriptorSet* uavSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0u);
            nri::DescriptorSet* srvSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 1u);
            if (!uavSet || !srvSet) {
                slot.DescriptorPool.Shutdown();
                slot.UavSets.clear();
                slot.SrvSets.clear();
                return false;
            }
            slot.UavSets.push_back(uavSet);
            slot.SrvSets.push_back(srvSet);
        }
        slot.SetPairCapacity = newCap;
        return true;
    }

    VFXViewPreparePass::ViewPoolResources* VFXViewPreparePass::AcquireOrResizeViewPool(
        const ViewPoolKey& key, uint32_t sortCapacity) {
        const auto it = m_ViewPools.find(key);
        if (it != m_ViewPools.end()) {
            if (it->second.SortCapacity == sortCapacity) {
                it->second.LastTouchedFrame = m_FrameCounter;
                return &it->second;
            }
            DestroyViewPool(it->second);
            m_ViewPools.erase(it);
        }

        ViewPoolResources vp;
        vp.Key = key;
        vp.SortCapacity = sortCapacity;
        vp.LastTouchedFrame = m_FrameCounter;

        const std::string tag = std::to_string(key.ViewKey) + "_" + std::to_string(key.PoolKey);
        if (!vp.SortBuffer.Init(RHIBufferDesc::Structured(
                sortCapacity, sizeof(glm::uvec2), true, RHIMemoryLocation::Device, "VFXView_Sort_" + tag)) ||
            !vp.ViewCountersBuffer.Init(RHIBufferDesc::Structured(
                4u, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXView_Cnt_" + tag)) ||
            !vp.SortedIndicesBuffer.Init(RHIBufferDesc::Structured(
                sortCapacity, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXView_SortedIdx_" + tag))) {
            DestroyViewPool(vp);
            return nullptr;
        }

        RHIBufferDesc argDesc = RHIBufferDesc::Structured(
            1u, sizeof(nri::DrawIndexedDesc), true, RHIMemoryLocation::Device, "VFXView_IndirectArgs_" + tag);
        argDesc.Usage = argDesc.Usage | RHIBufferUsage::Argument;
        if (!vp.ViewIndirectArgsBuffer.Init(argDesc)) {
            DestroyViewPool(vp);
            return nullptr;
        }

        auto [inserted, ok] = m_ViewPools.emplace(key, std::move(vp));
        return ok ? &inserted->second : nullptr;
    }

    void VFXViewPreparePass::DestroyViewPool(ViewPoolResources& vp) {
        vp.SortBuffer.Shutdown();
        vp.ViewCountersBuffer.Shutdown();
        vp.SortedIndicesBuffer.Shutdown();
        vp.ViewIndirectArgsBuffer.Shutdown();
    }

    bool VFXViewPreparePass::PrepareView(const RenderWorld& world,
                                         const PerspectiveCamera& camera,
                                         uint64_t viewKey,
                                         const VFXSimulationPass& simPass) {
        m_PreparedSteps.clear();
        if (!m_Initialized || !m_Device) return false;
        if (m_DeviceEpoch != m_Device->GetEpoch()) return false;

        ++m_FrameCounter;
        uint32_t sortedEmitterCount = 0u;
        for (const auto& step : world.VFX.GpuEmitters) {
            if (step.RequiresViewSort) ++sortedEmitterCount;
        }
        if (sortedEmitterCount == 0u) {
            return true;
        }

        bool foundFree = false;
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            const size_t candidate = (m_ActiveSlot + 1u + i) % m_Slots.size();
            if (!m_Slots[candidate].LastUsedToken || m_Device->IsCompleted(m_Slots[candidate].LastUsedToken)) {
                m_ActiveSlot = static_cast<uint32_t>(candidate);
                foundFree = true;
                break;
            }
        }
        if (!foundFree && !m_Slots.empty()) {
            m_ActiveSlot = (m_ActiveSlot + 1u) % static_cast<uint32_t>(m_Slots.size());
        }
        auto& slot = m_Slots[m_ActiveSlot];
        if (slot.LastUsedToken && !m_Device->IsCompleted(slot.LastUsedToken)) {
            m_Device->WaitForCompletion(slot.LastUsedToken);
        }

        if (!EnsureSlotDescriptorSets(slot, sortedEmitterCount)) {
            return false;
        }

        const VFXFrustumPlanes frustum = VFXFrustumPlanes::FromViewProjection(camera.GetViewProjectionMatrixZO(), true);
        const glm::vec3 camPos = camera.GetPosition();

        std::vector<VFXViewPrepareParamsCB> cbSlices;
        cbSlices.reserve(static_cast<size_t>(sortedEmitterCount) * 48u);

        uint32_t setCursor = 0u;
        for (const auto& step : world.VFX.GpuEmitters) {
            if (!step.RequiresViewSort) continue;
            const VFXGpuPoolRenderView simView = simPass.GetEmitterRenderView(step.PersistentPoolKey);
            if (!simView.RenderParticlesBuffer || !simView.RenderParticlesBuffer->IsValid() ||
                !simView.AliveIndicesBuffer || !simView.AliveIndicesBuffer->IsValid() ||
                !simView.CountersBuffer || !simView.CountersBuffer->IsValid()) {
                continue;
            }

            const uint32_t clampedCap = std::min(step.PoolCapacity, kMaxViewSortCapacity);
            const uint32_t sortCap = std::min(NextPow2(clampedCap, kLocalSortBlockSize), kMaxViewSortCapacity);
            const ViewPoolKey vpKey{viewKey, step.PersistentPoolKey};
            ViewPoolResources* vp = AcquireOrResizeViewPool(vpKey, sortCap);
            if (!vp) return false;

            vp->SimRenderParticlesBuffer = simView.RenderParticlesBuffer;
            vp->SimAliveIndicesBuffer = simView.AliveIndicesBuffer;
            vp->SimCountersBuffer = simView.CountersBuffer;

            if (!slot.DescriptorPool.UpdateBufferRange(slot.UavSets[setCursor], 0u, 0u, {
                    vp->SortBuffer.GetUAV(),
                    vp->ViewCountersBuffer.GetUAV(),
                    vp->SortedIndicesBuffer.GetUAV(),
                    vp->ViewIndirectArgsBuffer.GetUAV()
                }) ||
                !slot.DescriptorPool.UpdateBufferRange(slot.SrvSets[setCursor], 0u, 0u, {
                    simView.RenderParticlesBuffer->GetSRV(),
                    simView.AliveIndicesBuffer->GetSRV(),
                    simView.CountersBuffer->GetSRV()
                })) {
                return false;
            }

            uint32_t drawIndexCount = 6u;
            if (step.BatchIndex < world.VFX.Batches.size()) {
                const auto& batch = world.VFX.Batches[step.BatchIndex];
                if (batch.GeometryMode == VFXGeometryMode::Mesh && batch.MeshView && batch.MeshView->IsValid()) {
                    drawIndexCount = batch.MeshView->GetIndexCount();
                }
            }

            uint32_t viewFlags = 0u;
            if (step.Params.FlagsAndBridge.x != 0u) viewFlags |= 1u; // SimSpace Local
            viewFlags |= 2u; // Frustum culling enabled per-view

            float flagsBits = 0.0f;
            std::memcpy(&flagsBits, &viewFlags, sizeof(uint32_t));

            const uint32_t baseSliceIndex = static_cast<uint32_t>(cbSlices.size());
            VFXViewPrepareParamsCB baseCB{};
            baseCB.LocalToWorld = step.Params.LocalToWorld;
            baseCB.CameraPosAndFlags = glm::vec4(camPos, flagsBits);
            for (int pi = 0; pi < 6; ++pi) {
                baseCB.FrustumPlanes[pi] = frustum.Planes[pi];
            }
            baseCB.SortParams = glm::uvec4(sortCap, drawIndexCount, 0u, 0u);
            cbSlices.push_back(baseCB);

            for (uint32_t k = 1024u; k <= sortCap; k <<= 1u) {
                for (uint32_t j = k >> 1u; j >= 512u; j >>= 1u) {
                    VFXViewPrepareParamsCB stepCB = baseCB;
                    stepCB.SortParams = glm::uvec4(sortCap, drawIndexCount, k, j);
                    cbSlices.push_back(stepCB);
                }
                VFXViewPrepareParamsCB mergeCB = baseCB;
                mergeCB.SortParams = glm::uvec4(sortCap, drawIndexCount, k, 256u);
                cbSlices.push_back(mergeCB);
            }

            PreparedViewStep pStep{};
            pStep.Key = vpKey;
            pStep.SortCapacity = sortCap;
            pStep.DrawIndexCount = drawIndexCount;
            pStep.BaseCBSliceOffsetBytes = baseSliceIndex * static_cast<uint32_t>(sizeof(VFXViewPrepareParamsCB));
            pStep.TotalCBSlices = static_cast<uint32_t>(cbSlices.size()) - baseSliceIndex;
            pStep.SimRenderParticlesBuffer = simView.RenderParticlesBuffer;
            pStep.SimAliveIndicesBuffer = simView.AliveIndicesBuffer;
            pStep.SimCountersBuffer = simView.CountersBuffer;
            m_PreparedSteps.push_back(pStep);

            ++setCursor;
        }

        if (!cbSlices.empty()) {
            if (!EnsureSlotParamsCapacity(slot, static_cast<uint32_t>(cbSlices.size()))) {
                return false;
            }
            if (!slot.ParamsCBVBuffer.UpdateData(
                    cbSlices.data(), cbSlices.size() * sizeof(VFXViewPrepareParamsCB))) {
                return false;
            }
        }

        // Reclaim stale per-view buffers untouched for > 240 frames
        for (auto it = m_ViewPools.begin(); it != m_ViewPools.end();) {
            if (it->second.LastTouchedFrame + 240ull < m_FrameCounter) {
                DestroyViewPool(it->second);
                it = m_ViewPools.erase(it);
            } else {
                ++it;
            }
        }

        return true;
    }

    void VFXViewPreparePass::StampCompletion(const RHICompletionToken& token) {
        if (!m_Slots.empty() && m_ActiveSlot < m_Slots.size()) {
            m_Slots[m_ActiveSlot].LastUsedToken = token;
        }
    }

    VFXGpuPoolRenderView VFXViewPreparePass::GetViewEmitterRenderView(uint64_t viewKey, uint64_t poolKey) const {
        VFXGpuPoolRenderView out{};
        const auto it = m_ViewPools.find(ViewPoolKey{viewKey, poolKey});
        if (it == m_ViewPools.end()) {
            return out;
        }
        out.RenderParticlesBuffer = it->second.SimRenderParticlesBuffer;
        out.AliveIndicesBuffer = &it->second.SortedIndicesBuffer;
        out.IndirectArgsBuffer = &it->second.ViewIndirectArgsBuffer;
        out.CountersBuffer = &it->second.ViewCountersBuffer;
        out.PoolCapacity = it->second.SortCapacity;
        return out;
    }

    RenderPassResult VFXViewPreparePass::Configure(const RenderPassContext& context) {
        if (!m_Initialized || !m_Device) {
            return RenderPassResult::Failed("VFXViewPrepare: uninitialized");
        }
        if (!m_PendingInputs.Enabled || m_PreparedSteps.empty()) {
            return {RenderPassStatus::Disabled, "VFXViewPrepare: no sorted GPU emitters"};
        }
        if (!context.Capabilities.Compute) {
            return RenderPassResult::Failed("VFXViewPrepare: compute queue capability required");
        }
        return {};
    }

    void VFXViewPreparePass::Declare(RenderGraph& graph) {
        if (!m_PendingInputs.Enabled || m_PreparedSteps.empty()) return;

        graph.AddPass(GetName(), {});
        const auto& slot = m_Slots[m_ActiveSlot];
        (void)graph.DeclareRead(GetName(), slot.ParamsCBVBuffer.GetCBV());

        for (const auto& step : m_PreparedSteps) {
            const auto it = m_ViewPools.find(step.Key);
            if (it == m_ViewPools.end()) continue;
            auto& vp = it->second;

            (void)graph.DeclareBuffer(GetName(), vp.SortBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), vp.ViewCountersBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), vp.SortedIndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), vp.ViewIndirectArgsBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);

            if (step.SimRenderParticlesBuffer) {
                (void)graph.DeclareBuffer(GetName(), step.SimRenderParticlesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead);
            }
            if (step.SimAliveIndicesBuffer) {
                (void)graph.DeclareBuffer(GetName(), step.SimAliveIndicesBuffer->AcquireLease(), RHIAccess::ShaderResourceRead);
            }
            if (step.SimCountersBuffer) {
                (void)graph.DeclareBuffer(GetName(), step.SimCountersBuffer->AcquireLease(), RHIAccess::ShaderResourceRead);
            }
        }
    }

    RenderPassResult VFXViewPreparePass::Prepare(const RenderPassContext& context) {
        (void)context;
        return {};
    }

    void VFXViewPreparePass::DispatchGlobalComputeBarrier(RHICommandBuffer& commands) const {
        RHIBarrierGroup barrier;
        barrier.AddGlobal(
            RHIAccess::ShaderResourceStorage,
            RHIAccess::ShaderResourceStorage,
            RHIPipelineStage::ComputeShader,
            RHIPipelineStage::ComputeShader);
        commands.PipelineBarrier(barrier);
    }

    RenderPassResult VFXViewPreparePass::Record(const RenderPassContext& context) {
        if (!context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("VFXViewPrepare: invalid command buffer");
        }
        m_Recorder.Reset(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VFXViewPrepare: BeginPass failed");
        }

        auto& cmd = *context.Commands;
        auto& slot = m_Slots[m_ActiveSlot];
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
        slot.DescriptorPool.Bind(cmd.GetNative());

        constexpr uint32_t kCbStride = static_cast<uint32_t>(sizeof(VFXViewPrepareParamsCB));
        for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
            const auto& step = m_PreparedSteps[i];
            if (i >= slot.UavSets.size() || i >= slot.SrvSets.size()) {
                return RenderPassResult::Failed("VFXViewPrepare: missing descriptor sets");
            }
            if (!m_Recorder.BindDescriptor(0u, slot.UavSets[i], nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(1u, slot.SrvSets[i], nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("VFXViewPrepare: failed to bind descriptor sets");
            }

            uint32_t sliceOffset = step.BaseCBSliceOffsetBytes;
            cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), sliceOffset, nri::BindPoint::COMPUTE);

            const uint32_t cullGroups = (step.SortCapacity + kCullThreadGroupSize - 1u) / kCullThreadGroupSize;
            const uint32_t blockGroups = step.SortCapacity / kLocalSortBlockSize;
            const uint32_t globalStepGroups = (step.SortCapacity / 2u + kCullThreadGroupSize - 1u) / kCullThreadGroupSize;

            cmd.SetPipeline(m_ResetCountersPipeline);
            cmd.Dispatch(1u, 1u, 1u);
            if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
            DispatchGlobalComputeBarrier(cmd);

            cmd.SetPipeline(m_ViewCullAndKeyPipeline);
            cmd.Dispatch(cullGroups, 1u, 1u);
            if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
            DispatchGlobalComputeBarrier(cmd);

            cmd.SetPipeline(m_BitonicLocalPipeline);
            cmd.Dispatch(blockGroups, 1u, 1u);
            if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
            DispatchGlobalComputeBarrier(cmd);

            uint32_t sliceCursor = 1u;
            for (uint32_t k = 1024u; k <= step.SortCapacity; k <<= 1u) {
                for (uint32_t j = k >> 1u; j >= 512u; j >>= 1u) {
                    const uint32_t curOffset = sliceOffset + sliceCursor * kCbStride;
                    cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), curOffset, nri::BindPoint::COMPUTE);
                    cmd.SetPipeline(m_BitonicGlobalStepPipeline);
                    cmd.Dispatch(globalStepGroups, 1u, 1u);
                    if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                    DispatchGlobalComputeBarrier(cmd);
                    ++sliceCursor;
                }
                const uint32_t mergeOffset = sliceOffset + sliceCursor * kCbStride;
                cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), mergeOffset, nri::BindPoint::COMPUTE);
                cmd.SetPipeline(m_BitonicLocalMergePipeline);
                cmd.Dispatch(blockGroups, 1u, 1u);
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                DispatchGlobalComputeBarrier(cmd);
                ++sliceCursor;
            }

            cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), sliceOffset, nri::BindPoint::COMPUTE);
            cmd.SetPipeline(m_EmitIndirectPipeline);
            cmd.Dispatch(cullGroups, 1u, 1u);
            if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
        }

        if (!cmd.IsRecording()) {
            return RenderPassResult::Failed("VFXViewPrepare: command recording failed");
        }

        return {};
    }

    void VFXViewPreparePass::Finalize(const RenderPassContext& context, const RenderPassResult& result) {
        (void)context;
        (void)result;
        m_Recorder.Reset();
    }

    bool VFXViewPreparePass::ReadbackViewSortDiagnosticsForTest(uint64_t viewKey,
                                                                uint64_t poolKey,
                                                                VFXGpuViewSortReadback& out) const {
        out = {};
        if (!m_Initialized || !m_Device) return false;
        const auto it = m_ViewPools.find(ViewPoolKey{viewKey, poolKey});
        if (it == m_ViewPools.end()) return false;
        const ViewPoolResources& vp = it->second;

        m_Device->WaitIdle();

        const uint64_t sortBytes = vp.SortBuffer.GetSize();
        const uint64_t idxBytes = vp.SortedIndicesBuffer.GetSize();

        auto makeRB = [](uint64_t bytes, const char* name, RHIBuffer& buf) -> bool {
            RHIBufferDesc d{};
            d.Size = bytes;
            d.Usage = RHIBufferUsage::None;
            d.MemoryLocation = RHIMemoryLocation::HostReadback;
            d.DebugName = name;
            return buf.Init(d);
        };

        RHIBuffer rbSort, rbCnt, rbIdx, rbArgs;
        if (!makeRB(sortBytes, "VFXViewRB_Sort", rbSort) ||
            !makeRB(16u, "VFXViewRB_Cnt", rbCnt) ||
            !makeRB(idxBytes, "VFXViewRB_Idx", rbIdx) ||
            !makeRB(sizeof(nri::DrawIndexedDesc), "VFXViewRB_Args", rbArgs)) {
            return false;
        }

        RHICommandBuffer cmd;
        if (!cmd.Init() || !cmd.Reset() || !cmd.Begin()) return false;
        cmd.CopyBuffer(*rbSort.GetNative(), 0u, *vp.SortBuffer.GetNative(), 0u, sortBytes);
        cmd.CopyBuffer(*rbCnt.GetNative(), 0u, *vp.ViewCountersBuffer.GetNative(), 0u, 16u);
        cmd.CopyBuffer(*rbIdx.GetNative(), 0u, *vp.SortedIndicesBuffer.GetNative(), 0u, idxBytes);
        cmd.CopyBuffer(*rbArgs.GetNative(), 0u, *vp.ViewIndirectArgsBuffer.GetNative(), 0u, sizeof(nri::DrawIndexedDesc));
        if (!cmd.End() || !cmd.Submit()) return false;
        m_Device->WaitIdle();

        uint32_t cntWords[4]{};
        if (const void* p = rbCnt.Map()) {
            std::memcpy(cntWords, p, sizeof(cntWords));
            rbCnt.Unmap();
        }
        nri::DrawIndexedDesc args{};
        if (const void* p = rbArgs.Map()) {
            std::memcpy(&args, p, sizeof(args));
            rbArgs.Unmap();
        }
        out.SortCapacity = vp.SortCapacity;
        out.VisibleCount = cntWords[0];
        out.IndirectInstanceNum = args.instanceNum;
        out.SortKeys.resize(vp.SortCapacity, 0xFFFFFFFFu);
        if (const void* p = rbSort.Map()) {
            const auto* entries = static_cast<const glm::uvec2*>(p);
            for (uint32_t i = 0u; i < vp.SortCapacity; ++i) {
                out.SortKeys[i] = entries[i].x;
            }
            rbSort.Unmap();
        }
        out.SortedIndices.resize(vp.SortCapacity, 0u);
        if (const void* p = rbIdx.Map()) {
            std::memcpy(out.SortedIndices.data(), p, idxBytes);
            rbIdx.Unmap();
        }
        out.Valid = true;
        return true;
    }

} // namespace Axle::Passes
