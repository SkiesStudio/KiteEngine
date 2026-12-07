#include "VFXSimulationPassInternal.hpp"

namespace Kite::Passes {
    using namespace Kite::RHI;
    using namespace Kite::Passes::Detail;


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
            if (slot.TrackedCurveLutBytes > 0ull) {
                MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXCurveLUTs, slot.TrackedCurveLutBytes);
                slot.TrackedCurveLutBytes = 0ull;
            }
            slot.DescriptorPool.Shutdown();
            slot.ParamsCBVBuffer.Shutdown();
            slot.WindCB.Shutdown();
            slot.BridgeSpawnBuffer.Shutdown();
            slot.ForceFieldsBuffer.Shutdown();
            slot.CurveLutStagingBuffer.Shutdown();
            slot.CurveLutTexture.Shutdown();
            slot.AsyncCountersReadbackBuffer.Shutdown();
            slot.WriteArgsBridgeSet = nullptr;
            slot.IndirectBridgeSet = nullptr;
            slot.WriteArgsUavSets.clear();
            slot.IndirectUavSets.clear();
            slot.CachedUavKeys.clear();
            slot.AsyncReadbackPoolKeys.clear();
            slot.AsyncReadbackCapacities.clear();
            slot.ParamsCapacityCount = 0u;
            slot.BridgeCapacityCount = 0u;
            slot.ForceFieldsCapacityCount = 0u;
            slot.CurveLutWidth = 128u;
            slot.CurveLutAllocRows = 0u;
            slot.CurveLutUsedRows = 0u;
            slot.UploadedCurveLutHash = 0ull;
            slot.CurveLutNeedsUpload = false;
            slot.AsyncReadbackCapacityCount = 0u;
            slot.AsyncReadbackPending = false;
        }
        m_Slots.clear();
        m_ScratchCBBytes.clear();
        m_DummyBridgeBuffer.Shutdown();
        m_DummyForceFieldBuffer.Shutdown();
        m_LutSampler.Shutdown();

        m_InitPoolPipeline = nullptr;
        m_PrepareTickPipeline = nullptr;
        m_UpdateAndCompactPipeline = nullptr;
        m_ReserveSpawnPipeline = nullptr;
        m_SpawnPipeline = nullptr;
        m_FinalizeIndirectPipeline = nullptr;
        m_LayoutWriteArgs.Shutdown();
        m_LayoutIndirectDispatch.Shutdown();
        m_LastFrameBarrierCount = 0u;
        m_LastFrameDispatchCount = 0u;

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

        auto buildLayout = [&](uint32_t uavCount, RHIPipelineLayout& outLayout) -> bool {
            nri::DescriptorRangeDesc uavRange{};
            uavRange.baseRegisterIndex = 0u;
            uavRange.descriptorNum = uavCount;
            uavRange.descriptorType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
            uavRange.shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorRangeDesc space2Ranges[3]{};
            space2Ranges[0].baseRegisterIndex = 0u;
            space2Ranges[0].descriptorNum = 2u; // t0 = BridgeSpawns, t1 = ForceFields
            space2Ranges[0].descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
            space2Ranges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
            space2Ranges[1].baseRegisterIndex = 2u;
            space2Ranges[1].descriptorNum = 1u; // t2 = CurveLutAtlas (RGBA16F Texture2D)
            space2Ranges[1].descriptorType = nri::DescriptorType::TEXTURE;
            space2Ranges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
            space2Ranges[2].baseRegisterIndex = 0u;
            space2Ranges[2].descriptorNum = 1u; // s0 = Linear Clamp Sampler
            space2Ranges[2].descriptorType = nri::DescriptorType::SAMPLER;
            space2Ranges[2].shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorSetDesc sets[2]{};
            sets[0].registerSpace = 1u;
            sets[0].ranges = &uavRange;
            sets[0].rangeNum = 1u;
            sets[1].registerSpace = 2u;
            sets[1].ranges = space2Ranges;
            sets[1].rangeNum = 3u;

            nri::PipelineLayoutDesc layoutDesc{};
            layoutDesc.rootRegisterSpace = 0u;
            layoutDesc.rootDescriptors = rootCBVs;
            layoutDesc.rootDescriptorNum = 2u;
            layoutDesc.descriptorSets = sets;
            layoutDesc.descriptorSetNum = 2u;
            layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
            return outLayout.Init(layoutDesc);
        };

        // Keep u8 (SimDispatchArgsBuffer) unbound in m_LayoutIndirectDispatch so D3D12 never sees UAV+ArgumentBuffer simultaneously.
        if (!buildLayout(9u, m_LayoutWriteArgs) || !buildLayout(8u, m_LayoutIndirectDispatch)) {
            return false;
        }

        auto& cache = RHIPipelineCache::Get();
        auto makeWriteComp = [&](const RHIShaderBytecode& cs) -> nri::Pipeline* {
            RHIComputePipelineDesc desc{};
            desc.Layout = &m_LayoutWriteArgs;
            desc.ComputeShader = cs;
            return cache.GetOrCreateComputePipeline(desc);
        };
        auto makeIndirectComp = [&](const RHIShaderBytecode& cs) -> nri::Pipeline* {
            RHIComputePipelineDesc desc{};
            desc.Layout = &m_LayoutIndirectDispatch;
            desc.ComputeShader = cs;
            return cache.GetOrCreateComputePipeline(desc);
        };

        m_InitPoolPipeline = makeWriteComp(m_InitPoolCS);
        m_PrepareTickPipeline = makeWriteComp(m_PrepareTickCS);
        m_ReserveSpawnPipeline = makeWriteComp(m_ReserveSpawnCS);
        m_UpdateAndCompactPipeline = makeIndirectComp(m_UpdateAndCompactCS);
        m_SpawnPipeline = makeIndirectComp(m_SpawnCS);
        m_FinalizeIndirectPipeline = makeIndirectComp(m_FinalizeIndirectCS);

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

        if (!m_DummyForceFieldBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(VFXGpuForceField), false, RHIMemoryLocation::HostUpload, "VFXSim_DummyForceField"))) {
            return false;
        }
        VFXGpuForceField zeroFF{};
        m_DummyForceFieldBuffer.UpdateData(&zeroFF, sizeof(zeroFF));

        if (!m_LutSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge))) {
            return false;
        }

        m_Slots.resize(kFrameSlotCount);
        for (uint32_t i = 0u; i < kFrameSlotCount; ++i) {
            auto& slot = m_Slots[i];
            if (!EnsureSlotParamsCapacity(slot, 16u) ||
                !EnsureSlotBridgeCapacity(slot, 64u) ||
                !EnsureSlotForceFieldsCapacity(slot, 16u) ||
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
            poolDesc.MaxDescriptorSets = kMaxInitialSlotUavSets * 2u + 8u;
            poolDesc.MaxStorageStructuredBuffers = kMaxInitialSlotUavSets * 17u;
            poolDesc.MaxStructuredBuffers = 32u;
            poolDesc.MaxTextures = 16u;
            poolDesc.MaxSamplers = 16u;
            poolDesc.DebugName = "VFXSimDescriptorPool_" + std::to_string(i);
            if (!slot.DescriptorPool.Init(poolDesc)) {
                return false;
            }
            slot.WriteArgsBridgeSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutWriteArgs, 1u);
            slot.IndirectBridgeSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutIndirectDispatch, 1u);
            if (!slot.WriteArgsBridgeSet || !slot.IndirectBridgeSet || !UpdateSlotSpace2Set(slot)) {
                return false;
            }
        }
        return true;
    }

    bool VFXSimulationPass::EnsureSlotDescriptorSets(FrameSlot& slot, uint32_t emitterCount) {
        if (emitterCount <= slot.WriteArgsUavSets.size() &&
            emitterCount <= slot.IndirectUavSets.size()) {
            return true;
        }
        const uint32_t needed = emitterCount;
        if (needed > kMaxInitialSlotUavSets) {
            slot.DescriptorPool.Shutdown();
            slot.WriteArgsUavSets.clear();
            slot.IndirectUavSets.clear();
            slot.CachedUavKeys.clear();
            slot.WriteArgsBridgeSet = nullptr;
            slot.IndirectBridgeSet = nullptr;

            const uint32_t setCap = NextPow2(needed + 8u, kMaxInitialSlotUavSets + 8u);
            RHIDescriptorPoolDesc poolDesc{};
            poolDesc.MaxDescriptorSets = setCap * 2u + 8u;
            poolDesc.MaxStorageStructuredBuffers = setCap * 17u;
            poolDesc.MaxStructuredBuffers = 32u;
            poolDesc.MaxTextures = 16u;
            poolDesc.MaxSamplers = 16u;
            poolDesc.DebugName = "VFXSimDescriptorPool_Expanded";
            if (!slot.DescriptorPool.Init(poolDesc)) {
                return false;
            }
            slot.WriteArgsBridgeSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutWriteArgs, 1u);
            slot.IndirectBridgeSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutIndirectDispatch, 1u);
            if (!slot.WriteArgsBridgeSet || !slot.IndirectBridgeSet || !UpdateSlotSpace2Set(slot)) {
                return false;
            }
        }

        while (slot.WriteArgsUavSets.size() < needed) {
            nri::DescriptorSet* wSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutWriteArgs, 0u);
            nri::DescriptorSet* iSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutIndirectDispatch, 0u);
            if (!wSet || !iSet) return false;
            slot.WriteArgsUavSets.push_back(wSet);
            slot.IndirectUavSets.push_back(iSet);
            slot.CachedUavKeys.push_back({});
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
        (void)UpdateSlotSpace2Set(slot);
        return true;
    }

    bool VFXSimulationPass::UpdateSlotSpace2Set(FrameSlot& slot) {
        nri::Descriptor* bridgeSrv = slot.BridgeSpawnBuffer.IsValid()
            ? slot.BridgeSpawnBuffer.GetSRV()
            : m_DummyBridgeBuffer.GetSRV();
        nri::Descriptor* ffSrv = slot.ForceFieldsBuffer.IsValid()
            ? slot.ForceFieldsBuffer.GetSRV()
            : m_DummyForceFieldBuffer.GetSRV();
        nri::Descriptor* lutSrv = slot.CurveLutTexture.IsValid()
            ? slot.CurveLutTexture.GetSRV()
            : (RHIMaterial::GetDefaultWhiteTexture() ? RHIMaterial::GetDefaultWhiteTexture()->GetSRV() : nullptr);
        nri::Descriptor* samplerDesc = m_LutSampler.GetNative();
        if (!bridgeSrv || !ffSrv || !lutSrv || !samplerDesc) {
            return false;
        }
        bool ok = true;
        if (slot.WriteArgsBridgeSet) {
            ok &= slot.DescriptorPool.UpdateBufferRange(slot.WriteArgsBridgeSet, 0u, 0u, { bridgeSrv, ffSrv });
            ok &= slot.DescriptorPool.UpdateTexture(slot.WriteArgsBridgeSet, 1u, 0u, lutSrv);
            ok &= slot.DescriptorPool.UpdateSampler(slot.WriteArgsBridgeSet, 2u, 0u, samplerDesc);
        }
        if (slot.IndirectBridgeSet) {
            ok &= slot.DescriptorPool.UpdateBufferRange(slot.IndirectBridgeSet, 0u, 0u, { bridgeSrv, ffSrv });
            ok &= slot.DescriptorPool.UpdateTexture(slot.IndirectBridgeSet, 1u, 0u, lutSrv);
            ok &= slot.DescriptorPool.UpdateSampler(slot.IndirectBridgeSet, 2u, 0u, samplerDesc);
        }
        return ok;
    }

    bool VFXSimulationPass::EnsureSlotForceFieldsCapacity(FrameSlot& slot, uint32_t fieldCount) {
        if (fieldCount <= slot.ForceFieldsCapacityCount && slot.ForceFieldsBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(fieldCount, 16u);
        slot.ForceFieldsBuffer.Shutdown();
        if (!slot.ForceFieldsBuffer.Init(RHIBufferDesc::Structured(
                newCap, sizeof(VFXGpuForceField), false, RHIMemoryLocation::HostUpload, "VFXSim_ForceFields"))) {
            slot.ForceFieldsCapacityCount = 0u;
            return false;
        }
        slot.ForceFieldsCapacityCount = newCap;
        (void)UpdateSlotSpace2Set(slot);
        return true;
    }

    bool VFXSimulationPass::EnsureSlotCurveLut(FrameSlot& slot, const RenderVFXSnapshot& vfx) {
        if (vfx.GpuCurveLutRowCount == 0u || vfx.GpuCurveLutWidth < 2u || vfx.GpuCurveLutRGBA16F.empty()) {
            slot.CurveLutNeedsUpload = false;
            return true;
        }
        if (slot.CurveLutTexture.IsValid() &&
            slot.UploadedCurveLutHash == vfx.GpuCurveLutHash &&
            slot.CurveLutWidth == vfx.GpuCurveLutWidth &&
            slot.CurveLutAllocRows >= vfx.GpuCurveLutRowCount) {
            slot.CurveLutNeedsUpload = false;
            return true;
        }

        const uint32_t width = vfx.GpuCurveLutWidth;
        const uint32_t rows = vfx.GpuCurveLutRowCount;
        const bool needNewTexture = !slot.CurveLutTexture.IsValid() ||
                                    slot.CurveLutWidth != width ||
                                    slot.CurveLutAllocRows < rows;
        if (needNewTexture) {
            const uint32_t allocRows = NextPow2(rows, 8u);
            if (slot.TrackedCurveLutBytes > 0ull) {
                MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXCurveLUTs, slot.TrackedCurveLutBytes);
                slot.TrackedCurveLutBytes = 0ull;
            }
            slot.CurveLutTexture.Shutdown();
            RHITextureDesc desc{};
            desc.Width = width;
            desc.Height = allocRows;
            desc.Format = RHITextureFormat::RGBA16_FLOAT;
            desc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
            desc.DebugName = "VFXSim_CurveLutRGBA16F";
            if (!slot.CurveLutTexture.Init(desc)) {
                slot.CurveLutWidth = 128u;
                slot.CurveLutAllocRows = 0u;
                slot.CurveLutUsedRows = 0u;
                slot.UploadedCurveLutHash = 0ull;
                slot.CurveLutNeedsUpload = false;
                return false;
            }
            slot.CurveLutWidth = width;
            slot.CurveLutAllocRows = allocRows;
            slot.TrackedCurveLutBytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(allocRows) * 8ull;
            MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::VFXCurveLUTs, slot.TrackedCurveLutBytes);
        }

        const uint32_t rawRowPitch = width * 8u;
        const uint32_t alignedRowPitch = (rawRowPitch + 511u) & ~511u;
        const uint64_t totalStagingBytes = static_cast<uint64_t>(alignedRowPitch) * static_cast<uint64_t>(rows);
        if (!slot.CurveLutStagingBuffer.IsValid() || slot.CurveLutStagingBuffer.GetSize() < totalStagingBytes) {
            slot.CurveLutStagingBuffer.Shutdown();
            RHIBufferDesc stDesc{};
            stDesc.Size = totalStagingBytes;
            stDesc.Usage = RHIBufferUsage::None;
            stDesc.MemoryLocation = RHIMemoryLocation::HostUpload;
            stDesc.DebugName = "VFXSim_CurveLutStaging";
            if (!slot.CurveLutStagingBuffer.Init(stDesc)) {
                return false;
            }
        }

        if (void* mapped = slot.CurveLutStagingBuffer.Map()) {
            auto* dstBase = static_cast<uint8_t*>(mapped);
            const auto* srcBase = reinterpret_cast<const uint8_t*>(vfx.GpuCurveLutRGBA16F.data());
            const size_t expectedSrcBytes = static_cast<size_t>(rawRowPitch) * static_cast<size_t>(rows);
            if (vfx.GpuCurveLutRGBA16F.size() * sizeof(uint16_t) >= expectedSrcBytes) {
                for (uint32_t y = 0u; y < rows; ++y) {
                    std::memcpy(dstBase + static_cast<size_t>(y) * alignedRowPitch,
                                srcBase + static_cast<size_t>(y) * rawRowPitch,
                                rawRowPitch);
                }
            }
            slot.CurveLutStagingBuffer.Unmap();
        } else {
            return false;
        }

        slot.CurveLutUsedRows = rows;
        slot.UploadedCurveLutHash = vfx.GpuCurveLutHash;
        slot.CurveLutNeedsUpload = true;
        return UpdateSlotSpace2Set(slot);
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
        // State(96) + FreeStack(4) + AliveA(4) + AliveB(4) + RenderParticle(64) = 172 B/particle + 116B headers
        return static_cast<uint64_t>(capacity) * 172ull + 116ull;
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

        RHIBufferDesc simArgDesc = RHIBufferDesc::Structured(
            16u, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXSim_SimDispatchArgs_" + tag);
        simArgDesc.Usage = simArgDesc.Usage | RHIBufferUsage::Argument;

        if (!pool.FreeCountBuffer.Init(freeCntDesc) ||
            !pool.CountersBuffer.Init(cntDesc) ||
            !pool.RenderParticlesBuffer.Init(renderDesc) ||
            !pool.IndirectArgsBuffer.Init(argDesc) ||
            !pool.SimDispatchArgsBuffer.Init(simArgDesc)) {
            DestroyPool(pool);
            return nullptr;
        }

        pool.BufferGeneration = m_NextBufferGeneration++;
        pool.TrackedTelemetryBytes = ComputePoolBytes(pool.Capacity);
        if (pool.TrackedTelemetryBytes > 0ull) {
            MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::VFXPools, pool.TrackedTelemetryBytes);
        }

        auto [inserted, ok] = m_Pools.emplace(poolKey, std::move(pool));
        return ok ? &inserted->second : nullptr;
    }

    void VFXSimulationPass::DestroyPool(GpuPool& pool) {
        if (pool.TrackedTelemetryBytes > 0ull) {
            MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXPools, pool.TrackedTelemetryBytes);
            pool.TrackedTelemetryBytes = 0ull;
        }
        pool.StateBuffer.Shutdown();
        pool.FreeStackBuffer.Shutdown();
        pool.FreeCountBuffer.Shutdown();
        pool.AliveABuffer.Shutdown();
        pool.AliveBBuffer.Shutdown();
        pool.CountersBuffer.Shutdown();
        pool.RenderParticlesBuffer.Shutdown();
        pool.IndirectArgsBuffer.Shutdown();
        pool.SimDispatchArgsBuffer.Shutdown();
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
        uint32_t totalCbSlices = stepCount;
        for (uint32_t idx = 0u; idx < stepCount; ++idx) {
            totalCbSlices += std::min<uint32_t>(world.VFX.GpuEmitters[idx].PrewarmTickCount, 600u);
        }
        if (!EnsureSlotParamsCapacity(slot, totalCbSlices) ||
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
        if (!world.VFX.GpuForceFields.empty()) {
            if (!EnsureSlotForceFieldsCapacity(slot, static_cast<uint32_t>(world.VFX.GpuForceFields.size()))) {
                return false;
            }
            if (!slot.ForceFieldsBuffer.UpdateData(
                    world.VFX.GpuForceFields.data(),
                    world.VFX.GpuForceFields.size() * sizeof(VFXGpuForceField))) {
                return false;
            }
        }
        if (!EnsureSlotCurveLut(slot, world.VFX)) {
            return false;
        }

        const uint32_t paramsStride = static_cast<uint32_t>(sizeof(VFXGpuUberParams));
        m_ScratchCBBytes.resize(static_cast<size_t>(totalCbSlices) * paramsStride);
        std::fill(m_ScratchCBBytes.begin(), m_ScratchCBBytes.end(), static_cast<uint8_t>(0u));
        uint32_t nextExtraSliceIndex = stepCount;
        const bool hasOrigin = world.VFX.HasViewOriginD || world.HasViewOrigin;
        const glm::dvec3 currentOriginD = world.VFX.HasViewOriginD
            ? world.VFX.ViewOriginD
            : (world.HasViewOrigin ? world.ViewOriginD : glm::dvec3(0.0));

        m_PreparedSteps.reserve(stepCount);
        for (uint32_t idx = 0u; idx < stepCount; ++idx) {
            const auto& src = world.VFX.GpuEmitters[idx];
            GpuPool* pool = AcquireOrResizePool(src.PersistentPoolKey, src.PoolCapacity, src.ResetPool);
            if (!pool) {
                return false;
            }

            const FrameSlot::CachedUavKey wantKey{ pool->PoolKey, pool->BufferGeneration };
            if (slot.CachedUavKeys[idx] != wantKey) {
                if (!slot.DescriptorPool.UpdateBufferRange(slot.WriteArgsUavSets[idx], 0u, 0u, {
                        pool->StateBuffer.GetUAV(),
                        pool->FreeStackBuffer.GetUAV(),
                        pool->FreeCountBuffer.GetUAV(),
                        pool->AliveABuffer.GetUAV(),
                        pool->AliveBBuffer.GetUAV(),
                        pool->CountersBuffer.GetUAV(),
                        pool->RenderParticlesBuffer.GetUAV(),
                        pool->IndirectArgsBuffer.GetUAV(),
                        pool->SimDispatchArgsBuffer.GetUAV()
                    }) ||
                    !slot.DescriptorPool.UpdateBufferRange(slot.IndirectUavSets[idx], 0u, 0u, {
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
                slot.CachedUavKeys[idx] = wantKey;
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
            step.PrewarmTickCount = step.NeedsInit ? std::min<uint32_t>(src.PrewarmTickCount, 600u) : 0u;
            step.PrewarmStepDt = std::max(src.PrewarmStepDt, 1e-4f);
            step.NeedsSimulate = step.NeedsInit ||
                                 (step.PrewarmTickCount > 0u) ||
                                 (src.SimulateStep && src.LogicalTickID != pool->LastSimulatedLogicalTickID);
            step.Params = src.Params;
            step.Params.CountsAndSeed.x = pool->Capacity;
            step.Params.BridgeSliceAndReserved.x = step.BridgeSpawnOffset;

            if (hasOrigin && pool->HasLastViewOriginD && !step.NeedsInit && (src.Params.FlagsAndBridge.x == 0u)) {
                const glm::dvec3 deltaD = currentOriginD - pool->LastViewOriginD;
                if (glm::dot(deltaD, deltaD) > 1e-12) {
                    step.Params.LwcOriginShiftAndBuoyancy.x = static_cast<float>(-deltaD.x);
                    step.Params.LwcOriginShiftAndBuoyancy.y = static_cast<float>(-deltaD.y);
                    step.Params.LwcOriginShiftAndBuoyancy.z = static_cast<float>(-deltaD.z);
                    if (!step.NeedsSimulate) {
                        step.NeedsSimulate = true;
                        step.Params.TimeAndDrag.x = 0.0f;
                        step.Params.CountsAndSeed.y = 0u;
                        step.PendingRateSpawns = 0u;
                        step.Params.FlagsAndBridge.z = 0u;
                        step.BridgeSpawnCount = 0u;
                    }
                }
            }
            if (step.NeedsInit || step.NeedsSimulate) {
                pool->LastViewOriginD = currentOriginD;
                pool->HasLastViewOriginD = hasOrigin;
            }
            if (slot.CurveLutTexture.IsValid()) {
                step.Params.CurveLutMeta.x = slot.CurveLutWidth;
                step.Params.CurveLutMeta.y = slot.CurveLutAllocRows;
            } else {
                step.Params.CurveLutMeta.x = 128u;
                step.Params.CurveLutMeta.y = 1u;
            }

            if (src.BatchIndex < world.VFX.Batches.size()) {
                const auto& batch = world.VFX.Batches[src.BatchIndex];
                if (batch.GeometryMode == VFXGeometryMode::Mesh && batch.MeshView && batch.MeshView->IsValid()) {
                    step.Params.IndirectAndFlipbook.x = batch.MeshView->GetIndexCount();
                } else {
                    step.Params.IndirectAndFlipbook.x = 6u;
                }
            }

            std::memcpy(m_ScratchCBBytes.data() + step.ParamsCBOffsetBytes, &step.Params, sizeof(VFXGpuUberParams));
            if (step.PrewarmTickCount > 0u) {
                step.PrewarmCBBaseOffsetBytes = nextExtraSliceIndex * paramsStride;
                step.PrewarmTickSpawns.resize(step.PrewarmTickCount, 0u);
                float preAccum = 0.0f;
                for (uint32_t pt = 0u; pt < step.PrewarmTickCount; ++pt) {
                    VFXGpuUberParams preParams = step.Params;
                    preParams.TimeAndDrag.x = step.PrewarmStepDt;
                    preParams.TimeAndDrag.y = static_cast<float>(pt + 1u) * step.PrewarmStepDt;
                    preAccum += std::max(0.0f, preParams.TimeAndDrag.w) * step.PrewarmStepDt;
                    const uint32_t preSpawns = static_cast<uint32_t>(std::floor(preAccum));
                    preAccum -= static_cast<float>(preSpawns);
                    preParams.CountsAndSeed.y = preSpawns;
                    preParams.FlagsAndBridge.z = 0u;
                    preParams.FlagsAndBridge.w &= ~4u;
                    preParams.PrevEmitterPosAndDistance.w = 0.0f;
                    preParams.LwcOriginShiftAndBuoyancy.x = 0.0f;
                    preParams.LwcOriginShiftAndBuoyancy.y = 0.0f;
                    preParams.LwcOriginShiftAndBuoyancy.z = 0.0f;
                    step.PrewarmTickSpawns[pt] = preSpawns;
                    const size_t sliceOffset = static_cast<size_t>(step.PrewarmCBBaseOffsetBytes) +
                                               static_cast<size_t>(pt) * paramsStride;
                    std::memcpy(m_ScratchCBBytes.data() + sliceOffset, &preParams, sizeof(VFXGpuUberParams));
                }
                nextExtraSliceIndex += step.PrewarmTickCount;
            }
            m_PreparedSteps.push_back(step);
        }

        if (!slot.ParamsCBVBuffer.UpdateData(m_ScratchCBBytes.data(), m_ScratchCBBytes.size())) {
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

} // namespace Kite::Passes
