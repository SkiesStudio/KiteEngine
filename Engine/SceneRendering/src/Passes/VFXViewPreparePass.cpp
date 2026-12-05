#include "VFXViewPreparePass.hpp"
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <algorithm>
#include <cstring>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        constexpr uint32_t kFrameSlotCount = 3u;
        constexpr uint32_t kCullThreadGroupSize = 256u;
        constexpr uint32_t kRadixBlockSize = 256u;
        constexpr uint32_t kRadixBucketCount = 256u;
        constexpr uint32_t kRadixPassCount = 4u;
        constexpr uint32_t kMinViewSortCapacity = 512u;
        constexpr uint32_t kMaxViewSortCapacity = 131072u; // 128K M20-C2.2 / M29E-C1.1 requirement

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
        m_ScratchCBSlices.clear();

        for (auto& slot : m_Slots) {
            slot.DescriptorPool.Shutdown();
            slot.ParamsCBVBuffer.Shutdown();
            slot.WriteArgsUavSets.clear();
            slot.WriteArgsSrvSets.clear();
            slot.IndirectUavSets.clear();
            slot.IndirectSrvSets.clear();
            slot.ParamsSliceCapacity = 0u;
            slot.SetPairCapacity = 0u;
        }
        m_Slots.clear();

        m_ResetCountersPipeline = nullptr;
        m_ViewCullAndKeyPipeline = nullptr;
        m_BuildRadixArgsPipeline = nullptr;
        m_RadixHistogramPipeline = nullptr;
        m_RadixPrefixScanPipeline = nullptr;
        m_RadixScatterPipeline = nullptr;
        m_EmitIndirectPipeline = nullptr;
        m_LayoutWriteArgs.Shutdown();
        m_LayoutIndirectDispatch.Shutdown();

        m_ResetCountersCS = {};
        m_ViewCullAndKeyCS = {};
        m_BuildRadixArgsCS = {};
        m_RadixHistogramCS = {};
        m_RadixPrefixScanCS = {};
        m_RadixScatterCS = {};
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
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "BuildRadixArgsCS", RHIShaderStage::Compute, m_BuildRadixArgsCS, "VFXViewPrepare BuildRadixArgsCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "RadixHistogramCS", RHIShaderStage::Compute, m_RadixHistogramCS, "VFXViewPrepare RadixHistogramCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "RadixPrefixScanCS", RHIShaderStage::Compute, m_RadixPrefixScanCS, "VFXViewPrepare RadixPrefixScanCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "RadixScatterCS", RHIShaderStage::Compute, m_RadixScatterCS, "VFXViewPrepare RadixScatterCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "EmitSortedIndirectCS", RHIShaderStage::Compute, m_EmitIndirectCS, "VFXViewPrepare EmitSortedIndirectCS")) {
            return false;
        }

        nri::RootDescriptorDesc rootCBV{};
        rootCBV.registerIndex = 0u;
        rootCBV.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootCBV.shaderStages = nri::StageBits::COMPUTE_SHADER;

        auto makeLayout = [&](uint32_t uavCount, RHIPipelineLayout& outLayout) -> bool {
            nri::DescriptorRangeDesc uavRange{};
            uavRange.baseRegisterIndex = 0u;
            uavRange.descriptorNum = uavCount;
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
            return outLayout.Init(layoutDesc);
        };

        if (!makeLayout(8u, m_LayoutWriteArgs) ||
            !makeLayout(7u, m_LayoutIndirectDispatch)) {
            return false;
        }

        auto& cache = RHIPipelineCache::Get();
        auto makeComp = [&](const RHIPipelineLayout& layout, const RHIShaderBytecode& cs) -> nri::Pipeline* {
            RHIComputePipelineDesc desc{};
            desc.Layout = &layout;
            desc.ComputeShader = cs;
            return cache.GetOrCreateComputePipeline(desc);
        };

        m_ResetCountersPipeline = makeComp(m_LayoutWriteArgs, m_ResetCountersCS);
        m_BuildRadixArgsPipeline = makeComp(m_LayoutWriteArgs, m_BuildRadixArgsCS);
        m_ViewCullAndKeyPipeline = makeComp(m_LayoutIndirectDispatch, m_ViewCullAndKeyCS);
        m_RadixHistogramPipeline = makeComp(m_LayoutIndirectDispatch, m_RadixHistogramCS);
        m_RadixPrefixScanPipeline = makeComp(m_LayoutIndirectDispatch, m_RadixPrefixScanCS);
        m_RadixScatterPipeline = makeComp(m_LayoutIndirectDispatch, m_RadixScatterCS);
        m_EmitIndirectPipeline = makeComp(m_LayoutIndirectDispatch, m_EmitIndirectCS);

        return m_ResetCountersPipeline && m_BuildRadixArgsPipeline && m_ViewCullAndKeyPipeline &&
               m_RadixHistogramPipeline && m_RadixPrefixScanPipeline && m_RadixScatterPipeline &&
               m_EmitIndirectPipeline;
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
        slot.WriteArgsUavSets.clear();
        slot.WriteArgsSrvSets.clear();
        slot.IndirectUavSets.clear();
        slot.IndirectSrvSets.clear();
        slot.SetPairCapacity = 0u;

        RHIDescriptorPoolDesc poolDesc{};
        poolDesc.MaxDescriptorSets = newCap * 4u + 8u;
        poolDesc.MaxStorageStructuredBuffers = newCap * 15u + 16u;
        poolDesc.MaxStructuredBuffers = newCap * 6u + 8u;
        poolDesc.DebugName = "VFXViewPrepareDescriptorPool";
        if (!slot.DescriptorPool.Init(poolDesc)) {
            return false;
        }

        for (uint32_t i = 0u; i < newCap; ++i) {
            nri::DescriptorSet* writeUav = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutWriteArgs, 0u);
            nri::DescriptorSet* writeSrv = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutWriteArgs, 1u);
            nri::DescriptorSet* indUav = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutIndirectDispatch, 0u);
            nri::DescriptorSet* indSrv = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutIndirectDispatch, 1u);
            if (!writeUav || !writeSrv || !indUav || !indSrv) {
                slot.DescriptorPool.Shutdown();
                slot.WriteArgsUavSets.clear();
                slot.WriteArgsSrvSets.clear();
                slot.IndirectUavSets.clear();
                slot.IndirectSrvSets.clear();
                return false;
            }
            slot.WriteArgsUavSets.push_back(writeUav);
            slot.WriteArgsSrvSets.push_back(writeSrv);
            slot.IndirectUavSets.push_back(indUav);
            slot.IndirectSrvSets.push_back(indSrv);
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

        const uint32_t maxBlocks = std::max(1u, (sortCapacity + kRadixBlockSize - 1u) / kRadixBlockSize);
        const std::string tag = std::to_string(key.ViewKey) + "_" + std::to_string(key.PoolKey);
        if (!vp.SortBufferA.Init(RHIBufferDesc::Structured(
                sortCapacity, sizeof(glm::uvec2), true, RHIMemoryLocation::Device, "VFXView_SortA_" + tag)) ||
            !vp.SortBufferB.Init(RHIBufferDesc::Structured(
                sortCapacity, sizeof(glm::uvec2), true, RHIMemoryLocation::Device, "VFXView_SortB_" + tag)) ||
            !vp.ViewCountersBuffer.Init(RHIBufferDesc::Structured(
                4u, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXView_Cnt_" + tag)) ||
            !vp.SortedIndicesBuffer.Init(RHIBufferDesc::Structured(
                sortCapacity, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXView_SortedIdx_" + tag)) ||
            !vp.BlockHistBuffer.Init(RHIBufferDesc::Structured(
                kRadixBucketCount * maxBlocks, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXView_RadixHist_" + tag)) ||
            !vp.BucketTotalsBuffer.Init(RHIBufferDesc::Structured(
                kRadixBucketCount, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXView_RadixTotals_" + tag))) {
            DestroyViewPool(vp);
            return nullptr;
        }

        RHIBufferDesc viewArgDesc = RHIBufferDesc::Structured(
            1u, sizeof(nri::DrawIndexedDesc), true, RHIMemoryLocation::Device, "VFXView_IndirectArgs_" + tag);
        viewArgDesc.Usage = viewArgDesc.Usage | RHIBufferUsage::Argument;
        if (!vp.ViewIndirectArgsBuffer.Init(viewArgDesc)) {
            DestroyViewPool(vp);
            return nullptr;
        }

        RHIBufferDesc radixArgDesc = RHIBufferDesc::Structured(
            4u, sizeof(glm::uvec4), true, RHIMemoryLocation::Device, "VFXView_RadixArgs_" + tag);
        radixArgDesc.Usage = radixArgDesc.Usage | RHIBufferUsage::Argument;
        if (!vp.RadixDispatchArgsBuffer.Init(radixArgDesc)) {
            DestroyViewPool(vp);
            return nullptr;
        }

        vp.TrackedTelemetryBytes =
            vp.SortBufferA.GetSize() +
            vp.SortBufferB.GetSize() +
            vp.ViewCountersBuffer.GetSize() +
            vp.SortedIndicesBuffer.GetSize() +
            vp.ViewIndirectArgsBuffer.GetSize() +
            vp.BlockHistBuffer.GetSize() +
            vp.BucketTotalsBuffer.GetSize() +
            vp.RadixDispatchArgsBuffer.GetSize();
        MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::VFXPools, vp.TrackedTelemetryBytes);

        auto [inserted, ok] = m_ViewPools.emplace(key, std::move(vp));
        return ok ? &inserted->second : nullptr;
    }

    void VFXViewPreparePass::DestroyViewPool(ViewPoolResources& vp) {
        if (vp.TrackedTelemetryBytes > 0ull) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXPools, vp.TrackedTelemetryBytes);
            vp.TrackedTelemetryBytes = 0ull;
        }
        vp.SortBufferA.Shutdown();
        vp.SortBufferB.Shutdown();
        vp.ViewCountersBuffer.Shutdown();
        vp.SortedIndicesBuffer.Shutdown();
        vp.ViewIndirectArgsBuffer.Shutdown();
        vp.BlockHistBuffer.Shutdown();
        vp.BucketTotalsBuffer.Shutdown();
        vp.RadixDispatchArgsBuffer.Shutdown();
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

        m_ScratchCBSlices.clear();
        m_ScratchCBSlices.reserve(static_cast<size_t>(sortedEmitterCount) * kRadixPassCount);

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
            const uint32_t sortCap = std::min(NextPow2(clampedCap, kMinViewSortCapacity), kMaxViewSortCapacity);
            const ViewPoolKey vpKey{viewKey, step.PersistentPoolKey};
            ViewPoolResources* vp = AcquireOrResizeViewPool(vpKey, sortCap);
            if (!vp) return false;

            vp->SimRenderParticlesBuffer = simView.RenderParticlesBuffer;
            vp->SimAliveIndicesBuffer = simView.AliveIndicesBuffer;
            vp->SimCountersBuffer = simView.CountersBuffer;

            if (!slot.DescriptorPool.UpdateBufferRange(slot.WriteArgsUavSets[setCursor], 0u, 0u, {
                    vp->SortBufferA.GetUAV(),
                    vp->SortBufferB.GetUAV(),
                    vp->ViewCountersBuffer.GetUAV(),
                    vp->SortedIndicesBuffer.GetUAV(),
                    vp->ViewIndirectArgsBuffer.GetUAV(),
                    vp->BlockHistBuffer.GetUAV(),
                    vp->BucketTotalsBuffer.GetUAV(),
                    vp->RadixDispatchArgsBuffer.GetUAV()
                }) ||
                !slot.DescriptorPool.UpdateBufferRange(slot.IndirectUavSets[setCursor], 0u, 0u, {
                    vp->SortBufferA.GetUAV(),
                    vp->SortBufferB.GetUAV(),
                    vp->ViewCountersBuffer.GetUAV(),
                    vp->SortedIndicesBuffer.GetUAV(),
                    vp->ViewIndirectArgsBuffer.GetUAV(),
                    vp->BlockHistBuffer.GetUAV(),
                    vp->BucketTotalsBuffer.GetUAV()
                }) ||
                !slot.DescriptorPool.UpdateBufferRange(slot.WriteArgsSrvSets[setCursor], 0u, 0u, {
                    simView.RenderParticlesBuffer->GetSRV(),
                    simView.AliveIndicesBuffer->GetSRV(),
                    simView.CountersBuffer->GetSRV()
                }) ||
                !slot.DescriptorPool.UpdateBufferRange(slot.IndirectSrvSets[setCursor], 0u, 0u, {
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

            const uint32_t baseSliceIndex = static_cast<uint32_t>(m_ScratchCBSlices.size());
            VFXViewPrepareParamsCB baseCB{};
            baseCB.LocalToWorld = step.Params.LocalToWorld;
            baseCB.CameraPosAndFlags = glm::vec4(camPos, flagsBits);
            for (int pi = 0; pi < 6; ++pi) {
                baseCB.FrustumPlanes[pi] = frustum.Planes[pi];
            }

            for (uint32_t pass = 0u; pass < kRadixPassCount; ++pass) {
                VFXViewPrepareParamsCB passCB = baseCB;
                passCB.SortParams = glm::uvec4(sortCap, drawIndexCount, pass * 8u, pass & 1u);
                m_ScratchCBSlices.push_back(passCB);
            }

            PreparedViewStep pStep{};
            pStep.Key = vpKey;
            pStep.SortCapacity = sortCap;
            pStep.DrawIndexCount = drawIndexCount;
            pStep.BaseCBSliceOffsetBytes = baseSliceIndex * static_cast<uint32_t>(sizeof(VFXViewPrepareParamsCB));
            pStep.TotalCBSlices = kRadixPassCount;
            pStep.SimRenderParticlesBuffer = simView.RenderParticlesBuffer;
            pStep.SimAliveIndicesBuffer = simView.AliveIndicesBuffer;
            pStep.SimCountersBuffer = simView.CountersBuffer;
            m_PreparedSteps.push_back(pStep);

            ++setCursor;
        }

        if (!m_ScratchCBSlices.empty()) {
            if (!EnsureSlotParamsCapacity(slot, static_cast<uint32_t>(m_ScratchCBSlices.size()))) {
                return false;
            }
            if (!slot.ParamsCBVBuffer.UpdateData(
                    m_ScratchCBSlices.data(), m_ScratchCBSlices.size() * sizeof(VFXViewPrepareParamsCB))) {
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

            (void)graph.DeclareBuffer(GetName(), vp.SortBufferA.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), vp.SortBufferB.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), vp.ViewCountersBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), vp.SortedIndicesBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), vp.ViewIndirectArgsBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), vp.BlockHistBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), vp.BucketTotalsBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), vp.RadixDispatchArgsBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage | RHIAccess::ArgumentBuffer, RenderGraph::Access::ReadWrite, true);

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
        slot.DescriptorPool.Bind(cmd.GetNative());

        std::vector<ViewPoolResources*> stepPools(m_PreparedSteps.size(), nullptr);
        for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
            const auto vpIt = m_ViewPools.find(m_PreparedSteps[i].Key);
            if (vpIt == m_ViewPools.end() || i >= slot.WriteArgsUavSets.size() || i >= slot.IndirectUavSets.size()) {
                return RenderPassResult::Failed("VFXViewPrepare: missing view pool or descriptor sets");
            }
            stepPools[i] = &vpIt->second;
        }

        constexpr uint32_t kCbStride = static_cast<uint32_t>(sizeof(VFXViewPrepareParamsCB));

        // Wave 0: ResetViewCountersCS (direct 1x1x1)
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_LayoutWriteArgs);
        cmd.SetPipeline(m_ResetCountersPipeline);
        for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
            const auto& step = m_PreparedSteps[i];
            if (!m_Recorder.BindDescriptor(0u, slot.WriteArgsUavSets[i], nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(1u, slot.WriteArgsSrvSets[i], nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("VFXViewPrepare: failed to bind WriteArgs sets (reset)");
            }
            cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), step.BaseCBSliceOffsetBytes, nri::BindPoint::COMPUTE);
            cmd.Dispatch(1u, 1u, 1u);
            if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
        }
        DispatchGlobalComputeBarrier(cmd);

        // Wave 1: ViewCullAndKeyCS with compact-before-sort stream compaction
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_LayoutIndirectDispatch);
        cmd.SetPipeline(m_ViewCullAndKeyPipeline);
        for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
            const auto& step = m_PreparedSteps[i];
            if (!m_Recorder.BindDescriptor(0u, slot.IndirectUavSets[i], nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(1u, slot.IndirectSrvSets[i], nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("VFXViewPrepare: failed to bind Indirect sets (cull)");
            }
            cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), step.BaseCBSliceOffsetBytes, nri::BindPoint::COMPUTE);
            const uint32_t cullGroups = (step.SortCapacity + kCullThreadGroupSize - 1u) / kCullThreadGroupSize;
            cmd.Dispatch(cullGroups, 1u, 1u);
            if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
        }
        DispatchGlobalComputeBarrier(cmd);

        // Wave 2: BuildRadixArgsCS (computes clamped visible count, numBlocks, and indirect dispatch args)
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_LayoutWriteArgs);
        cmd.SetPipeline(m_BuildRadixArgsPipeline);
        for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
            const auto& step = m_PreparedSteps[i];
            if (!m_Recorder.BindDescriptor(0u, slot.WriteArgsUavSets[i], nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(1u, slot.WriteArgsSrvSets[i], nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("VFXViewPrepare: failed to bind WriteArgs sets (radix args)");
            }
            cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), step.BaseCBSliceOffsetBytes, nri::BindPoint::COMPUTE);
            cmd.Dispatch(1u, 1u, 1u);
            if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
        }
        {
            RHIBarrierGroup argsBarrier;
            argsBarrier.AddGlobal(
                RHIAccess::ShaderResourceStorage,
                RHIAccess::ShaderResourceStorage,
                RHIPipelineStage::ComputeShader,
                RHIPipelineStage::ComputeShader);
            for (ViewPoolResources* vp : stepPools) {
                argsBarrier.AddBuffer(
                    vp->RadixDispatchArgsBuffer.GetNative(),
                    RHIAccess::ShaderResourceStorage,
                    RHIAccess::ArgumentBuffer,
                    RHIPipelineStage::ComputeShader,
                    RHIPipelineStage::Indirect);
            }
            cmd.PipelineBarrier(argsBarrier);
        }

        // Wave 3: 4-Pass 8-Bit GPU Radix Sort via Indirect Dispatch (12 dispatches per emitter)
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_LayoutIndirectDispatch);
        for (uint32_t pass = 0u; pass < kRadixPassCount; ++pass) {
            cmd.SetPipeline(m_RadixHistogramPipeline);
            for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
                const auto& step = m_PreparedSteps[i];
                if (!m_Recorder.BindDescriptor(0u, slot.IndirectUavSets[i], nri::BindPoint::COMPUTE) ||
                    !m_Recorder.BindDescriptor(1u, slot.IndirectSrvSets[i], nri::BindPoint::COMPUTE)) {
                    return RenderPassResult::Failed("VFXViewPrepare: failed to bind Indirect sets (hist)");
                }
                cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), step.BaseCBSliceOffsetBytes + pass * kCbStride, nri::BindPoint::COMPUTE);
                cmd.DispatchIndirect(stepPools[i]->RadixDispatchArgsBuffer, 0ull);
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
            }
            DispatchGlobalComputeBarrier(cmd);

            cmd.SetPipeline(m_RadixPrefixScanPipeline);
            for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
                const auto& step = m_PreparedSteps[i];
                if (!m_Recorder.BindDescriptor(0u, slot.IndirectUavSets[i], nri::BindPoint::COMPUTE) ||
                    !m_Recorder.BindDescriptor(1u, slot.IndirectSrvSets[i], nri::BindPoint::COMPUTE)) {
                    return RenderPassResult::Failed("VFXViewPrepare: failed to bind Indirect sets (scan)");
                }
                cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), step.BaseCBSliceOffsetBytes + pass * kCbStride, nri::BindPoint::COMPUTE);
                cmd.DispatchIndirect(stepPools[i]->RadixDispatchArgsBuffer, 16ull);
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
            }
            DispatchGlobalComputeBarrier(cmd);

            cmd.SetPipeline(m_RadixScatterPipeline);
            for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
                const auto& step = m_PreparedSteps[i];
                if (!m_Recorder.BindDescriptor(0u, slot.IndirectUavSets[i], nri::BindPoint::COMPUTE) ||
                    !m_Recorder.BindDescriptor(1u, slot.IndirectSrvSets[i], nri::BindPoint::COMPUTE)) {
                    return RenderPassResult::Failed("VFXViewPrepare: failed to bind Indirect sets (scatter)");
                }
                cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), step.BaseCBSliceOffsetBytes + pass * kCbStride, nri::BindPoint::COMPUTE);
                cmd.DispatchIndirect(stepPools[i]->RadixDispatchArgsBuffer, 0ull);
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
            }
            DispatchGlobalComputeBarrier(cmd);
        }

        // Wave 4: EmitSortedIndirectCS via Indirect Dispatch
        cmd.SetPipeline(m_EmitIndirectPipeline);
        for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
            const auto& step = m_PreparedSteps[i];
            if (!m_Recorder.BindDescriptor(0u, slot.IndirectUavSets[i], nri::BindPoint::COMPUTE) ||
                !m_Recorder.BindDescriptor(1u, slot.IndirectSrvSets[i], nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("VFXViewPrepare: failed to bind Indirect sets (emit)");
            }
            cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), step.BaseCBSliceOffsetBytes, nri::BindPoint::COMPUTE);
            cmd.DispatchIndirect(stepPools[i]->RadixDispatchArgsBuffer, 0ull);
            if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
        }

        // Restore persistent RadixDispatchArgsBuffer access back to ShaderResourceStorage for next frame
        {
            RHIBarrierGroup restoreBarrier;
            for (ViewPoolResources* vp : stepPools) {
                restoreBarrier.AddBuffer(
                    vp->RadixDispatchArgsBuffer.GetNative(),
                    RHIAccess::ArgumentBuffer,
                    RHIAccess::ShaderResourceStorage,
                    RHIPipelineStage::Indirect,
                    RHIPipelineStage::ComputeShader);
            }
            cmd.PipelineBarrier(restoreBarrier);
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

        const uint64_t sortBytes = vp.SortBufferA.GetSize();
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
        cmd.CopyBuffer(*rbSort.GetNative(), 0u, *vp.SortBufferA.GetNative(), 0u, sortBytes);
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
        out.VisibleCount = std::min(cntWords[0], vp.SortCapacity);
        out.IndirectInstanceNum = args.instanceNum;
        out.SortKeys.resize(vp.SortCapacity, 0xFFFFFFFFu);
        if (const void* p = rbSort.Map()) {
            const auto* entries = static_cast<const glm::uvec2*>(p);
            for (uint32_t i = 0u; i < out.VisibleCount; ++i) {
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

} // namespace Kite::Passes
