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

        static constexpr uint32_t kEventRingMaxChannels = 64u;
        static constexpr uint32_t kEventRingEventsPerChannel = 256u;

        for (auto& slot : m_Slots) {
            if (slot.TrackedCurveLutBytes > 0ull) {
                MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXCurveLUTs, slot.TrackedCurveLutBytes);
                slot.TrackedCurveLutBytes = 0ull;
            }
            slot.DescriptorPool.Shutdown();
            slot.ParamsCBVBuffer.Shutdown();
            slot.RibbonParamsCBVBuffer.Shutdown();
            slot.WindCB.Shutdown();
            slot.FrameSimCB.Shutdown();
            slot.BridgeSpawnBuffer.Shutdown();
            slot.ForceFieldsBuffer.Shutdown();
            slot.CollidersBuffer.Shutdown();
            slot.CurveLutStagingBuffer.Shutdown();
            slot.CurveLutTexture.Shutdown();
            slot.BoundPrevDepthTexture = nullptr;
            slot.AsyncCountersReadbackBuffer.Shutdown();
            slot.WriteArgsBridgeSet = nullptr;
            slot.IndirectBridgeSet = nullptr;
            slot.IndirectBridgeSets.clear();
            slot.WriteArgsUavSets.clear();
            slot.IndirectUavSets.clear();
            slot.RibbonUavSets.clear();
            slot.CachedUavKeys.clear();
            slot.CachedRibbonUavKeys.clear();
            slot.AsyncReadbackPoolKeys.clear();
            slot.AsyncReadbackCapacities.clear();
            slot.ParamsCapacityCount = 0u;
            slot.RibbonParamsCapacityCount = 0u;
            slot.BridgeCapacityCount = 0u;
            slot.ForceFieldsCapacityCount = 0u;
            slot.CollidersCapacityCount = 0u;
            slot.CurveLutWidth = 128u;
            slot.CurveLutAllocRows = 0u;
            slot.CurveLutUsedRows = 0u;
            slot.UploadedCurveLutHash = 0ull;
            slot.CurveLutNeedsUpload = false;
            slot.AsyncReadbackCapacityCount = 0u;
            slot.AsyncReadbackPending = false;
        }
        m_Slots.clear();
        m_FallbackDepthHistory.clear();
        for (auto& [hash, entry] : m_VectorFieldCache) {
            if (entry.TrackedBytes > 0ull) {
                MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXVectorFields, entry.TrackedBytes);
                entry.TrackedBytes = 0ull;
            }
            entry.Texture.Shutdown();
        }
        m_VectorFieldCache.clear();
        for (auto& [hash, entry] : m_MeshSurfaceCache) {
            if (entry.TrackedBytes > 0ull) {
                MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXPools, entry.TrackedBytes);
                entry.TrackedBytes = 0ull;
            }
            entry.AliasBuffer.Shutdown();
            entry.VertexBuffer.Shutdown();
        }
        m_MeshSurfaceCache.clear();
        m_FrameBridgeBindings.clear();
        m_BoundSkinningLeases.clear();
        for (auto& slot : m_Slots) {
            slot.SkinningSet = nullptr;
        }
        m_DepthCopyStage.SetFrameInputs({});
        m_ScratchCBBytes.clear();
        m_ScratchRibbonCBBytes.clear();
        m_DummyBridgeBuffer.Shutdown();
        m_DummyForceFieldBuffer.Shutdown();
        m_DummyColliderBuffer.Shutdown();
        m_DummyEventRingBuffer.Shutdown();
        m_DummyMeshAliasBuffer.Shutdown();
        m_DummyMeshVertexBuffer.Shutdown();
        m_DummySkeletalVertexBuffer.Shutdown();
        m_DummySkinPaletteBuffer.Shutdown();
        m_DummyMorphDeltaBuffer.Shutdown();
        m_DummyMorphWeightBuffer.Shutdown();
        m_EventRingA.Shutdown();
        m_EventRingB.Shutdown();
        m_CurrEventRing.Shutdown();
        m_EventCounters.Shutdown();
        m_DummyDepthStaging.Shutdown();
        m_DummyDepthTexture.Shutdown();
        m_DummyDepthUploaded = false;
        m_DummyVectorField3D.Shutdown();
        m_LutSampler.Shutdown();
        m_DepthPointSampler.Shutdown();
        m_WrapSampler.Shutdown();
        m_EventRingParity = 0u;
        m_EventRingInitialized = false;
        (void)kEventRingMaxChannels;
        (void)kEventRingEventsPerChannel;

        m_PrepareEventRingPipeline = nullptr;
        m_InitPoolPipeline = nullptr;
        m_PrepareTickPipeline = nullptr;
        m_UpdateAndCompactPipeline = nullptr;
        m_ReserveSpawnPipeline = nullptr;
        m_SpawnPipeline = nullptr;
        m_FinalizeIndirectPipeline = nullptr;
        m_InitRibbonTrailsPipeline = nullptr;
        m_PrepareRibbonTickPipeline = nullptr;
        m_UpdateRibbonTrailsAndBuildPipeline = nullptr;
        m_FinalizeRibbonIndirectPipeline = nullptr;
        m_LayoutWriteArgs.Shutdown();
        m_LayoutIndirectDispatch.Shutdown();
        m_LayoutRibbonBuild.Shutdown();
        m_LastFrameBarrierCount = 0u;
        m_LastFrameDispatchCount = 0u;

        m_PrepareEventRingCS = {};
        m_InitPoolCS = {};
        m_PrepareTickCS = {};
        m_UpdateAndCompactCS = {};
        m_ReserveSpawnCS = {};
        m_SpawnCS = {};
        m_FinalizeIndirectCS = {};
        m_InitRibbonTrailsCS = {};
        m_PrepareRibbonTickCS = {};
        m_UpdateRibbonTrailsAndBuildCS = {};
        m_FinalizeRibbonIndirectCS = {};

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

        if (!CompileSceneShaderEntry(device, shaderSource, shaderPath, "PrepareEventRingCS", RHIShaderStage::Compute, m_PrepareEventRingCS, "VFXSimulation PrepareEventRingCS") ||
            !CompileSceneShaderEntry(device, shaderSource, shaderPath, "InitPoolCS", RHIShaderStage::Compute, m_InitPoolCS, "VFXSimulation InitPoolCS") ||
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

            nri::DescriptorRangeDesc space2Ranges[6]{};
            space2Ranges[0].baseRegisterIndex = 0u;
            space2Ranges[0].descriptorNum = 4u; // t0..t3 = BridgeSpawns, ForceFields, Colliders, PrevEventRing
            space2Ranges[0].descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
            space2Ranges[0].shaderStages = nri::StageBits::COMPUTE_SHADER;
            space2Ranges[1].baseRegisterIndex = 4u;
            space2Ranges[1].descriptorNum = 3u; // t4 = CurveLutAtlas, t5 = PrevSceneDepth, t6 = VectorField3D
            space2Ranges[1].descriptorType = nri::DescriptorType::TEXTURE;
            space2Ranges[1].shaderStages = nri::StageBits::COMPUTE_SHADER;
            space2Ranges[2].baseRegisterIndex = 8u;
            space2Ranges[2].descriptorNum = 1u; // b8 = VFXGpuFrameSimCB
            space2Ranges[2].descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
            space2Ranges[2].shaderStages = nri::StageBits::COMPUTE_SHADER;
            space2Ranges[3].baseRegisterIndex = 0u;
            space2Ranges[3].descriptorNum = 3u; // s0 = Linear Clamp, s1 = Point Clamp, s2 = Linear Wrap
            space2Ranges[3].descriptorType = nri::DescriptorType::SAMPLER;
            space2Ranges[3].shaderStages = nri::StageBits::COMPUTE_SHADER;
            space2Ranges[4].baseRegisterIndex = 10u;
            space2Ranges[4].descriptorNum = 3u; // u10..u12 = CurrEventRing, NextEventRing, EventCounters
            space2Ranges[4].descriptorType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
            space2Ranges[4].shaderStages = nri::StageBits::COMPUTE_SHADER;
            space2Ranges[5].baseRegisterIndex = 13u;
            space2Ranges[5].descriptorNum = 3u; // t13..t15 = MeshSurfaceAlias, MeshSurfaceVertices, SkeletalSourceVertices
            space2Ranges[5].descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
            space2Ranges[5].shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorRangeDesc space6Range{};
            space6Range.baseRegisterIndex = 0u;
            space6Range.descriptorNum = 3u; // t0..t2 = g_SkinBonePalette, g_MorphDeltaArena, g_MorphActiveWeights
            space6Range.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
            space6Range.shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorSetDesc sets[3]{};
            sets[0].registerSpace = 1u;
            sets[0].ranges = &uavRange;
            sets[0].rangeNum = 1u;
            sets[1].registerSpace = 2u;
            sets[1].ranges = space2Ranges;
            sets[1].rangeNum = 6u;
            sets[2].registerSpace = 6u;
            sets[2].ranges = &space6Range;
            sets[2].rangeNum = 1u;

            nri::PipelineLayoutDesc layoutDesc{};
            layoutDesc.rootRegisterSpace = 0u;
            layoutDesc.rootDescriptors = rootCBVs;
            layoutDesc.rootDescriptorNum = 2u;
            layoutDesc.descriptorSets = sets;
            layoutDesc.descriptorSetNum = 3u;
            layoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
            return outLayout.Init(layoutDesc);
        };

        // Keep u8 (SimDispatchArgsBuffer) unbound in m_LayoutIndirectDispatch so D3D12 never sees UAV+ArgumentBuffer simultaneously.
        if (!buildLayout(9u, m_LayoutWriteArgs) || !buildLayout(8u, m_LayoutIndirectDispatch)) {
            return false;
        }

        // Ribbon synthesis compute layout: RootCBV (b0, space0) + 8 storage structured buffers (u0..u7, space1)
        {
            nri::RootDescriptorDesc ribbonCBV{};
            ribbonCBV.registerIndex = 0u;
            ribbonCBV.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
            ribbonCBV.shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorRangeDesc ribUavRange{};
            ribUavRange.baseRegisterIndex = 0u;
            ribUavRange.descriptorNum = 8u;
            ribUavRange.descriptorType = nri::DescriptorType::STORAGE_STRUCTURED_BUFFER;
            ribUavRange.shaderStages = nri::StageBits::COMPUTE_SHADER;

            nri::DescriptorSetDesc ribSet{};
            ribSet.registerSpace = 1u;
            ribSet.ranges = &ribUavRange;
            ribSet.rangeNum = 1u;

            nri::PipelineLayoutDesc ribLayoutDesc{};
            ribLayoutDesc.rootRegisterSpace = 0u;
            ribLayoutDesc.rootDescriptors = &ribbonCBV;
            ribLayoutDesc.rootDescriptorNum = 1u;
            ribLayoutDesc.descriptorSets = &ribSet;
            ribLayoutDesc.descriptorSetNum = 1u;
            ribLayoutDesc.shaderStages = nri::StageBits::COMPUTE_SHADER;
            if (!m_LayoutRibbonBuild.Init(ribLayoutDesc)) {
                return false;
            }
        }

        std::filesystem::path ribbonShaderPath;
        std::string ribbonShaderSource;
        if (!LoadSceneShaderSource("VFXGpuRibbonCS.hlsl", ribbonShaderPath, ribbonShaderSource, "VFXSimulationPass")) {
            return false;
        }
        if (!CompileSceneShaderEntry(device, ribbonShaderSource, ribbonShaderPath, "InitRibbonTrailsCS", RHIShaderStage::Compute, m_InitRibbonTrailsCS, "VFXSimulation InitRibbonTrailsCS") ||
            !CompileSceneShaderEntry(device, ribbonShaderSource, ribbonShaderPath, "PrepareRibbonTickCS", RHIShaderStage::Compute, m_PrepareRibbonTickCS, "VFXSimulation PrepareRibbonTickCS") ||
            !CompileSceneShaderEntry(device, ribbonShaderSource, ribbonShaderPath, "UpdateRibbonTrailsAndBuildCS", RHIShaderStage::Compute, m_UpdateRibbonTrailsAndBuildCS, "VFXSimulation UpdateRibbonTrailsAndBuildCS") ||
            !CompileSceneShaderEntry(device, ribbonShaderSource, ribbonShaderPath, "FinalizeRibbonIndirectCS", RHIShaderStage::Compute, m_FinalizeRibbonIndirectCS, "VFXSimulation FinalizeRibbonIndirectCS")) {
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
        auto makeRibbonComp = [&](const RHIShaderBytecode& cs) -> nri::Pipeline* {
            RHIComputePipelineDesc desc{};
            desc.Layout = &m_LayoutRibbonBuild;
            desc.ComputeShader = cs;
            return cache.GetOrCreateComputePipeline(desc);
        };

        m_PrepareEventRingPipeline = makeWriteComp(m_PrepareEventRingCS);
        m_InitPoolPipeline = makeWriteComp(m_InitPoolCS);
        m_PrepareTickPipeline = makeWriteComp(m_PrepareTickCS);
        m_ReserveSpawnPipeline = makeWriteComp(m_ReserveSpawnCS);
        m_UpdateAndCompactPipeline = makeIndirectComp(m_UpdateAndCompactCS);
        m_SpawnPipeline = makeIndirectComp(m_SpawnCS);
        m_FinalizeIndirectPipeline = makeIndirectComp(m_FinalizeIndirectCS);
        m_InitRibbonTrailsPipeline = makeRibbonComp(m_InitRibbonTrailsCS);
        m_PrepareRibbonTickPipeline = makeRibbonComp(m_PrepareRibbonTickCS);
        m_UpdateRibbonTrailsAndBuildPipeline = makeRibbonComp(m_UpdateRibbonTrailsAndBuildCS);
        m_FinalizeRibbonIndirectPipeline = makeRibbonComp(m_FinalizeRibbonIndirectCS);

        return m_PrepareEventRingPipeline && m_InitPoolPipeline && m_PrepareTickPipeline &&
               m_UpdateAndCompactPipeline && m_ReserveSpawnPipeline && m_SpawnPipeline &&
               m_FinalizeIndirectPipeline &&
               m_InitRibbonTrailsPipeline && m_PrepareRibbonTickPipeline &&
               m_UpdateRibbonTrailsAndBuildPipeline && m_FinalizeRibbonIndirectPipeline;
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

        if (!m_DummyColliderBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(VFXGpuCollider), false, RHIMemoryLocation::HostUpload, "VFXSim_DummyCollider"))) {
            return false;
        }
        VFXGpuCollider zeroCollider{};
        m_DummyColliderBuffer.UpdateData(&zeroCollider, sizeof(zeroCollider));

        if (!m_DummyEventRingBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(VFXGpuEventRecord), false, RHIMemoryLocation::HostUpload, "VFXSim_DummyEventRing"))) {
            return false;
        }
        VFXGpuEventRecord zeroEv{};
        m_DummyEventRingBuffer.UpdateData(&zeroEv, sizeof(zeroEv));

        if (!m_DummyMeshAliasBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(VFXGpuMeshAliasEntry), false, RHIMemoryLocation::HostUpload, "VFXSim_DummyMeshAlias")) ||
            !m_DummyMeshVertexBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(VFXGpuMeshSurfaceVertex), false, RHIMemoryLocation::HostUpload, "VFXSim_DummyMeshVert")) ||
            !m_DummySkeletalVertexBuffer.Init(RHIBufferDesc::Structured(
                1u, 48u, false, RHIMemoryLocation::HostUpload, "VFXSim_DummySkelVert")) ||
            !m_DummySkinPaletteBuffer.Init(RHIBufferDesc::Structured(
                3u, sizeof(glm::vec4), false, RHIMemoryLocation::HostUpload, "VFXSim_DummySkinPal")) ||
            !m_DummyMorphDeltaBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(RHIMorphCSRDelta), false, RHIMemoryLocation::HostUpload, "VFXSim_DummyMorphDelta")) ||
            !m_DummyMorphWeightBuffer.Init(RHIBufferDesc::Structured(
                1u, sizeof(RHIMorphActiveWeight), false, RHIMemoryLocation::HostUpload, "VFXSim_DummyMorphWt"))) {
            return false;
        }
        {
            const VFXGpuMeshAliasEntry zeroAlias{};
            const VFXGpuMeshSurfaceVertex zeroVert{};
            const std::array<uint8_t, 48> zeroSkelVert{};
            const std::array<glm::vec4, 3> idRows{
                glm::vec4(1.0f, 0.0f, 0.0f, 0.0f),
                glm::vec4(0.0f, 1.0f, 0.0f, 0.0f),
                glm::vec4(0.0f, 0.0f, 1.0f, 0.0f)
            };
            const RHIMorphCSRDelta zeroDelta{};
            const RHIMorphActiveWeight zeroWt{};
            m_DummyMeshAliasBuffer.UpdateData(&zeroAlias, sizeof(zeroAlias));
            m_DummyMeshVertexBuffer.UpdateData(&zeroVert, sizeof(zeroVert));
            m_DummySkeletalVertexBuffer.UpdateData(zeroSkelVert.data(), zeroSkelVert.size());
            m_DummySkinPaletteBuffer.UpdateData(idRows.data(), sizeof(idRows));
            m_DummyMorphDeltaBuffer.UpdateData(&zeroDelta, sizeof(zeroDelta));
            m_DummyMorphWeightBuffer.UpdateData(&zeroWt, sizeof(zeroWt));
        }

        constexpr uint32_t eventRingCapacity = 64u * 256u;
        if (!m_EventRingA.Init(RHIBufferDesc::Structured(
                eventRingCapacity, sizeof(VFXGpuEventRecord), true, RHIMemoryLocation::Device, "VFXSim_EventRingA")) ||
            !m_EventRingB.Init(RHIBufferDesc::Structured(
                eventRingCapacity, sizeof(VFXGpuEventRecord), true, RHIMemoryLocation::Device, "VFXSim_EventRingB")) ||
            !m_CurrEventRing.Init(RHIBufferDesc::Structured(
                eventRingCapacity, sizeof(VFXGpuEventRecord), true, RHIMemoryLocation::Device, "VFXSim_CurrEventRing")) ||
            !m_EventCounters.Init(RHIBufferDesc::Structured(
                192u, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXSim_EventCounters"))) {
            return false;
        }

        {
            RHITextureDesc dummyDepthDesc{};
            dummyDepthDesc.Width = 1u;
            dummyDepthDesc.Height = 1u;
            dummyDepthDesc.Format = RHITextureFormat::R32_FLOAT;
            dummyDepthDesc.Usage = RHITextureUsage::ShaderResource | RHITextureUsage::CopyDest;
            dummyDepthDesc.DebugName = "VFXSim_DummyDepth";
            if (!m_DummyDepthTexture.Init(dummyDepthDesc)) {
                return false;
            }
            RHIBufferDesc stDesc{};
            stDesc.Size = 512u;
            stDesc.Usage = RHIBufferUsage::None;
            stDesc.MemoryLocation = RHIMemoryLocation::HostUpload;
            stDesc.DebugName = "VFXSim_DummyDepthStaging";
            if (!m_DummyDepthStaging.Init(stDesc)) {
                return false;
            }
            std::array<uint8_t, 512> zeroDepth{};
            m_DummyDepthStaging.UpdateData(zeroDepth.data(), zeroDepth.size());
            m_DummyDepthUploaded = false;
        }

        {
            const auto vfDesc = RHITextureDesc::Volume3D(1u, 1u, 1u, RHITextureFormat::RGBA16_FLOAT, "VFXSim_DummyVectorField3D");
            if (!m_DummyVectorField3D.Init(vfDesc)) {
                return false;
            }
            const std::array<uint16_t, 4> zeroHalf{};
            if (!m_DummyVectorField3D.UploadVolume3D(zeroHalf.data(), sizeof(zeroHalf), nri::StageBits::COMPUTE_SHADER)) {
                return false;
            }
        }

        if (!m_LutSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::ClampToEdge)) ||
            !m_DepthPointSampler.Init(RHISamplerDesc::Point(RHIAddressMode::ClampToEdge)) ||
            !m_WrapSampler.Init(RHISamplerDesc::Bilinear(RHIAddressMode::Repeat))) {
            return false;
        }

        m_Slots.resize(kFrameSlotCount);
        for (uint32_t i = 0u; i < kFrameSlotCount; ++i) {
            auto& slot = m_Slots[i];
            if (!EnsureSlotParamsCapacity(slot, 16u) ||
                !EnsureSlotRibbonParamsCapacity(slot, 8u) ||
                !EnsureSlotBridgeCapacity(slot, 64u) ||
                !EnsureSlotForceFieldsCapacity(slot, 16u) ||
                !EnsureSlotCollidersCapacity(slot, 32u) ||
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
            if (!slot.FrameSimCB.Init(RHIBufferDesc::Constant(
                    sizeof(VFXGpuFrameSimCB),
                    RHIMemoryLocation::HostUpload,
                    "VFXSim_FrameSimCB_" + std::to_string(i)))) {
                return false;
            }
            {
                VFXGpuFrameSimCB initFrameCB{};
                if (!slot.FrameSimCB.UpdateData(&initFrameCB, sizeof(initFrameCB))) {
                    return false;
                }
            }
            RHIDescriptorPoolDesc poolDesc{};
            poolDesc.MaxDescriptorSets = kMaxInitialSlotUavSets * 3u + 32u;
            poolDesc.MaxConstantBuffers = 24u;
            poolDesc.MaxStorageStructuredBuffers = kMaxInitialSlotUavSets * 25u + 64u;
            poolDesc.MaxStructuredBuffers = 256u;
            poolDesc.MaxTextures = 64u;
            poolDesc.MaxSamplers = 48u;
            poolDesc.DebugName = "VFXSimDescriptorPool_" + std::to_string(i);
            if (!slot.DescriptorPool.Init(poolDesc)) {
                return false;
            }
            slot.WriteArgsBridgeSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutWriteArgs, 1u);
            slot.IndirectBridgeSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutIndirectDispatch, 1u);
            slot.SkinningSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutIndirectDispatch, 2u);
            slot.IndirectBridgeSets.clear();
            if (slot.IndirectBridgeSet) slot.IndirectBridgeSets.push_back(slot.IndirectBridgeSet);
            if (!slot.WriteArgsBridgeSet || !slot.IndirectBridgeSet || !slot.SkinningSet ||
                !UpdateSlotSpace2Set(slot) || !UpdateSlotSkinningSet(slot, {})) {
                return false;
            }
        }
        return true;
    }

    bool VFXSimulationPass::EnsureSlotDescriptorSets(FrameSlot& slot, uint32_t emitterCount, uint32_t bridgeSetCount) {
        const uint32_t wantBridgeSets = std::max(1u, bridgeSetCount);
        if (emitterCount <= slot.WriteArgsUavSets.size() &&
            emitterCount <= slot.IndirectUavSets.size() &&
            emitterCount <= slot.RibbonUavSets.size() &&
            wantBridgeSets <= slot.IndirectBridgeSets.size()) {
            return true;
        }
        const uint32_t needed = emitterCount;
        const bool poolNeedsRebuild =
            (needed > kMaxInitialSlotUavSets && needed > slot.WriteArgsUavSets.size()) ||
            (wantBridgeSets > 8u && wantBridgeSets > slot.IndirectBridgeSets.size());
        if (poolNeedsRebuild) {
            slot.DescriptorPool.Shutdown();
            slot.WriteArgsUavSets.clear();
            slot.IndirectUavSets.clear();
            slot.RibbonUavSets.clear();
            slot.CachedUavKeys.clear();
            slot.CachedRibbonUavKeys.clear();
            slot.WriteArgsBridgeSet = nullptr;
            slot.IndirectBridgeSet = nullptr;
            slot.SkinningSet = nullptr;
            slot.IndirectBridgeSets.clear();

            const uint32_t setCap = NextPow2(std::max(needed, static_cast<uint32_t>(slot.WriteArgsUavSets.size())) + 8u, kMaxInitialSlotUavSets + 8u);
            const uint32_t brCap = NextPow2(wantBridgeSets + 4u, 8u);
            RHIDescriptorPoolDesc poolDesc{};
            poolDesc.MaxDescriptorSets = setCap * 3u + brCap + 16u;
            poolDesc.MaxConstantBuffers = brCap + 16u;
            poolDesc.MaxStorageStructuredBuffers = setCap * 25u + brCap * 4u + 32u;
            poolDesc.MaxStructuredBuffers = brCap * 9u + 64u;
            poolDesc.MaxTextures = brCap * 4u + 16u;
            poolDesc.MaxSamplers = brCap * 4u + 16u;
            poolDesc.DebugName = "VFXSimDescriptorPool_Expanded";
            if (!slot.DescriptorPool.Init(poolDesc)) {
                return false;
            }
            slot.WriteArgsBridgeSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutWriteArgs, 1u);
            slot.IndirectBridgeSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutIndirectDispatch, 1u);
            slot.SkinningSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutIndirectDispatch, 2u);
            if (!slot.WriteArgsBridgeSet || !slot.IndirectBridgeSet || !slot.SkinningSet) {
                return false;
            }
            slot.IndirectBridgeSets.push_back(slot.IndirectBridgeSet);
            if (!UpdateSlotSpace2Set(slot) || !UpdateSlotSkinningSet(slot, {})) {
                return false;
            }
        }

        while (slot.IndirectBridgeSets.size() < wantBridgeSets) {
            nri::DescriptorSet* bSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutIndirectDispatch, 1u);
            if (!bSet) return false;
            slot.IndirectBridgeSets.push_back(bSet);
        }

        while (slot.WriteArgsUavSets.size() < needed) {
            nri::DescriptorSet* wSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutWriteArgs, 0u);
            nri::DescriptorSet* iSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutIndirectDispatch, 0u);
            nri::DescriptorSet* rSet = slot.DescriptorPool.AllocateDescriptorSet(m_LayoutRibbonBuild, 0u);
            if (!wSet || !iSet || !rSet) return false;
            slot.WriteArgsUavSets.push_back(wSet);
            slot.IndirectUavSets.push_back(iSet);
            slot.RibbonUavSets.push_back(rSet);
            slot.CachedUavKeys.push_back({});
            slot.CachedRibbonUavKeys.push_back({});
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

    bool VFXSimulationPass::EnsureSlotRibbonParamsCapacity(FrameSlot& slot, uint32_t ribbonEmitterCount) {
        if (ribbonEmitterCount <= slot.RibbonParamsCapacityCount && slot.RibbonParamsCBVBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(ribbonEmitterCount, 8u);
        slot.RibbonParamsCBVBuffer.Shutdown();
        if (!slot.RibbonParamsCBVBuffer.Init(RHIBufferDesc::DynamicConstantPool(
                newCap, sizeof(VFXGpuRibbonParams), RHIMemoryLocation::HostUpload, "VFXSim_RibbonParamsCBV"))) {
            slot.RibbonParamsCapacityCount = 0u;
            return false;
        }
        slot.RibbonParamsCapacityCount = newCap;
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
        nri::Descriptor* colSrv = slot.CollidersBuffer.IsValid()
            ? slot.CollidersBuffer.GetSRV()
            : m_DummyColliderBuffer.GetSRV();
        const RHIBuffer& prevEvBuf = (m_EventRingParity == 0u) ? m_EventRingA : m_EventRingB;
        const RHIBuffer& nextEvBuf = (m_EventRingParity == 0u) ? m_EventRingB : m_EventRingA;
        nri::Descriptor* prevEvSrv = prevEvBuf.IsValid() ? prevEvBuf.GetSRV() : m_DummyEventRingBuffer.GetSRV();
        nri::Descriptor* lutSrv = slot.CurveLutTexture.IsValid()
            ? slot.CurveLutTexture.GetSRV()
            : (RHIMaterial::GetDefaultWhiteTexture() ? RHIMaterial::GetDefaultWhiteTexture()->GetSRV() : nullptr);
        nri::Descriptor* depthSrv = (slot.BoundPrevDepthTexture && slot.BoundPrevDepthTexture->IsValid() &&
                                     slot.BoundPrevDepthTexture->GetSRV())
            ? slot.BoundPrevDepthTexture->GetSRV()
            : m_DummyDepthTexture.GetSRV();
        nri::Descriptor* dummyVfSrv = (m_DummyVectorField3D.IsValid() && m_DummyVectorField3D.GetSRV())
            ? m_DummyVectorField3D.GetSRV()
            : nullptr;
        nri::Descriptor* dummyAliasSrv = m_DummyMeshAliasBuffer.GetSRV();
        nri::Descriptor* dummyVertSrv = m_DummyMeshVertexBuffer.GetSRV();
        nri::Descriptor* dummySkelVertSrv = m_DummySkeletalVertexBuffer.GetSRV();
        nri::Descriptor* frameCbDesc = slot.FrameSimCB.GetCBV();
        nri::Descriptor* lutSampler = m_LutSampler.GetNative();
        nri::Descriptor* ptSampler = m_DepthPointSampler.GetNative();
        nri::Descriptor* wrapSampler = m_WrapSampler.GetNative();
        nri::Descriptor* currEvUav = m_CurrEventRing.GetUAV();
        nri::Descriptor* nextEvUav = nextEvBuf.GetUAV();
        nri::Descriptor* evCntUav = m_EventCounters.GetUAV();
        if (!bridgeSrv || !ffSrv || !colSrv || !prevEvSrv || !lutSrv || !depthSrv || !dummyVfSrv ||
            !dummyAliasSrv || !dummyVertSrv || !dummySkelVertSrv ||
            !frameCbDesc || !lutSampler || !ptSampler || !wrapSampler || !currEvUav || !nextEvUav || !evCntUav) {
            return false;
        }
        bool ok = true;
        auto updateSet = [&](nri::DescriptorSet* set,
                             nri::Descriptor* vfSrv,
                             nri::Descriptor* aliasSrv,
                             nri::Descriptor* vertSrv,
                             nri::Descriptor* skelVertSrv) {
            if (!set) return;
            ok &= slot.DescriptorPool.UpdateBufferRange(set, 0u, 0u, { bridgeSrv, ffSrv, colSrv, prevEvSrv });
            ok &= slot.DescriptorPool.UpdateTextureRange(set, 1u, 0u, { lutSrv, depthSrv, vfSrv ? vfSrv : dummyVfSrv });
            ok &= slot.DescriptorPool.UpdateBufferRange(set, 2u, 0u, { frameCbDesc });
            ok &= slot.DescriptorPool.UpdateSamplerRange(set, 3u, 0u, { lutSampler, ptSampler, wrapSampler });
            ok &= slot.DescriptorPool.UpdateBufferRange(set, 4u, 0u, { currEvUav, nextEvUav, evCntUav });
            ok &= slot.DescriptorPool.UpdateBufferRange(set, 5u, 0u, {
                aliasSrv ? aliasSrv : dummyAliasSrv,
                vertSrv ? vertSrv : dummyVertSrv,
                skelVertSrv ? skelVertSrv : dummySkelVertSrv
            });
        };
        updateSet(slot.WriteArgsBridgeSet, dummyVfSrv, dummyAliasSrv, dummyVertSrv, dummySkelVertSrv);
        for (size_t k = 0u; k < slot.IndirectBridgeSets.size(); ++k) {
            nri::Descriptor* vfSrv = dummyVfSrv;
            nri::Descriptor* aliasSrv = dummyAliasSrv;
            nri::Descriptor* vertSrv = dummyVertSrv;
            nri::Descriptor* skelVertSrv = dummySkelVertSrv;
            if (k < m_FrameBridgeBindings.size()) {
                const auto& b = m_FrameBridgeBindings[k];
                if (b.VectorFieldTexture && b.VectorFieldTexture->IsValid() && b.VectorFieldTexture->GetSRV()) {
                    vfSrv = b.VectorFieldTexture->GetSRV();
                }
                if (b.MeshAliasBuffer && b.MeshAliasBuffer->IsValid() && b.MeshAliasBuffer->GetSRV()) {
                    aliasSrv = b.MeshAliasBuffer->GetSRV();
                }
                if (b.MeshVertexBuffer && b.MeshVertexBuffer->IsValid() && b.MeshVertexBuffer->GetSRV()) {
                    vertSrv = b.MeshVertexBuffer->GetSRV();
                }
                if (b.SkeletalVertexSRV) {
                    skelVertSrv = b.SkeletalVertexSRV;
                }
            }
            updateSet(slot.IndirectBridgeSets[k], vfSrv, aliasSrv, vertSrv, skelVertSrv);
        }
        return ok;
    }

    bool VFXSimulationPass::UpdateSlotSkinningSet(FrameSlot& slot, const VFXSkinnedSurfaceBindingContext& skinCtx) {
        if (!slot.SkinningSet) return false;
        nri::Descriptor* palSrv = skinCtx.PaletteSRV ? skinCtx.PaletteSRV : m_DummySkinPaletteBuffer.GetSRV();
        nri::Descriptor* morphDeltaSrv = skinCtx.MorphDeltaSRV ? skinCtx.MorphDeltaSRV : m_DummyMorphDeltaBuffer.GetSRV();
        nri::Descriptor* morphWtSrv = skinCtx.MorphWeightsSRV ? skinCtx.MorphWeightsSRV : m_DummyMorphWeightBuffer.GetSRV();
        if (!palSrv || !morphDeltaSrv || !morphWtSrv) return false;
        return slot.DescriptorPool.UpdateBufferRange(slot.SkinningSet, 0u, 0u, { palSrv, morphDeltaSrv, morphWtSrv });
    }

    const VFXSimulationPass::CachedGpuMeshSurface* VFXSimulationPass::AcquireOrUploadMeshSurface(
        const RenderVFXGpuEmitterStep& step) {
        if (step.MeshSurfaceHash == 0ull || !step.MeshSurfaceAlias || step.MeshSurfaceAlias->empty()) {
            return nullptr;
        }
        auto it = m_MeshSurfaceCache.find(step.MeshSurfaceHash);
        if (it != m_MeshSurfaceCache.end()) {
            if (it->second.AliasBuffer.IsValid() && it->second.AliasBuffer.GetSRV()) {
                it->second.LastTouchedFrame = m_FrameCounter;
                return &it->second;
            }
            if (it->second.TrackedBytes > 0ull) {
                MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXPools, it->second.TrackedBytes);
                it->second.TrackedBytes = 0ull;
            }
            it->second.AliasBuffer.Shutdown();
            it->second.VertexBuffer.Shutdown();
            m_MeshSurfaceCache.erase(it);
        }

        CachedGpuMeshSurface entry{};
        entry.ContentHash = step.MeshSurfaceHash;
        entry.LastTouchedFrame = m_FrameCounter;
        const size_t aliasBytes = step.MeshSurfaceAlias->size() * sizeof(VFXGpuMeshAliasEntry);
        if (!entry.AliasBuffer.Init(
                RHIBufferDesc::Structured(
                    step.MeshSurfaceAlias->size(), sizeof(VFXGpuMeshAliasEntry), false,
                    RHIMemoryLocation::DeviceUpload, "VFXSim_MeshAlias_" + std::to_string(step.MeshSurfaceHash)),
                step.MeshSurfaceAlias->data())) {
            return nullptr;
        }
        uint64_t tracked = aliasBytes;
        if (!step.UseSkinnedSurface && step.MeshSurfaceVertices && !step.MeshSurfaceVertices->empty()) {
            const size_t vertBytes = step.MeshSurfaceVertices->size() * sizeof(VFXGpuMeshSurfaceVertex);
            if (!entry.VertexBuffer.Init(
                    RHIBufferDesc::Structured(
                        step.MeshSurfaceVertices->size(), sizeof(VFXGpuMeshSurfaceVertex), false,
                        RHIMemoryLocation::DeviceUpload, "VFXSim_MeshVerts_" + std::to_string(step.MeshSurfaceHash)),
                    step.MeshSurfaceVertices->data())) {
                entry.AliasBuffer.Shutdown();
                return nullptr;
            }
            tracked += vertBytes;
        }
        entry.TrackedBytes = tracked;
        MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::VFXPools, entry.TrackedBytes);
        auto [inserted, ok] = m_MeshSurfaceCache.emplace(step.MeshSurfaceHash, std::move(entry));
        return ok ? &inserted->second : nullptr;
    }

    const RHITexture* VFXSimulationPass::AcquireOrUploadVectorFieldTexture(const RenderVFXGpuEmitterStep& step) {
        if (step.VectorFieldHash == 0ull || step.VectorFieldSizeX == 0u ||
            step.VectorFieldSizeY == 0u || step.VectorFieldSizeZ == 0u ||
            !step.VectorFieldRGBA16F || step.VectorFieldRGBA16F->empty()) {
            return nullptr;
        }
        auto it = m_VectorFieldCache.find(step.VectorFieldHash);
        if (it != m_VectorFieldCache.end()) {
            if (it->second.Texture.IsValid() && it->second.Texture.GetSRV()) {
                it->second.LastTouchedFrame = m_FrameCounter;
                return &it->second.Texture;
            }
            if (it->second.TrackedBytes > 0ull) {
                MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXVectorFields, it->second.TrackedBytes);
                it->second.TrackedBytes = 0ull;
            }
            it->second.Texture.Shutdown();
            m_VectorFieldCache.erase(it);
        }

        CachedGpuVectorField entry{};
        entry.ContentHash = step.VectorFieldHash;
        entry.LastTouchedFrame = m_FrameCounter;
        const auto vfDesc = RHITextureDesc::Volume3D(
            step.VectorFieldSizeX,
            step.VectorFieldSizeY,
            step.VectorFieldSizeZ,
            RHITextureFormat::RGBA16_FLOAT,
            "VFXSim_VF3D_" + std::to_string(step.VectorFieldHash));
        const size_t expectedBytes = static_cast<size_t>(step.VectorFieldSizeX) *
                                     static_cast<size_t>(step.VectorFieldSizeY) *
                                     static_cast<size_t>(step.VectorFieldSizeZ) * 8ull;
        const size_t dataBytes = step.VectorFieldRGBA16F->size() * sizeof(uint16_t);
        if (dataBytes < expectedBytes ||
            !entry.Texture.Init(vfDesc) ||
            !entry.Texture.UploadVolume3D(step.VectorFieldRGBA16F->data(), dataBytes, nri::StageBits::COMPUTE_SHADER)) {
            entry.Texture.Shutdown();
            return nullptr;
        }
        entry.TrackedBytes = expectedBytes;
        MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::VFXVectorFields, entry.TrackedBytes);
        auto [inserted, ok] = m_VectorFieldCache.emplace(step.VectorFieldHash, std::move(entry));
        return ok ? &inserted->second.Texture : nullptr;
    }

    bool VFXSimulationPass::EnsureSlotCollidersCapacity(FrameSlot& slot, uint32_t colliderCount) {
        if (colliderCount <= slot.CollidersCapacityCount && slot.CollidersBuffer.IsValid()) {
            return true;
        }
        const uint32_t newCap = NextPow2(colliderCount, 32u);
        slot.CollidersBuffer.Shutdown();
        if (!slot.CollidersBuffer.Init(RHIBufferDesc::Structured(
                newCap, sizeof(VFXGpuCollider), false, RHIMemoryLocation::HostUpload, "VFXSim_Colliders"))) {
            slot.CollidersCapacityCount = 0u;
            return false;
        }
        slot.CollidersCapacityCount = newCap;
        (void)UpdateSlotSpace2Set(slot);
        return true;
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

    uint64_t VFXSimulationPass::ComputePoolBytes(uint32_t capacity,
                                                 bool isRibbon,
                                                 uint32_t ribbonMaxNodesPerTrail) const {
        // State(96) + FreeStack(4) + AliveA(4) + AliveB(4) + RenderParticle(64) = 172 B/particle + 116B headers
        uint64_t bytes = static_cast<uint64_t>(capacity) * 172ull + 116ull;
        if (isRibbon) {
            const uint32_t maxNodes = std::clamp(ribbonMaxNodesPerTrail, 2u, 64u);
            const uint64_t totalNodes = static_cast<uint64_t>(capacity) * static_cast<uint64_t>(maxNodes);
            const uint64_t totalIndices = static_cast<uint64_t>(capacity) * static_cast<uint64_t>(maxNodes - 1u) * 6ull;
            bytes += static_cast<uint64_t>(capacity) * sizeof(VFXGpuRibbonTrailHeader) +
                     totalNodes * (sizeof(VFXGpuRibbonSample) + sizeof(VFXRibbonNode)) +
                     totalIndices * sizeof(uint32_t) +
                     16ull;
        }
        return bytes;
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
                        const auto poolIt = m_Pools.find(pk);
                        entry.GpuPoolBytes = (poolIt != m_Pools.end() && poolIt->second.TrackedTelemetryBytes > 0ull)
                            ? poolIt->second.TrackedTelemetryBytes
                            : ComputePoolBytes(cap, false, 0u);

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
                                                                       bool forceReset,
                                                                       bool isRibbon,
                                                                       uint32_t ribbonMaxNodesPerTrail) {
        const uint32_t clampedNodes = isRibbon ? std::clamp(ribbonMaxNodesPerTrail, 2u, 64u) : 0u;
        auto it = m_Pools.find(poolKey);
        if (it != m_Pools.end()) {
            GpuPool& existing = it->second;
            if (existing.Capacity == capacity &&
                existing.IsRibbon == isRibbon &&
                (!isRibbon || existing.RibbonMaxNodesPerTrail == clampedNodes)) {
                existing.LastTouchedFrame = m_FrameCounter;
                if (forceReset) {
                    existing.Initialized = false;
                    existing.RibbonInitialized = false;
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
        pool.IsRibbon = isRibbon;
        pool.RibbonMaxNodesPerTrail = clampedNodes;
        pool.RibbonInitialized = false;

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

        if (pool.IsRibbon) {
            const uint32_t maxNodes = std::clamp(pool.RibbonMaxNodesPerTrail, 2u, 64u);
            const uint32_t totalNodes = pool.Capacity * maxNodes;
            const uint32_t totalIndices = pool.Capacity * (maxNodes - 1u) * 6u;
            RHIBufferDesc ribIdxDesc = RHIBufferDesc::Structured(
                totalIndices, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXSim_RibbonIndices_" + tag);
            ribIdxDesc.Usage = ribIdxDesc.Usage | RHIBufferUsage::Index;
            if (!pool.RibbonTrailHeadersBuffer.Init(RHIBufferDesc::Structured(
                    pool.Capacity, sizeof(VFXGpuRibbonTrailHeader), true, RHIMemoryLocation::Device, "VFXSim_RibbonHeaders_" + tag)) ||
                !pool.RibbonSamplesBuffer.Init(RHIBufferDesc::Structured(
                    totalNodes, sizeof(VFXGpuRibbonSample), true, RHIMemoryLocation::Device, "VFXSim_RibbonSamples_" + tag)) ||
                !pool.RibbonNodesBuffer.Init(RHIBufferDesc::Structured(
                    totalNodes, sizeof(VFXRibbonNode), true, RHIMemoryLocation::Device, "VFXSim_RibbonNodes_" + tag)) ||
                !pool.RibbonIndicesBuffer.Init(ribIdxDesc) ||
                !pool.RibbonCountersBuffer.Init(RHIBufferDesc::Structured(
                    4u, sizeof(uint32_t), true, RHIMemoryLocation::Device, "VFXSim_RibbonCounters_" + tag))) {
                DestroyPool(pool);
                return nullptr;
            }
        }

        pool.BufferGeneration = m_NextBufferGeneration++;
        pool.TrackedTelemetryBytes = ComputePoolBytes(pool.Capacity, pool.IsRibbon, pool.RibbonMaxNodesPerTrail);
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
        pool.RibbonTrailHeadersBuffer.Shutdown();
        pool.RibbonSamplesBuffer.Shutdown();
        pool.RibbonNodesBuffer.Shutdown();
        pool.RibbonIndicesBuffer.Shutdown();
        pool.RibbonCountersBuffer.Shutdown();
    }

    bool VFXSimulationPass::HasAnyDepthCollisionEmitter() const {
        return std::any_of(m_PreparedSteps.begin(), m_PreparedSteps.end(), [](const PreparedStep& s) {
            return s.UsesDepthCollision;
        });
    }

    bool VFXSimulationPass::HasAnyEventRingEmitter() const {
        return std::any_of(m_PreparedSteps.begin(), m_PreparedSteps.end(), [](const PreparedStep& s) {
            return s.UsesEventRing;
        });
    }

    const RHITexture* VFXSimulationPass::FindFallbackDepthHistory(uint64_t viewKey,
                                                                    uint32_t width,
                                                                    uint32_t height,
                                                                    RHITextureFormat format) const {
        const auto it = m_FallbackDepthHistory.find(viewKey);
        if (it == m_FallbackDepthHistory.end()) {
            return nullptr;
        }
        const RHITexture& tex = it->second;
        if (!tex.IsValid() || !tex.GetSRV() || tex.GetWidth() != width || tex.GetHeight() != height ||
            tex.GetFormat() != format) {
            return nullptr;
        }
        return &tex;
    }

    RHITexture* VFXSimulationPass::EnsureFallbackDepthHistory(uint64_t viewKey,
                                                              uint32_t width,
                                                              uint32_t height,
                                                              RHITextureFormat format) {
        if (width == 0u || height == 0u) return nullptr;
        auto& tex = m_FallbackDepthHistory[viewKey];
        if (tex.IsValid() && tex.GetSRV() && tex.GetWidth() == width && tex.GetHeight() == height &&
            tex.GetFormat() == format) {
            return &tex;
        }
        tex.Shutdown();
        RHITextureDesc desc = RHITextureDesc::DepthStencil2D(width, height, format);
        desc.DebugName = "VFXSim_FallbackDepthHistory";
        if (!tex.Init(desc)) {
            return nullptr;
        }
        return &tex;
    }

    bool VFXSimulationPass::PrepareFrame(const RenderWorld& world,
                                           const VFXDepthCollisionViewContext* depthCtx) {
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
        m_BoundSkinningLeases.clear();
        m_FrameBridgeBindings.clear();
        {
            FrameBridgeBinding defaultBinding{};
            defaultBinding.VectorFieldTexture = m_DummyVectorField3D.IsValid() ? &m_DummyVectorField3D : nullptr;
            m_FrameBridgeBindings.push_back(defaultBinding);
        }
        struct BridgeKey {
            uint64_t VectorFieldHash = 0ull;
            uint64_t MeshSurfaceHash = 0ull;
            int32_t SkinIndex = -1;
            bool operator==(const BridgeKey&) const = default;
        };
        struct BridgeKeyHasher {
            size_t operator()(const BridgeKey& k) const noexcept {
                size_t h = static_cast<size_t>(k.VectorFieldHash);
                h ^= static_cast<size_t>(k.MeshSurfaceHash) * 0x9E3779B97F4A7C15ULL;
                h ^= static_cast<size_t>(k.SkinIndex + 1) * 0xBF58476D1CE4E5B9ULL;
                return h;
            }
        };
        std::vector<uint32_t> stepBridgeSlot(stepCount, 0u);
        std::unordered_map<BridgeKey, uint32_t, BridgeKeyHasher> keyToBridgeSlot;
        for (uint32_t idx = 0u; idx < stepCount; ++idx) {
            const auto& src = world.VFX.GpuEmitters[idx];
            const int32_t skinIdx = src.UseSkinnedSurface ? src.SkinnedWorldSkinIndex : -1;
            if (src.VectorFieldHash == 0ull && src.MeshSurfaceHash == 0ull && skinIdx < 0) {
                continue;
            }
            const BridgeKey key{ src.VectorFieldHash, src.MeshSurfaceHash, skinIdx };
            auto foundSlot = keyToBridgeSlot.find(key);
            if (foundSlot != keyToBridgeSlot.end()) {
                stepBridgeSlot[idx] = foundSlot->second;
                continue;
            }
            FrameBridgeBinding binding{};
            binding.VectorFieldTexture = (src.VectorFieldHash != 0ull)
                ? AcquireOrUploadVectorFieldTexture(src)
                : nullptr;
            if (!binding.VectorFieldTexture && m_DummyVectorField3D.IsValid()) {
                binding.VectorFieldTexture = &m_DummyVectorField3D;
            }
            if (src.MeshSurfaceHash != 0ull) {
                if (const auto* msEntry = AcquireOrUploadMeshSurface(src)) {
                    binding.MeshAliasBuffer = msEntry->AliasBuffer.IsValid() ? &msEntry->AliasBuffer : nullptr;
                    binding.MeshVertexBuffer = msEntry->VertexBuffer.IsValid() ? &msEntry->VertexBuffer : nullptr;
                }
            }
            const uint32_t slotIdx = static_cast<uint32_t>(m_FrameBridgeBindings.size());
            m_FrameBridgeBindings.push_back(std::move(binding));
            keyToBridgeSlot.emplace(key, slotIdx);
            stepBridgeSlot[idx] = slotIdx;
        }

        uint32_t totalCbSlices = stepCount;
        uint32_t ribbonStepCount = 0u;
        for (uint32_t idx = 0u; idx < stepCount; ++idx) {
            totalCbSlices += std::min<uint32_t>(world.VFX.GpuEmitters[idx].PrewarmTickCount, 600u);
            if (world.VFX.GpuEmitters[idx].IsRibbon) {
                ++ribbonStepCount;
            }
        }
        if (!EnsureSlotParamsCapacity(slot, totalCbSlices) ||
            !EnsureSlotRibbonParamsCapacity(slot, std::max(1u, ribbonStepCount)) ||
            !EnsureSlotDescriptorSets(slot, stepCount, static_cast<uint32_t>(m_FrameBridgeBindings.size())) ||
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
        if (!world.VFX.GpuColliders.empty()) {
            if (!EnsureSlotCollidersCapacity(slot, static_cast<uint32_t>(world.VFX.GpuColliders.size()))) {
                return false;
            }
            if (!slot.CollidersBuffer.UpdateData(
                    world.VFX.GpuColliders.data(),
                    world.VFX.GpuColliders.size() * sizeof(VFXGpuCollider))) {
                return false;
            }
        }
        slot.BoundPrevDepthTexture =
            (depthCtx && depthCtx->Valid && depthCtx->PrevDepthTexture && depthCtx->PrevDepthTexture->IsValid() &&
             depthCtx->PrevDepthTexture->GetSRV())
                ? depthCtx->PrevDepthTexture
                : nullptr;
        if (!EnsureSlotCurveLut(slot, world.VFX)) {
            return false;
        }

        const uint32_t paramsStride = static_cast<uint32_t>(sizeof(VFXGpuUberParams));
        m_ScratchCBBytes.resize(static_cast<size_t>(totalCbSlices) * paramsStride);
        std::fill(m_ScratchCBBytes.begin(), m_ScratchCBBytes.end(), static_cast<uint8_t>(0u));
        const uint32_t ribbonParamsStride = static_cast<uint32_t>(sizeof(VFXGpuRibbonParams));
        m_ScratchRibbonCBBytes.resize(static_cast<size_t>(std::max(1u, ribbonStepCount)) * ribbonParamsStride);
        std::fill(m_ScratchRibbonCBBytes.begin(), m_ScratchRibbonCBBytes.end(), static_cast<uint8_t>(0u));
        uint32_t nextExtraSliceIndex = stepCount;
        uint32_t nextRibbonSliceIndex = 0u;
        const bool hasOrigin = world.VFX.HasViewOriginD || world.HasViewOrigin;
        const glm::dvec3 currentOriginD = world.VFX.HasViewOriginD
            ? world.VFX.ViewOriginD
            : (world.HasViewOrigin ? world.ViewOriginD : glm::dvec3(0.0));

        m_PreparedSteps.reserve(stepCount);
        for (uint32_t idx = 0u; idx < stepCount; ++idx) {
            const auto& src = world.VFX.GpuEmitters[idx];
            GpuPool* pool = AcquireOrResizePool(
                src.PersistentPoolKey, src.PoolCapacity, src.ResetPool, src.IsRibbon, src.RibbonMaxNodesPerTrail);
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
            if (pool->IsRibbon && slot.CachedRibbonUavKeys[idx] != wantKey) {
                if (!slot.DescriptorPool.UpdateBufferRange(slot.RibbonUavSets[idx], 0u, 0u, {
                        pool->StateBuffer.GetUAV(),
                        pool->RibbonTrailHeadersBuffer.GetUAV(),
                        pool->RibbonSamplesBuffer.GetUAV(),
                        pool->RibbonNodesBuffer.GetUAV(),
                        pool->RibbonIndicesBuffer.GetUAV(),
                        pool->RibbonCountersBuffer.GetUAV(),
                        pool->IndirectArgsBuffer.GetUAV(),
                        pool->RenderParticlesBuffer.GetUAV()
                    })) {
                    return false;
                }
                slot.CachedRibbonUavKeys[idx] = wantKey;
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
            step.UsesDepthCollision = src.UsesDepthCollision;
            step.UsesEventRing = src.UsesEventRing;
            step.ListensToEventRing = src.ListensToEventRing;
            step.IsRibbon = src.IsRibbon && pool->IsRibbon;
            step.RibbonMaxNodesPerTrail = pool->IsRibbon ? pool->RibbonMaxNodesPerTrail : 0u;
            step.BridgeSlotIndex = (idx < stepBridgeSlot.size()) ? stepBridgeSlot[idx] : 0u;
            step.SkinnedWorldSkinIndex = src.SkinnedWorldSkinIndex;
            step.UseSkinnedSurface = src.UseSkinnedSurface;
            step.Params = src.Params;
            step.Params.CountsAndSeed.x = pool->Capacity;
            step.Params.BridgeSliceAndReserved.x = step.BridgeSpawnOffset;
            step.RibbonParams = src.RibbonParams;
            if (step.IsRibbon) {
                step.RibbonParams.PoolCapacity = pool->Capacity;
                step.RibbonParams.MaxNodesPerTrail = pool->RibbonMaxNodesPerTrail;
                step.RibbonParams.ResetAllTrails = (!pool->RibbonInitialized || src.ResetPool) ? 1u : 0u;
                step.RibbonParamsCBOffsetBytes = nextRibbonSliceIndex * ribbonParamsStride;
                ++nextRibbonSliceIndex;
            }

            if (hasOrigin && pool->HasLastViewOriginD && !step.NeedsInit && (src.Params.FlagsAndBridge.x == 0u)) {
                const glm::dvec3 deltaD = currentOriginD - pool->LastViewOriginD;
                if (glm::dot(deltaD, deltaD) > 1e-12) {
                    step.Params.LwcOriginShiftAndBuoyancy.x = static_cast<float>(-deltaD.x);
                    step.Params.LwcOriginShiftAndBuoyancy.y = static_cast<float>(-deltaD.y);
                    step.Params.LwcOriginShiftAndBuoyancy.z = static_cast<float>(-deltaD.z);
                    step.RibbonParams.LwcOriginShift = glm::vec4(
                        static_cast<float>(deltaD.x),
                        static_cast<float>(deltaD.y),
                        static_cast<float>(deltaD.z),
                        0.0f);
                    if (!step.NeedsSimulate) {
                        step.NeedsSimulate = true;
                        step.Params.TimeAndDrag.x = 0.0f;
                        step.Params.CountsAndSeed.y = 0u;
                        step.PendingRateSpawns = 0u;
                        step.Params.FlagsAndBridge.z = 0u;
                        step.BridgeSpawnCount = 0u;
                        step.RibbonParams.DeltaTime = 0.0f;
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
            if (step.IsRibbon) {
                std::memcpy(m_ScratchRibbonCBBytes.data() + step.RibbonParamsCBOffsetBytes,
                            &step.RibbonParams, sizeof(VFXGpuRibbonParams));
            }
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
                    preParams.CollisionAndEventMeta.w = 0xFFFFFFFFu;
                    step.PrewarmTickSpawns[pt] = preSpawns;
                    const size_t sliceOffset = static_cast<size_t>(step.PrewarmCBBaseOffsetBytes) +
                                               static_cast<size_t>(pt) * paramsStride;
                    std::memcpy(m_ScratchCBBytes.data() + sliceOffset, &preParams, sizeof(VFXGpuUberParams));
                }
                nextExtraSliceIndex += step.PrewarmTickCount;
            }
            m_PreparedSteps.push_back(step);
        }

        const bool anyEventRing = std::any_of(m_PreparedSteps.begin(), m_PreparedSteps.end(), [](const PreparedStep& st) {
            return st.NeedsSimulate && (st.UsesEventRing || st.ListensToEventRing);
        });
        if (anyEventRing && m_EventRingInitialized) {
            m_EventRingParity ^= 1u;
        }
        {
            VFXGpuFrameSimCB frameCB{};
            if (slot.BoundPrevDepthTexture && depthCtx) {
                const float w = static_cast<float>(std::max(1u, depthCtx->Width));
                const float h = static_cast<float>(std::max(1u, depthCtx->Height));
                frameCB.PrevViewProj = depthCtx->PrevViewProj;
                frameCB.PrevInvViewProj = depthCtx->PrevInvViewProj;
                frameCB.PrevProj = depthCtx->PrevProj;
                frameCB.DepthDimsAndFlags = glm::vec4(w, h, 1.0f / w, 1.0f / h);
                frameCB.CameraPosAndFlags = glm::vec4(depthCtx->PrevCamPosLocal, 1.0f);
            }
            frameCB.EventRingConfig = glm::uvec4(64u, 256u, m_EventRingInitialized ? 0u : 1u, 0u);
            if (!slot.FrameSimCB.IsValid() || !slot.FrameSimCB.UpdateData(&frameCB, sizeof(frameCB))) {
                return false;
            }
        }
        if (!UpdateSlotSpace2Set(slot) || !UpdateSlotSkinningSet(slot, {})) {
            return false;
        }

        if (!slot.ParamsCBVBuffer.UpdateData(m_ScratchCBBytes.data(), m_ScratchCBBytes.size())) {
            return false;
        }
        if (ribbonStepCount > 0u &&
            !slot.RibbonParamsCBVBuffer.UpdateData(m_ScratchRibbonCBBytes.data(), m_ScratchRibbonCBBytes.size())) {
            return false;
        }
        {
            std::array<uint8_t, (sizeof(RenderWindEnvironment) + 255u) & ~255u> paddedWind{};
            std::memcpy(paddedWind.data(), &world.Wind, sizeof(RenderWindEnvironment));
            if (!slot.WindCB.IsValid() || !slot.WindCB.UpdateData(paddedWind.data(), paddedWind.size())) {
                return false;
            }
        }

        // Reclaim pools, 3D vector fields, and mesh surface alias caches untouched for > 240 frames cleanly
        for (auto it = m_Pools.begin(); it != m_Pools.end();) {
            if (it->second.LastTouchedFrame + 240ull < m_FrameCounter) {
                DestroyPool(it->second);
                it = m_Pools.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = m_VectorFieldCache.begin(); it != m_VectorFieldCache.end();) {
            if (it->second.LastTouchedFrame + 240ull < m_FrameCounter) {
                if (it->second.TrackedBytes > 0ull) {
                    MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXVectorFields, it->second.TrackedBytes);
                    it->second.TrackedBytes = 0ull;
                }
                it->second.Texture.Shutdown();
                it = m_VectorFieldCache.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = m_MeshSurfaceCache.begin(); it != m_MeshSurfaceCache.end();) {
            if (it->second.LastTouchedFrame + 240ull < m_FrameCounter) {
                if (it->second.TrackedBytes > 0ull) {
                    MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::VFXPools, it->second.TrackedBytes);
                    it->second.TrackedBytes = 0ull;
                }
                it->second.AliasBuffer.Shutdown();
                it->second.VertexBuffer.Shutdown();
                it = m_MeshSurfaceCache.erase(it);
            } else {
                ++it;
            }
        }

        return true;
    }

    bool VFXSimulationPass::BindSkinnedSurfaceContext(const VFXSkinnedSurfaceBindingContext& skinCtx) {
        if (!m_Initialized || m_PreparedSteps.empty() || m_ActiveSlot >= m_Slots.size()) {
            return true;
        }
        auto& slot = m_Slots[m_ActiveSlot];
        m_BoundSkinningLeases.clear();
        if (skinCtx.PaletteBuffer && skinCtx.PaletteBuffer->IsValid()) {
            m_BoundSkinningLeases.push_back(skinCtx.PaletteBuffer->AcquireLease());
        }
        if (skinCtx.MorphDeltaBuffer && skinCtx.MorphDeltaBuffer->IsValid()) {
            m_BoundSkinningLeases.push_back(skinCtx.MorphDeltaBuffer->AcquireLease());
        }
        if (skinCtx.MorphWeightsBuffer && skinCtx.MorphWeightsBuffer->IsValid()) {
            m_BoundSkinningLeases.push_back(skinCtx.MorphWeightsBuffer->AcquireLease());
        }
        if (!UpdateSlotSkinningSet(slot, skinCtx)) {
            return false;
        }

        if (!skinCtx.World || !skinCtx.SkinAllocations || skinCtx.SkinAllocationCount == 0u) {
            return true;
        }

        bool anyPatchedCB = false;
        bool needSpace2Refresh = false;
        const auto& skins = skinCtx.World->Skins;
        const uint32_t paramsStride = static_cast<uint32_t>(sizeof(VFXGpuUberParams));

        for (auto& step : m_PreparedSteps) {
            if (!step.UseSkinnedSurface || step.SkinnedWorldSkinIndex < 0) continue;
            const size_t skinIdx = static_cast<size_t>(step.SkinnedWorldSkinIndex);
            if (skinIdx >= skins.size() || skinIdx >= skinCtx.SkinAllocationCount) continue;

            const auto& skin = skins[skinIdx];
            const auto& alloc = skinCtx.SkinAllocations[skinIdx];
            if (!alloc.Valid || !skin.NativeView || !skin.NativeView->IsValid() ||
                !skin.NativeView->GetSourceVertexSRV()) {
                continue;
            }

            if (step.BridgeSlotIndex < m_FrameBridgeBindings.size()) {
                auto& b = m_FrameBridgeBindings[step.BridgeSlotIndex];
                nri::Descriptor* srcVertSrv = skin.NativeView->GetSourceVertexSRV();
                if (b.SkeletalVertexSRV != srcVertSrv) {
                    b.SkeletalVertexSRV = srcVertSrv;
                    b.SkeletalVertexLease = skin.NativeView->AcquireVertexLease();
                    needSpace2Refresh = true;
                }
            }

            uint32_t msFlags = step.Params.MeshSurfaceMeta.y | 2u;
            if (alloc.MorphActiveCount > 0u && (alloc.Flags & RHI::RHISkinningPalettePool::kSkinFlagMorphEnabled) != 0u) {
                msFlags |= 4u;
            } else {
                msFlags &= ~4u;
            }
            if ((alloc.Flags & RHI::RHISkinningPalettePool::kSkinFlagDualQuaternion) != 0u) {
                msFlags |= 8u;
            }
            if ((alloc.Flags & RHI::RHISkinningPalettePool::kSkinFlagHybridLBSDQS) != 0u) {
                msFlags |= 16u;
            }

            step.Params.MeshSurfaceMeta.y = msFlags;
            step.Params.MeshSurfaceMeta.z = alloc.CurrJointOffset;
            step.Params.MeshSurfaceMeta.w = alloc.JointCount;
            step.Params.MeshSurfaceMorph = glm::uvec4(
                alloc.MorphDeltaBaseOffset,
                alloc.MorphActiveWeightOffset,
                alloc.MorphActiveCount,
                alloc.Flags);
            step.Params.MeshSurfaceScaleAndHybrid.w = skin.HybridDQSBlendFactor;

            if (step.ParamsCBOffsetBytes + paramsStride <= m_ScratchCBBytes.size()) {
                std::memcpy(m_ScratchCBBytes.data() + step.ParamsCBOffsetBytes, &step.Params, sizeof(VFXGpuUberParams));
                anyPatchedCB = true;
            }
            for (uint32_t pt = 0u; pt < step.PrewarmTickCount; ++pt) {
                const size_t preOff = static_cast<size_t>(step.PrewarmCBBaseOffsetBytes) +
                                      static_cast<size_t>(pt) * paramsStride;
                if (preOff + paramsStride <= m_ScratchCBBytes.size()) {
                    VFXGpuUberParams preP{};
                    std::memcpy(&preP, m_ScratchCBBytes.data() + preOff, sizeof(preP));
                    preP.MeshSurfaceMeta = step.Params.MeshSurfaceMeta;
                    preP.MeshSurfaceMorph = step.Params.MeshSurfaceMorph;
                    preP.MeshSurfaceScaleAndHybrid = step.Params.MeshSurfaceScaleAndHybrid;
                    std::memcpy(m_ScratchCBBytes.data() + preOff, &preP, sizeof(preP));
                    anyPatchedCB = true;
                }
            }
        }

        if (needSpace2Refresh && !UpdateSlotSpace2Set(slot)) {
            return false;
        }
        if (anyPatchedCB && !slot.ParamsCBVBuffer.UpdateData(m_ScratchCBBytes.data(), m_ScratchCBBytes.size())) {
            return false;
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
