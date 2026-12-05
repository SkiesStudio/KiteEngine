#include "VFXSimulationPass.hpp"
#include <Kite/Log.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/VFXCompileQueue.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <algorithm>
#include <array>
#include <cstring>

namespace Kite::Passes {
    using namespace Kite::RHI;

    namespace {
        constexpr uint32_t kFrameSlotCount = 3u;
        constexpr uint32_t kThreadGroupSize = 64u;
        constexpr uint32_t kMaxInitialSlotUavSets = 64u;

        uint32_t NextPow2(uint32_t v, uint32_t minCap) {
            uint32_t cap = std::max(minCap, 1u);
            while (cap < v && cap < (1u << 28)) {
                cap *= 2u;
            }
            return std::max(cap, v);
        }
    } // namespace

    bool VFXSimulationPass::Init(RHIDevice& device) {
        Shutdown();
        m_Device = &device;
        m_DeviceEpoch = device.GetEpoch();

        if (!CompileComputePipelines(device) || !CreateFrameResources(device)) {
            Shutdown();
            return false;
        }
        m_Initialized = true;
        return true;
    }

    void VFXSimulationPass::Shutdown() {
        for (auto& [key, pool] : m_Pools) {
            DestroyPool(pool);
        }
        m_Pools.clear();
        m_PreparedSteps.clear();
        m_LatestAsyncTelemetry.clear();
        m_CustomGenerations.clear();

        for (auto& slot : m_Slots) {
            slot.DescriptorPool.Shutdown();
            slot.ParamsCBVBuffer.Shutdown();
            slot.WindCB.Shutdown();
            slot.BridgeSpawnBuffer.Shutdown();
            slot.AsyncCountersReadbackBuffer.Shutdown();
            slot.BridgeSet = nullptr;
            slot.UavSets.clear();
            slot.AsyncReadbackPoolKeys.clear();
            slot.AsyncReadbackCapacities.clear();
            slot.ParamsCapacityCount = 0u;
            slot.BridgeCapacityCount = 0u;
            slot.AsyncReadbackCapacityCount = 0u;
            slot.AsyncReadbackPending = false;
        }
        m_Slots.clear();
        m_DummyBridgeBuffer.Shutdown();

        m_InitPoolPipeline = nullptr;
        m_PrepareTickPipeline = nullptr;
        m_UpdateAndCompactPipeline = nullptr;
        m_ReserveSpawnPipeline = nullptr;
        m_SpawnPipeline = nullptr;
        m_FinalizeIndirectPipeline = nullptr;
        m_PipelineLayout.Shutdown();

        m_InitPoolCS = {};
        m_PrepareTickCS = {};
        m_UpdateAndCompactCS = {};
        m_ReserveSpawnCS = {};
        m_SpawnCS = {};
        m_FinalizeIndirectCS = {};

        m_PendingInputs = {};
        m_Initialized = false;
        m_Device = nullptr;
    }

    bool VFXSimulationPass::CompileComputePipelines(RHIDevice& device) {
        std::filesystem::path shaderPath;
        std::string shaderSource;
        if (!LoadSceneShaderSource("VFXGpuUberCS.hlsl", shaderPath, shaderSource, "VFXSimulationPass")) {
            return false;
        }

        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "InitPoolCS", RHIShaderStage::Compute, m_InitPoolCS, "VFXSimulation InitPoolCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "PrepareTickCS", RHIShaderStage::Compute, m_PrepareTickCS, "VFXSimulation PrepareTickCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "UpdateAndCompactCS", RHIShaderStage::Compute, m_UpdateAndCompactCS, "VFXSimulation UpdateAndCompactCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "ReserveSpawnCS", RHIShaderStage::Compute, m_ReserveSpawnCS, "VFXSimulation ReserveSpawnCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "SpawnCS", RHIShaderStage::Compute, m_SpawnCS, "VFXSimulation SpawnCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "FinalizeIndirectCS", RHIShaderStage::Compute, m_FinalizeIndirectCS, "VFXSimulation FinalizeIndirectCS")) {
            return false;
        }

        nri::RootDescriptorDesc rootCBVs[2]{};
        rootCBVs[0].registerIndex = 0u;
        rootCBVs[0].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootCBVs[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
        rootCBVs[1].registerIndex = 12u;
        rootCBVs[1].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootCBVs[1].shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc uavRange{};
        uavRange.baseRegisterIndex = 0u;
        uavRange.descriptorNum = 8u;
        uavRange.descriptorType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
        uavRange.shaderStages = nri::StageBits::COMPUTE_SHADER;

        nri::DescriptorRangeDesc srvRange{};
        srvRange.baseRegisterIndex = 0u;
        srvRange.descriptorNum = 1u;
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
        layoutDesc.rootDescriptors = rootCBVs;
        layoutDesc.rootDescriptorNum = 2u;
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

        m_InitPoolPipeline = makeComp(m_InitPoolCS);
        m_PrepareTickPipeline = makeComp(m_PrepareTickCS);
        m_UpdateAndCompactPipeline = makeComp(m_UpdateAndCompactCS);
        m_ReserveSpawnPipeline = makeComp(m_ReserveSpawnCS);
        m_SpawnPipeline = makeComp(m_SpawnCS);
        m_FinalizeIndirectPipeline = makeComp(m_FinalizeIndirectCS);

        return m_InitPoolPipeline && m_PrepareTickPipeline && m_UpdateAndCompactPipeline &&
               m_ReserveSpawnPipeline && m_SpawnPipeline && m_FinalizeIndirectPipeline;
    }

    bool VFXSimulationPass::CreateFrameResources(RHIDevice& device) {
        if (!m_DummyBridgeBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(VFXGpuBridgeSpawn), false, RHIMemoryLocation::HostUpload, "VFXSim_DummyBridge"))) {
            return false;
        }
        VFXGpuBridgeSpawn zeroBridge{};
        m_DummyBridgeBuffer.UpdateData(&zeroBridge, sizeof(zeroBridge));

        m_Slots.resize(kFrameSlotCount);
        for (uint32_t i = 0u; i < kFrameSlotCount; ++i) {
            auto& slot = m_Slots[i];
            if (!EnsureSlotParamsCapacity(slot, 16u) ||
                !EnsureSlotBridgeCapacity(slot, 64u) ||
                !EnsureSlotAsyncReadbackCapacity(slot, 16u)) {
                return false;
            }
            if (!slot.WindCB.Init(RHIBufferDesc::Constant(
                    (sizeof(RenderWindEnvironment) + 255u) & ~255u,
                    RHIMemoryLocation::HostUpload,
                    "VFXSim_WindCB_" + std::to_string(i)))) {
                return false;
            }
            {
                std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
                if (!slot.WindCB.UpdateData(paddedWind.data(), paddedWind.size())) {
                    return false;
                }
            }
            RHIDescriptorPoolDesc poolDesc{};
            poolDesc.MaxDescriptorSets = kMaxInitialSlotUavSets + 8u;
            poolDesc.MaxStorageStructuredBuffers = kMaxInitialSlotUavSets * 8u;
            poolDesc.MaxStructuredBuffers = 16u;
            poolDesc.DebugName = "VFXSimDescriptorPool_" + std::to_string(i);
            if (!slot.DescriptorPool.Init(poolDesc)) {
                return false;
            }
            slot.BridgeSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 1u);
            if (!slot.BridgeSet ||
                !slot.DescriptorPool.UpdateStructuredBuffer(
                    slot.BridgeSet, 0u, 0u, slot.BridgeSpawnBuffer.GetSRV())) {
                return false;
            }
        }
        return true;
    }

    bool VFXSimulationPass::EnsureSlotDescriptorSets(FrameSlot& slot, uint32_t emitterCount) {
        if (emitterCount <= slot.UavSets.size()) {
            return true;
        }
        const uint32_t needed = emitterCount;
        if (needed > kMaxInitialSlotUavSets) {
            slot.DescriptorPool.Shutdown();
            slot.UavSets.clear();
            slot.BridgeSet = nullptr;

            const uint32_t setCap = NextPow2(needed + 8u, kMaxInitialSlotUavSets + 8u);
            RHIDescriptorPoolDesc poolDesc{};
            poolDesc.MaxDescriptorSets = setCap;
            poolDesc.MaxStorageStructuredBuffers = setCap * 8u;
            poolDesc.MaxStructuredBuffers = 16u;
            poolDesc.DebugName = "VFXSimDescriptorPool_Expanded";
            if (!slot.DescriptorPool.Init(poolDesc)) {
                return false;
            }
            slot.BridgeSet = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 1u);
            if (!slot.BridgeSet) return false;
            nri::Descriptor* bridgeSrv = slot.BridgeSpawnBuffer.IsValid()
                ? slot.BridgeSpawnBuffer.GetSRV()
                : m_DummyBridgeBuffer.GetSRV();
            if (!slot.DescriptorPool.UpdateStructuredBuffer(slot.BridgeSet, 0u, 0u, bridgeSrv)) {
                return false;
            }
        }

        while (slot.UavSets.size() < needed) {
            nri::DescriptorSet* set = slot.DescriptorPool.AllocateDescriptorSet(m_PipelineLayout, 0u);
            if (!set) return false;
            slot.UavSets.push_back(set);
        }
        return true;
    }

    bool VFXSimulationPass::EnsureSlotParamsCapacity(FrameSlot& slot, uint32_t emitterCount) {
        if (emitterCount <= slot.ParamsCapacityCount && slot.ParamsCBVBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(emitterCount, 16u);
        slot.ParamsCBVBuffer.Shutdown();
        if (!slot.ParamsCBVBuffer.Init(RHIBufferDesc::DynamicConstantPool(
                newCap, sizeof(VFXGpuUberParams), RHIMemoryLocation::HostUpload, "VFXSim_ParamsCBV"))) {
            slot.ParamsCapacityCount = 0u;
            return false;
        }
        slot.ParamsCapacityCount = newCap;
        return true;
    }

    bool VFXSimulationPass::EnsureSlotBridgeCapacity(FrameSlot& slot, uint32_t spawnCount) {
        if (spawnCount <= slot.BridgeCapacityCount && slot.BridgeSpawnBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(spawnCount, 64u);
        slot.BridgeSpawnBuffer.Shutdown();
        if (!slot.BridgeSpawnBuffer.Init(RHIBufferDesc::Structured(
                newCap, sizeof(VFXGpuBridgeSpawn), false, RHIMemoryLocation::HostUpload, "VFXSim_BridgeSpawns"))) {
            slot.BridgeCapacityCount = 0u;
            return false;
        }
        slot.BridgeCapacityCount = newCap;
        if (slot.BridgeSet) {
            slot.DescriptorPool.UpdateStructuredBuffer(slot.BridgeSet, 0u, 0u, slot.BridgeSpawnBuffer.GetSRV());
        }
        return true;
    }

    bool VFXSimulationPass::EnsureSlotAsyncReadbackCapacity(FrameSlot& slot, uint32_t poolCount) {
        if (poolCount <= slot.AsyncReadbackCapacityCount && slot.AsyncCountersReadbackBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(poolCount, 16u);
        slot.AsyncCountersReadbackBuffer.Shutdown();
        RHIBufferDesc rbDesc{};
        rbDesc.Size = static_cast<uint64_t>(newCap) * 16ull;
        rbDesc.Usage = RHIBufferUsage::None;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "VFXSim_AsyncCountersRB";
        if (!slot.AsyncCountersReadbackBuffer.Init(rbDesc)) {
            slot.AsyncReadbackCapacityCount = 0u;
            return false;
        }
        slot.AsyncReadbackCapacityCount = newCap;
        return true;
    }

    uint64_t VFXSimulationPass::ComputePoolBytes(uint32_t capacity) const {
        // State(96) + FreeStack(4) + AliveA(4) + AliveB(4) + RenderParticle(64) = 172 B/particle + 52B headers
        return static_cast<uint64_t>(capacity) * 172ull + 52ull;
    }

    void VFXSimulationPass::HarvestCompletedAsyncReadbacks() {
        if (!m_Device) return;
        for (auto& slot : m_Slots) {
            if (!slot.AsyncReadbackPending || !slot.LastUsedToken) continue;
            if (!m_Device->IsCompleted(slot.LastUsedToken)) continue;
            if (slot.AsyncCountersReadbackBuffer.IsValid() && !slot.AsyncReadbackPoolKeys.empty()) {
                if (const void* mapped = slot.AsyncCountersReadbackBuffer.Map()) {
                    const auto* words = static_cast<const uint32_t*>(mapped);
                    for (size_t i = 0u; i < slot.AsyncReadbackPoolKeys.size(); ++i) {
                        const uint64_t pk = slot.AsyncReadbackPoolKeys[i];
                        const uint32_t cap = (i < slot.AsyncReadbackCapacities.size()) ? slot.AsyncReadbackCapacities[i] : 0u;
                        const uint32_t alive = words[i * 4u];
                        VFXGpuAsyncPoolTelemetry entry{};
                        entry.PoolKey = pk;
                        entry.AliveCount = alive;
                        entry.Capacity = cap;
                        entry.GpuPoolBytes = ComputePoolBytes(cap);

                        auto it = std::find_if(m_LatestAsyncTelemetry.begin(), m_LatestAsyncTelemetry.end(),
                            [pk](const VFXGpuAsyncPoolTelemetry& e) { return e.PoolKey == pk; });
                        if (it != m_LatestAsyncTelemetry.end()) {
                            *it = entry;
                        } else {
                            m_LatestAsyncTelemetry.push_back(entry);
                        }
                    }
                    slot.AsyncCountersReadbackBuffer.Unmap();
                }
            }
            slot.AsyncReadbackPending = false;
        }
    }

    VFXSimulationPass::GpuPool* VFXSimulationPass::AcquireOrResizePool(uint64_t poolKey,
                                                                       uint32_t capacity,
                                                                       bool forceReset) {
        auto it = m_Pools.find(poolKey);
        if (it != m_Pools.end()) {
            GpuPool& existing = it->second;
            if (existing.Capacity == capacity) {
                existing.LastTouchedFrame = m_FrameCounter;
                if (forceReset) {
                    existing.Initialized = false;
                }
                return &existing;
            }
            DestroyPool(existing);
            m_Pools.erase(it);
        }

        GpuPool pool;
        pool.PoolKey = poolKey;
        pool.Capacity = std::max(1u, capacity);
        pool.LastTouchedFrame = m_FrameCounter;
        pool.Initialized = false;

        const std::string tag = std::to_string(poolKey);
        if (!pool.StateBuffer.Init(RHIBufferDesc::Structured(
                pool.Capacity, sizeof(VFXGpuParticleState), true, RHIMemoryLocation::Device, "VFXSim_State_" + tag)) ||
            !pool.FreeStackBuffer.Init(RHIBufferDesc::Structured(
                pool.Capacity, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXSim_FreeStack_" + tag)) ||
            !pool.AliveABuffer.Init(RHIBufferDesc::Structured(
                pool.Capacity, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXSim_AliveA_" + tag)) ||
            !pool.AliveBBuffer.Init(RHIBufferDesc::Structured(
                pool.Capacity, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXSim_AliveB_" + tag))) {
            DestroyPool(pool);
            return nullptr;
        }

        RHIBufferDesc freeCntDesc = RHIBufferDesc::Structured(
            4u, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXSim_FreeCount_" + tag);

        RHIBufferDesc cntDesc = RHIBufferDesc::Structured(
            4u, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXSim_Counters_" + tag);

        RHIBufferDesc renderDesc = RHIBufferDesc::Structured(
            pool.Capacity, sizeof(VFXRenderParticle), true, RHIMemoryLocation::Device, "VFXSim_RenderParticles_" + tag);

        RHIBufferDesc argDesc = RHIBufferDesc::Structured(
            1u, sizeof(nri::DrawIndexedDesc), true, RHIMemoryLocation::Device, "VFXSim_IndirectArgs_" + tag);
        argDesc.Usage = argDesc.Usage | RHIBufferUsage::Argument;

        if (!pool.FreeCountBuffer.Init(freeCntDesc) ||
            !pool.CountersBuffer.Init(cntDesc) ||
            !pool.RenderParticlesBuffer.Init(renderDesc) ||
            !pool.IndirectArgsBuffer.Init(argDesc)) {
            DestroyPool(pool);
            return nullptr;
        }

        auto [inserted, ok] = m_Pools.emplace(poolKey, std::move(pool));
        return ok ? &inserted->second : nullptr;
    }

    void VFXSimulationPass::DestroyPool(GpuPool& pool) {
        pool.StateBuffer.Shutdown();
        pool.FreeStackBuffer.Shutdown();
        pool.FreeCountBuffer.Shutdown();
        pool.AliveABuffer.Shutdown();
        pool.AliveBBuffer.Shutdown();
        pool.CountersBuffer.Shutdown();
        pool.RenderParticlesBuffer.Shutdown();
        pool.IndirectArgsBuffer.Shutdown();
    }

    bool VFXSimulationPass::PrepareFrame(const RenderWorld& world) {
        m_PreparedSteps.clear();
        if (!m_Initialized || !m_Device) return false;
        if (m_DeviceEpoch != m_Device->GetEpoch()) return false;

        HarvestCompletedAsyncReadbacks();

        ++m_FrameCounter;
        if (world.VFX.GpuEmitters.empty()) {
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
        HarvestCompletedAsyncReadbacks();
        slot.AsyncReadbackPoolKeys.clear();
        slot.AsyncReadbackCapacities.clear();
        slot.AsyncReadbackPending = false;

        const uint32_t stepCount = static_cast<uint32_t>(world.VFX.GpuEmitters.size());
        if (!EnsureSlotParamsCapacity(slot, stepCount) ||
            !EnsureSlotDescriptorSets(slot, stepCount) ||
            !EnsureSlotAsyncReadbackCapacity(slot, stepCount)) {
            return false;
        }

        if (!world.VFX.GpuBridgeSpawns.empty()) {
            if (!EnsureSlotBridgeCapacity(slot, static_cast<uint32_t>(world.VFX.GpuBridgeSpawns.size()))) {
                return false;
            }
            if (!slot.BridgeSpawnBuffer.UpdateData(
                    world.VFX.GpuBridgeSpawns.data(),
                    world.VFX.GpuBridgeSpawns.size() * sizeof(VFXGpuBridgeSpawn))) {
                return false;
            }
        }

        const uint32_t paramsStride = static_cast<uint32_t>(sizeof(VFXGpuUberParams));
        std::vector<uint8_t> cbBytes(static_cast<size_t>(stepCount) * paramsStride, 0u);

        m_PreparedSteps.reserve(stepCount);
        for (uint32_t idx = 0u; idx < stepCount; ++idx) {
            const auto& src = world.VFX.GpuEmitters[idx];
            GpuPool* pool = AcquireOrResizePool(src.PersistentPoolKey, src.PoolCapacity, src.ResetPool);
            if (!pool) {
                return false;
            }

            if (!slot.DescriptorPool.UpdateBufferRange(slot.UavSets[idx], 0u, 0u, {
                    pool->StateBuffer.GetUAV(),
                    pool->FreeStackBuffer.GetUAV(),
                    pool->FreeCountBuffer.GetUAV(),
                    pool->AliveABuffer.GetUAV(),
                    pool->AliveBBuffer.GetUAV(),
                    pool->CountersBuffer.GetUAV(),
                    pool->RenderParticlesBuffer.GetUAV(),
                    pool->IndirectArgsBuffer.GetUAV()
                })) {
                return false;
            }

            PreparedStep step{};
            step.PoolKey = src.PersistentPoolKey;
            step.LogicalTickID = src.LogicalTickID;
            step.CustomShaderKey = src.CustomShaderKey;
            step.PoolCapacity = pool->Capacity;
            step.ParamsCBOffsetBytes = idx * paramsStride;
            step.PendingRateSpawns = src.Params.CountsAndSeed.y;
            step.BridgeSpawnOffset = src.BridgeSpawnOffset;
            step.BridgeSpawnCount = src.BridgeSpawnCount;
            step.NeedsInit = (!pool->Initialized || src.ResetPool);
            step.NeedsSimulate = step.NeedsInit ||
                                 (src.SimulateStep && src.LogicalTickID != pool->LastSimulatedLogicalTickID);
            step.Params = src.Params;
            step.Params.CountsAndSeed.x = pool->Capacity;
            step.Params.BridgeSliceAndReserved.x = step.BridgeSpawnOffset;

            if (src.BatchIndex < world.VFX.Batches.size()) {
                const auto& batch = world.VFX.Batches[src.BatchIndex];
                if (batch.GeometryMode == VFXGeometryMode::Mesh && batch.MeshView && batch.MeshView->IsValid()) {
                    step.Params.IndirectAndFlipbook.x = batch.MeshView->GetIndexCount();
                } else {
                    step.Params.IndirectAndFlipbook.x = 6u;
                }
            }

            std::memcpy(cbBytes.data() + step.ParamsCBOffsetBytes, &step.Params, sizeof(VFXGpuUberParams));
            m_PreparedSteps.push_back(step);
        }

        if (!slot.ParamsCBVBuffer.UpdateData(cbBytes.data(), cbBytes.size())) {
            return false;
        }
        {
            std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
            std::memcpy(paddedWind.data(), &world.Wind, sizeof(RenderWindEnvironment));
            if (!slot.WindCB.IsValid() || !slot.WindCB.UpdateData(paddedWind.data(), paddedWind.size())) {
                return false;
            }
        }

        // Reclaim pools untouched for > 240 frames cleanly
        for (auto it = m_Pools.begin(); it != m_Pools.end();) {
            if (it->second.LastTouchedFrame + 240ull < m_FrameCounter) {
                DestroyPool(it->second);
                it = m_Pools.erase(it);
            } else {
                ++it;
            }
        }

        return true;
    }

    void VFXSimulationPass::RegisterCustomGeneration(uint64_t customKey,
                                                     std::shared_ptr<const VFXReadyGeneration> generation) {
        if (customKey == 0ull || !generation) return;
        m_CustomGenerations[customKey] = std::move(generation);
    }

    void VFXSimulationPass::UnregisterCustomGeneration(uint64_t customKey) {
        m_CustomGenerations.erase(customKey);
    }

    void VFXSimulationPass::ClearCustomGenerations() {
        m_CustomGenerations.clear();
    }

    void VFXSimulationPass::StampCompletion(const RHICompletionToken& token) {
        if (!m_Slots.empty() && m_ActiveSlot < m_Slots.size()) {
            m_Slots[m_ActiveSlot].LastUsedToken = token;
        }
    }

    VFXGpuPoolRenderView VFXSimulationPass::GetEmitterRenderView(uint64_t poolKey) const {
        VFXGpuPoolRenderView view{};
        const auto it = m_Pools.find(poolKey);
        if (it == m_Pools.end()) {
            return view;
        }
        view.RenderParticlesBuffer = &it->second.RenderParticlesBuffer;
        view.AliveIndicesBuffer = &it->second.AliveABuffer;
        view.IndirectArgsBuffer = &it->second.IndirectArgsBuffer;
        view.CountersBuffer = &it->second.CountersBuffer;
        view.PoolCapacity = it->second.Capacity;
        view.LastSimulatedLogicalTickID = it->second.LastSimulatedLogicalTickID;
        return view;
    }

    RenderPassResult VFXSimulationPass::Configure(const RenderPassContext& context) {
        if (!m_Initialized) {
            return RenderPassResult::Failed("VFXSimulation: uninitialized");
        }
        if (!m_PendingInputs.Enabled || m_PreparedSteps.empty()) {
            return {RenderPassStatus::Disabled, "VFXSimulation: no GPU emitters"};
        }
        if (!context.Capabilities.Compute) {
            return RenderPassResult::Failed("VFXSimulation: compute queue capability required");
        }
        const bool anyWork = std::any_of(m_PreparedSteps.begin(), m_PreparedSteps.end(), [](const PreparedStep& s) {
            return s.NeedsInit || s.NeedsSimulate;
        });
        if (!anyWork) {
            return {RenderPassStatus::Disabled, "VFXSimulation: LogicalTickID already simulated"};
        }
        return {};
    }

    void VFXSimulationPass::Declare(RenderGraph& graph) {
        if (!m_PendingInputs.Enabled || m_PreparedSteps.empty()) return;
        const bool anyWork = std::any_of(m_PreparedSteps.begin(), m_PreparedSteps.end(), [](const PreparedStep& s) {
            return s.NeedsInit || s.NeedsSimulate;
        });
        if (!anyWork) return;

        graph.AddPass(GetName(), {});
        const auto& slot = m_Slots[m_ActiveSlot];
        (void)graph.DeclareRead(GetName(), slot.ParamsCBVBuffer.GetCBV());
        (void)graph.DeclareRead(GetName(), slot.WindCB.GetCBV());
        if (slot.BridgeSet) {
            (void)graph.DeclareRead(GetName(), slot.BridgeSet);
        }

        bool anyBridge = false;
        bool hasAsyncReadback = false;
        for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
            const auto& step = m_PreparedSteps[i];
            if (!step.NeedsInit && !step.NeedsSimulate) continue;
            auto it = m_Pools.find(step.PoolKey);
            if (it == m_Pools.end()) continue;
            auto& pool = it->second;

            if (step.BridgeSpawnCount > 0u) {
                anyBridge = true;
            }
            if (slot.AsyncCountersReadbackBuffer.IsValid() && i < slot.AsyncReadbackCapacityCount) {
                hasAsyncReadback = true;
            }
            (void)graph.DeclareBuffer(GetName(), pool.StateBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), pool.FreeStackBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), pool.FreeCountBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), pool.AliveABuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), pool.AliveBBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), pool.CountersBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), pool.RenderParticlesBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
            (void)graph.DeclareBuffer(GetName(), pool.IndirectArgsBuffer.AcquireLease(), RHIAccess::ShaderResourceStorage, RenderGraph::Access::ReadWrite, true);
        }

        if (anyBridge && slot.BridgeSpawnBuffer.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), slot.BridgeSpawnBuffer.AcquireLease(), RHIAccess::ShaderResourceRead);
        } else if (m_DummyBridgeBuffer.IsValid()) {
            (void)graph.DeclareBuffer(GetName(), m_DummyBridgeBuffer.AcquireLease(), RHIAccess::ShaderResourceRead);
        }

        if (hasAsyncReadback) {
            graph.AddPass("VFXSimReadback", {});
            (void)graph.DeclareBuffer("VFXSimReadback", slot.AsyncCountersReadbackBuffer.AcquireLease(),
                                      RHIAccess::CopyDest, RenderGraph::Access::Write, false);
            for (size_t i = 0u; i < m_PreparedSteps.size() && i < slot.AsyncReadbackCapacityCount; ++i) {
                const auto& step = m_PreparedSteps[i];
                if (!step.NeedsInit && !step.NeedsSimulate) continue;
                auto it = m_Pools.find(step.PoolKey);
                if (it == m_Pools.end()) continue;
                (void)graph.DeclareBuffer("VFXSimReadback", it->second.CountersBuffer.AcquireLease(),
                                          RHIAccess::CopySource, RenderGraph::Access::Read, true);
            }
        }
    }

    RenderPassResult VFXSimulationPass::Prepare(const RenderPassContext& context) {
        (void)context;
        return {};
    }

    void VFXSimulationPass::DispatchGlobalComputeBarrier(RHICommandBuffer& commands) const {
        RHIBarrierGroup barrier;
        barrier.AddGlobal(
            RHIAccess::ShaderResourceStorage,
            RHIAccess::ShaderResourceStorage,
            RHIPipelineStage::ComputeShader,
            RHIPipelineStage::ComputeShader);
        commands.PipelineBarrier(barrier);
    }

    RenderPassResult VFXSimulationPass::Record(const RenderPassContext& context) {
        if (!context.Commands || !context.Commands->IsRecording()) {
            return RenderPassResult::Failed("VFXSimulation: invalid command buffer");
        }
        m_Recorder.Reset(&context);
        if (!m_Recorder.BeginPass(GetName())) {
            return RenderPassResult::Failed("VFXSimulation: BeginPass failed");
        }

        auto& cmd = *context.Commands;
        auto& slot = m_Slots[m_ActiveSlot];
        cmd.SetPipelineLayout(nri::BindPoint::COMPUTE, m_PipelineLayout);
        slot.DescriptorPool.Bind(cmd.GetNative());
        if (slot.BridgeSet && !m_Recorder.BindDescriptor(1u, slot.BridgeSet, nri::BindPoint::COMPUTE)) {
            return RenderPassResult::Failed("VFXSimulation: failed to bind bridge descriptor set");
        }

        for (size_t i = 0u; i < m_PreparedSteps.size(); ++i) {
            const auto& step = m_PreparedSteps[i];
            if (!step.NeedsInit && !step.NeedsSimulate) continue;
            auto it = m_Pools.find(step.PoolKey);
            if (it == m_Pools.end() || i >= slot.UavSets.size() || !slot.UavSets[i]) {
                return RenderPassResult::Failed("VFXSimulation: missing pool or UAV descriptor set");
            }
            GpuPool& pool = it->second;

            cmd.SetRootDescriptor(0u, slot.ParamsCBVBuffer.GetCBV(), step.ParamsCBOffsetBytes, nri::BindPoint::COMPUTE);
            cmd.SetRootDescriptor(1u, slot.WindCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);
            if (!m_Recorder.BindDescriptor(0u, slot.UavSets[i], nri::BindPoint::COMPUTE)) {
                return RenderPassResult::Failed("VFXSimulation: failed to bind pool UAV descriptor set");
            }

            const uint32_t poolGroups = (step.PoolCapacity + kThreadGroupSize - 1u) / kThreadGroupSize;

            if (step.NeedsInit) {
                cmd.SetPipeline(m_InitPoolPipeline);
                cmd.Dispatch(poolGroups, 1u, 1u);
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                DispatchGlobalComputeBarrier(cmd);
                pool.Initialized = true;
            }

            if (step.NeedsSimulate) {
                nri::Pipeline* updatePipe = m_UpdateAndCompactPipeline;
                nri::Pipeline* spawnPipe = m_SpawnPipeline;
                if (step.CustomShaderKey != 0ull) {
                    const auto cIt = m_CustomGenerations.find(step.CustomShaderKey);
                    if (cIt != m_CustomGenerations.end() && cIt->second &&
                        cIt->second->DeviceEpoch == m_DeviceEpoch &&
                        cIt->second->UsesCustomShader &&
                        cIt->second->UpdateAndCompactPipeline &&
                        cIt->second->SpawnPipeline) {
                        updatePipe = cIt->second->UpdateAndCompactPipeline;
                        spawnPipe = cIt->second->SpawnPipeline;
                    }
                }

                cmd.SetPipeline(m_PrepareTickPipeline);
                cmd.Dispatch(1u, 1u, 1u);
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                DispatchGlobalComputeBarrier(cmd);

                cmd.SetPipeline(updatePipe);
                cmd.Dispatch(poolGroups, 1u, 1u);
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                DispatchGlobalComputeBarrier(cmd);

                const uint32_t desiredSpawns = step.PendingRateSpawns + step.BridgeSpawnCount;
                if (desiredSpawns > 0u) {
                    cmd.SetPipeline(m_ReserveSpawnPipeline);
                    cmd.Dispatch(1u, 1u, 1u);
                    if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                    DispatchGlobalComputeBarrier(cmd);

                    cmd.SetPipeline(spawnPipe);
                    cmd.Dispatch((desiredSpawns + kThreadGroupSize - 1u) / kThreadGroupSize, 1u, 1u);
                    if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;
                    DispatchGlobalComputeBarrier(cmd);
                }

                cmd.SetPipeline(m_FinalizeIndirectPipeline);
                cmd.Dispatch(poolGroups, 1u, 1u);
                if (m_PendingInputs.DispatchCount) *m_PendingInputs.DispatchCount += 1u;

                pool.LastSimulatedLogicalTickID = step.LogicalTickID;
            }
        }

        if (!cmd.IsRecording()) {
            return RenderPassResult::Failed("VFXSimulation: command recording failed");
        }

        bool hasAsyncReadback = false;
        if (slot.AsyncCountersReadbackBuffer.IsValid()) {
            for (size_t i = 0u; i < m_PreparedSteps.size() && i < slot.AsyncReadbackCapacityCount; ++i) {
                const auto& step = m_PreparedSteps[i];
                if (!step.NeedsInit && !step.NeedsSimulate) continue;
                if (m_Pools.find(step.PoolKey) != m_Pools.end()) {
                    hasAsyncReadback = true;
                    break;
                }
            }
        }

        if (hasAsyncReadback) {
            if (!m_Recorder.BeginPass("VFXSimReadback")) {
                return RenderPassResult::Failed("VFXSimReadback: BeginPass failed");
            }
            for (size_t i = 0u; i < m_PreparedSteps.size() && i < slot.AsyncReadbackCapacityCount; ++i) {
                const auto& step = m_PreparedSteps[i];
                if (!step.NeedsInit && !step.NeedsSimulate) continue;
                auto it = m_Pools.find(step.PoolKey);
                if (it == m_Pools.end()) continue;

                cmd.CopyBuffer(
                    *slot.AsyncCountersReadbackBuffer.GetNative(),
                    static_cast<uint64_t>(i) * 16ull,
                    *it->second.CountersBuffer.GetNative(),
                    0u,
                    16u);

                if (slot.AsyncReadbackPoolKeys.size() <= i) {
                    slot.AsyncReadbackPoolKeys.resize(i + 1u, 0ull);
                    slot.AsyncReadbackCapacities.resize(i + 1u, 0u);
                }
                slot.AsyncReadbackPoolKeys[i] = step.PoolKey;
                slot.AsyncReadbackCapacities[i] = step.PoolCapacity;
                slot.AsyncReadbackPending = true;
            }
            if (!cmd.IsRecording()) {
                return RenderPassResult::Failed("VFXSimReadback: copy recording failed");
            }
        }

        return {};
    }

    void VFXSimulationPass::Finalize(const RenderPassContext& context, const RenderPassResult& result) {
        (void)context;
        (void)result;
        m_Recorder.Reset();
    }

    bool VFXSimulationPass::ReadbackPoolDiagnosticsForTest(uint64_t poolKey, VFXGpuPoolCountersReadback& out) const {
        out = {};
        if (!m_Initialized || !m_Device) return false;
        const auto it = m_Pools.find(poolKey);
        if (it == m_Pools.end()) return false;
        const GpuPool& pool = it->second;

        m_Device->WaitIdle();

        RHIBufferDesc rbFreeDesc{};
        rbFreeDesc.Size = 16u;
        rbFreeDesc.Usage = RHIBufferUsage::None;
        rbFreeDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbFreeDesc.DebugName = "VFXTest_FreeCountRB";

        RHIBufferDesc rbCntDesc{};
        rbCntDesc.Size = 16u;
        rbCntDesc.Usage = RHIBufferUsage::None;
        rbCntDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbCntDesc.DebugName = "VFXTest_CountersRB";

        RHIBufferDesc rbArgsDesc{};
        rbArgsDesc.Size = sizeof(nri::DrawIndexedDesc);
        rbArgsDesc.Usage = RHIBufferUsage::None;
        rbArgsDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbArgsDesc.DebugName = "VFXTest_ArgsRB";

        RHIBuffer rbFree;
        RHIBuffer rbCnt;
        RHIBuffer rbArgs;
        if (!rbFree.Init(rbFreeDesc) || !rbCnt.Init(rbCntDesc) || !rbArgs.Init(rbArgsDesc)) {
            return false;
        }

        RHICommandBuffer copyCmd;
        if (!copyCmd.Init() || !copyCmd.Reset() || !copyCmd.Begin()) {
            return false;
        }
        copyCmd.CopyBuffer(*rbFree.GetNative(), 0u, *pool.FreeCountBuffer.GetNative(), 0u, 16u);
        copyCmd.CopyBuffer(*rbCnt.GetNative(), 0u, *pool.CountersBuffer.GetNative(), 0u, 16u);
        copyCmd.CopyBuffer(*rbArgs.GetNative(), 0u, *pool.IndirectArgsBuffer.GetNative(), 0u, sizeof(nri::DrawIndexedDesc));

        if (!copyCmd.End() || !copyCmd.Submit()) {
            return false;
        }
        m_Device->WaitIdle();

        uint32_t freeWords[4]{};
        uint32_t cntWords[4]{};
        nri::DrawIndexedDesc argDesc{};
        if (const void* p = rbFree.Map()) {
            std::memcpy(freeWords, p, sizeof(freeWords));
            rbFree.Unmap();
        }
        if (const void* p = rbCnt.Map()) {
            std::memcpy(cntWords, p, sizeof(cntWords));
            rbCnt.Unmap();
        }
        if (const void* p = rbArgs.Map()) {
            std::memcpy(&argDesc, p, sizeof(argDesc));
            rbArgs.Unmap();
        }

        out.Valid = true;
        out.FreeCount = freeWords[0];
        out.AliveCount = cntWords[0];
        out.Capacity = pool.Capacity;
        out.IndirectIndexNum = argDesc.indexNum;
        out.IndirectInstanceNum = argDesc.instanceNum;
        return true;
    }

} // namespace Kite::Passes
