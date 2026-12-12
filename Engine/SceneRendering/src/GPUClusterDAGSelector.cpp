#include "GPUClusterDAGSelectorInternal.hpp"
#include <bit>

namespace Kite {
    using namespace Kite::Detail;


    GPUClusterDAGSelector::~GPUClusterDAGSelector() {
        Shutdown();
    }

    bool GPUClusterDAGSelector::IsValid() const {
        return m_Initialized &&
               m_Layout.IsValid() &&
               m_TraverseLayout.IsValid() &&
               m_ClearPSO != nullptr &&
               m_SeedRootsPSO != nullptr &&
               m_PreparePhase2PSO != nullptr &&
               m_SeedPhase2PSO != nullptr &&
               m_PrepArgsPSO != nullptr &&
               m_TraverseLevelPSO != nullptr &&
               m_FinalizeMeshTaskPSO != nullptr &&
               m_FailOpenHiZTex.IsValid() &&
               m_IndirectBatch.IsValid() &&
               m_DescriptorRing.IsValid() &&
               !m_Slots.empty();
    }

    bool GPUClusterDAGSelector::Init(const GPUClusterDAGSelectorDesc& desc) {
        Shutdown();
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources()) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: RHI device unavailable.";
            return false;
        }

        m_Desc = desc;
        m_Desc.MaxInstances = std::clamp(m_Desc.MaxInstances, 1u, kClusterDAGMaxInstances);
        m_Desc.MaxOutputClusters = std::clamp(m_Desc.MaxOutputClusters, 1u, kVisBufferMaxDrawRecords);
        m_Desc.FrameSlotCount = std::clamp(m_Desc.FrameSlotCount, 2u, 8u);
        const uint64_t autoQueue = std::max<uint64_t>(static_cast<uint64_t>(m_Desc.MaxOutputClusters) * 2ull, 65536ull);
        m_EffectiveMaxQueueNodes = (m_Desc.MaxQueueNodes > 0u)
            ? std::clamp(m_Desc.MaxQueueNodes, 65536u, kClusterDAGMaxQueueNodes)
            : static_cast<uint32_t>(std::min<uint64_t>(autoQueue, kClusterDAGMaxQueueNodes));

        const auto& caps = device.GetCapabilities();
        uint32_t indirectDrawCap = m_Desc.MaxOutputClusters;
        if (caps.MaxDrawIndirectCount > 0u && indirectDrawCap > caps.MaxDrawIndirectCount) {
            indirectDrawCap = caps.MaxDrawIndirectCount;
        }

        auto failDesc = RHI::RHITextureDesc::StorageTexture2D(
            1u, 1u, RHI::RHITextureFormat::R32_FLOAT, m_Desc.DebugName + "_FailOpenHiZ");
        failDesc.Usage = failDesc.Usage | RHI::RHITextureUsage::HostTransfer;
        if (!m_FailOpenHiZTex.Init(failDesc) || !UploadFailOpenHiZTexture(m_FailOpenHiZTex, 1.0f)) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: failed initializing FailOpen Hi-Z texture.";
            Shutdown();
            return false;
        }

        RHI::RHIIndirectCommandBatchDesc batchDesc{};
        batchDesc.MaxDrawCount = indirectDrawCap;
        batchDesc.FrameSlotCount = m_Desc.FrameSlotCount;
        batchDesc.CommandStride = sizeof(nri::DrawIndexedDesc);
        batchDesc.RequestedMode = m_Desc.RequestedCountMode;
        batchDesc.ByteAddress = false;
        batchDesc.CountCapacity = kClusterDAGTelemetryCount;
        batchDesc.EnableInstanceLookup = true;
        batchDesc.MaxInstanceLookupCount = indirectDrawCap;
        batchDesc.DebugName = m_Desc.DebugName + "_IndirectBatch";
        if (!m_IndirectBatch.Init(batchDesc)) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: failed initializing RHIIndirectCommandBatch.";
            Shutdown();
            return false;
        }

        const GPUPageTableEntry dummyPT{};
        const uint32_t dummyUint = 0u;
        const GPUInstanceStreamingDesc dummyInst{};
        const GPUInstanceCullMeta neutral{};
        if (!m_NeutralCullMeta.Init(RHI::RHIBufferDesc::Structured(1u, sizeof(neutral), false,
                RHI::RHIMemoryLocation::HostUpload, "DAGNeutralCullMeta"), &neutral)) return false;
        const GPUFoliageInstanceMeta dummyFoliageMeta{};
        if (!m_DummyVGPageTableBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUPageTableEntry), false, RHI::RHIMemoryLocation::HostUpload,
                m_Desc.DebugName + "_DummyVGPageTable"), &dummyPT) ||
            !m_DummyVGUintBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(uint32_t), false, RHI::RHIMemoryLocation::HostUpload,
                m_Desc.DebugName + "_DummyVGUint"), &dummyUint) ||
            !m_DummyVGInstDescBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUInstanceStreamingDesc), false, RHI::RHIMemoryLocation::HostUpload,
                m_Desc.DebugName + "_DummyVGInstDesc"), &dummyInst) ||
            !m_DummyVGUAVBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                m_Desc.DebugName + "_DummyVGUAV")) ||
            !m_DummyFoliageMetaBuf.Init(RHI::RHIBufferDesc::Structured(
                1u, sizeof(GPUFoliageInstanceMeta), false, RHI::RHIMemoryLocation::HostUpload,
                m_Desc.DebugName + "_DummyFoliageMeta"), &dummyFoliageMeta)) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: failed initializing dummy VPAG buffers.";
            Shutdown();
            return false;
        }

        if (!CreatePipeline() || !InitSlots()) {
            Shutdown();
            return false;
        }

        m_DeviceEpoch = device.GetEpoch();
        m_Initialized = true;
        m_Prepared = false;
        m_Diagnostic.clear();
        return true;
    }

    bool GPUClusterDAGSelector::EnsureCapacity(uint32_t requiredInstances, uint32_t requiredOutputClusters) {
        const uint32_t clampedInst = std::clamp(requiredInstances, 1u, kClusterDAGMaxInstances);
        const uint32_t clampedClus = std::clamp(requiredOutputClusters, 1u, kVisBufferMaxDrawRecords);
        if (IsValid() && clampedInst <= m_Desc.MaxInstances && clampedClus <= m_Desc.MaxOutputClusters) {
            return true;
        }
        GPUClusterDAGSelectorDesc newDesc = m_Desc;
        uint32_t nextInst = std::max(8192u, m_Desc.MaxInstances);
        while (nextInst < clampedInst && nextInst < kClusterDAGMaxInstances) {
            nextInst = std::min(nextInst * 2u, kClusterDAGMaxInstances);
        }
        uint32_t nextClus = std::max(32768u, m_Desc.MaxOutputClusters);
        while (nextClus < clampedClus && nextClus < kVisBufferMaxDrawRecords) {
            nextClus = std::min(nextClus * 2u, kVisBufferMaxDrawRecords);
        }
        newDesc.MaxInstances = std::max(nextInst, clampedInst);
        newDesc.MaxOutputClusters = std::max(nextClus, clampedClus);
        newDesc.MaxQueueNodes = 0u;
        RHI::RHIDevice::Get().WaitIdle();
        return Init(newDesc);
    }

    void GPUClusterDAGSelector::Shutdown() {
        m_Prepared = false;
        m_PreparedInstanceCount = 0u;
        m_ActiveBVHDepth = kClusterDAGBVHMaxDepth;
        m_HasHistoryHiZ = false;
        m_HasCurrentHiZ = false;
        m_ActiveArenaLease.Reset();
        m_ActiveDeformedArenaLease.Reset();
        m_ActiveInstancesLease.Reset();
        m_ActiveFoliageMetaLease.Reset();
        m_ActiveHistoryHiZLeases.clear();
        m_ActiveCurrentHiZLeases.clear();
        m_ActiveHistoryHiZNatives.clear();
        m_ActiveCurrentHiZNatives.clear();
        m_ActiveVGLeases.clear();
        m_ActiveVGReadNatives.clear();
        m_ActiveVGKeysNative = nullptr;
        m_ActiveVGPrioNative = nullptr;
        m_ActiveArenaNative = nullptr;
        m_ActiveDeformedArenaNative = nullptr;
        m_ActiveInstancesNative = nullptr;
        m_ActiveFoliageMetaNative = nullptr;

        m_Slots.clear();
        m_DescriptorRing.Shutdown();
        m_IndirectBatch.Shutdown();
        m_FailOpenHiZTex.Shutdown();
        m_ActiveCullMetaLease.Reset();
        m_ActiveCullMetaNative = nullptr;
        m_NeutralCullMeta.Shutdown();
        m_DummyFoliageMetaBuf.Shutdown();
        m_DummyVGUAVBuf.Shutdown();
        m_DummyVGInstDescBuf.Shutdown();
        m_DummyVGUintBuf.Shutdown();
        m_DummyVGPageTableBuf.Shutdown();
        m_ClearPSO = nullptr;
        m_SeedRootsPSO = nullptr;
        m_PreCullPSO = m_PrefixPSO = m_ScatterPSO = nullptr;
        m_PreCullCS = {};
        m_PrefixCS = {};
        m_ScatterCS = {};
        m_PreparePhase2PSO = nullptr;
        m_SeedPhase2PSO = nullptr;
        m_PrepArgsPSO = nullptr;
        m_TraverseLevelPSO = nullptr;
        m_FinalizeMeshTaskPSO = nullptr;
        m_ClearCS = {};
        m_SeedRootsCS = {};
        m_PreparePhase2CS = {};
        m_SeedPhase2CS = {};
        m_PrepArgsCS = {};
        m_TraverseLevelCS = {};
        m_FinalizeMeshTaskCS = {};
        m_TraverseLayout.Shutdown();
        m_Layout.Shutdown();

        m_DeviceEpoch = 0ull;
        m_Initialized = false;
    }

    bool GPUClusterDAGSelector::CreatePipeline() {
        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        nri::RootConstantDesc rootPush{ 0u, sizeof(GPUBVHTraversePushConstants), cs }; // b0, space0 (8 DWORDs)

        auto buildAndValidateLayout = [&](uint32_t space2UavCount, RHI::RHIPipelineLayout& outLayout) -> bool {
            std::array<nri::DescriptorRangeDesc, 3> space2Ranges{};
            space2Ranges[0] = { 0u, space2UavCount, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            space2Ranges[1] = { 14u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE }; // t14..t15
            space2Ranges[2] = { 16u, 2u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE }; // u16..u17 VPAG request hash

            std::array<nri::DescriptorRangeDesc, 3> space8Ranges{};
            space8Ranges[0] = { 0u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE }; // t0..t1
            space8Ranges[1] = { 2u, 16u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::ARRAY };        // t2..t17 Hi-Z levels
            space8Ranges[2] = { 18u, 8u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE }; // t18 DeformedArena + t19..t23 VPAG tables + t24 FoliageMeta + t25 CullMeta

            std::array<nri::DescriptorSetDesc, 2> sets{};
            sets[0] = { 2u, space2Ranges.data(), static_cast<uint32_t>(space2Ranges.size()) };
            sets[1] = { 8u, space8Ranges.data(), static_cast<uint32_t>(space8Ranges.size()) };

            nri::PipelineLayoutDesc pl{};
            pl.rootRegisterSpace = 0u;
            pl.rootConstants = &rootPush;
            pl.rootConstantNum = 1u;
            pl.descriptorSets = sets.data();
            pl.descriptorSetNum = static_cast<uint32_t>(sets.size());
            pl.shaderStages = cs;

            RHI::RHIAutoPipelineLayout autoCheck;
            autoCheck.ShaderStages = cs;
            autoCheck.RootConstants.push_back(rootPush);
            for (const auto& ds : sets) {
                RHI::RHIAutoPipelineLayout::DescriptorSetStorage s{};
                s.RegisterSpace = ds.registerSpace;
                s.Ranges.assign(ds.ranges, ds.ranges + ds.rangeNum);
                autoCheck.DescriptorSets.push_back(std::move(s));
            }
            m_LayoutValidation = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::ComputeCulling);
            if (!m_LayoutValidation.Valid) {
                m_Diagnostic = "CLUSTER_DAG_SELECTOR_LAYOUT: " + m_LayoutValidation.Diagnostic;
                return false;
            }
            if (!outLayout.Init(pl)) {
                m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: failed creating pipeline layout.";
                return false;
            }
            return true;
        };

        // Two layouts keep BVHDispatchArgs (u13) unbound as UAV during DispatchIndirect traversal passes.
        if (!buildAndValidateLayout(14u, m_Layout) || !buildAndValidateLayout(13u, m_TraverseLayout)) {
            return false;
        }

        auto& compiler = RHI::RHIShaderCompiler::Get();
        if (compiler.IsDXCFallbackAllowed() && !compiler.Init()) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: shader compiler init failed.";
            return false;
        }
        const auto fmt = (RHI::RHIDevice::Get().GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;

        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("BVHTraverseLevel.hlsl", loaded, &loadErr)) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: failed to load BVHTraverseLevel.hlsl: " + loadErr;
            return false;
        }

        auto compile = [&](const char* entry, RHI::RHIShaderBytecode& out, bool isTraversePass) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            if (isTraversePass) {
                cd.Macros = { { "KITE_BVH_TRAVERSE_PASS", "1" } };
            }
            const auto res = compiler.Compile(cd);
            if (!res.Success) {
                m_Diagnostic = std::string("CLUSTER_DAG_SELECTOR_SHADER(") + entry + "): " + res.ErrorMessage;
                return false;
            }
            out = res.Bytecode;
            return out.IsValid();
        };

        if (!compile("CSClear", m_ClearCS, false) ||
            !compile("ClusterDAGInstancePreCullCS", m_PreCullCS, false) ||
            !compile("CSInstancePrefix", m_PrefixCS, false) ||
            !compile("CSInstanceScatter", m_ScatterCS, false) ||
            !compile("CSSeedRootQueue", m_SeedRootsCS, false) ||
            !compile("CSPreparePhase2", m_PreparePhase2CS, false) ||
            !compile("CSSeedPhase2Queue", m_SeedPhase2CS, true) ||
            !compile("CSPrepareIndirectArgs", m_PrepArgsCS, false) ||
            !compile("CSBVHTraverseLevel", m_TraverseLevelCS, true) ||
            !compile("CSFinalizeMeshTaskArg", m_FinalizeMeshTaskCS, false)) {
            return false;
        }

        auto createPSO = [&](RHI::RHIPipelineLayout& layout, const RHI::RHIShaderBytecode& bc) -> nri::Pipeline* {
            RHI::RHIComputePipelineDesc desc{};
            desc.Layout = &layout;
            desc.ComputeShader = bc;
            return RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(desc);
        };

        m_ClearPSO = createPSO(m_Layout, m_ClearCS);
        m_PreCullPSO = createPSO(m_Layout, m_PreCullCS);
        m_PrefixPSO = createPSO(m_Layout, m_PrefixCS);
        m_ScatterPSO = createPSO(m_Layout, m_ScatterCS);
        // Exclude u13 while the argument buffer is bound for DispatchIndirect.
        m_SeedRootsPSO = createPSO(m_TraverseLayout, m_SeedRootsCS);
        m_PreparePhase2PSO = createPSO(m_Layout, m_PreparePhase2CS);
        m_SeedPhase2PSO = createPSO(m_TraverseLayout, m_SeedPhase2CS);
        m_PrepArgsPSO = createPSO(m_Layout, m_PrepArgsCS);
        m_TraverseLevelPSO = createPSO(m_TraverseLayout, m_TraverseLevelCS);
        m_FinalizeMeshTaskPSO = createPSO(m_Layout, m_FinalizeMeshTaskCS);

        if (!m_PreCullPSO || !m_PrefixPSO || !m_ScatterPSO ||
            !m_ClearPSO || !m_SeedRootsPSO || !m_PreparePhase2PSO || !m_SeedPhase2PSO ||
            !m_PrepArgsPSO || !m_TraverseLevelPSO || !m_FinalizeMeshTaskPSO) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: failed creating compute PSOs.";
            return false;
        }
        return true;
    }

    bool GPUClusterDAGSelector::InitSlots() {
        RHI::RHIDescriptorRingDesc ringDesc{};
        ringDesc.MinSlots = m_Desc.FrameSlotCount;
        ringDesc.MaxSlots = m_Desc.FrameSlotCount;
        ringDesc.PoolDesc.MaxDescriptorSets = 8u;
        ringDesc.PoolDesc.MaxStructuredBuffers = 112u;
        ringDesc.PoolDesc.MaxStorageBuffers = 12u;
        ringDesc.PoolDesc.MaxStorageStructuredBuffers = 48u;
        ringDesc.PoolDesc.MaxTextures = 64u;
        ringDesc.DebugName = m_Desc.DebugName + "_DescRing";
        if (!m_DescriptorRing.Init(ringDesc)) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: descriptor ring init failed.";
            return false;
        }

        m_Slots.resize(m_DescriptorRing.GetSlotCount());
        const DAGCutConstants initConst{};
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!m_DescriptorRing.EnsureIdleSlot(i > 0u)) return false;
            auto* pool = m_DescriptorRing.GetActivePool();
            if (!pool) return false;
            auto& s = m_Slots[m_DescriptorRing.GetActiveSlotIndex()];

            RHI::RHIBufferDesc meshArgDesc{};
            meshArgDesc.Size = sizeof(GPUMeshTaskArg);
            meshArgDesc.StructureStride = sizeof(GPUMeshTaskArg);
            meshArgDesc.Usage = RHI::RHIBufferUsage::ShaderResource |
                                RHI::RHIBufferUsage::ShaderResourceStorage |
                                RHI::RHIBufferUsage::Argument;
            meshArgDesc.MemoryLocation = RHI::RHIMemoryLocation::Device;
            meshArgDesc.DebugName = m_Desc.DebugName + "_MeshTaskArg_" + std::to_string(i);

            RHI::RHIBufferDesc bvhArgDesc{};
            bvhArgDesc.Size = 6u * sizeof(GPUBVHDispatchArg);
            bvhArgDesc.StructureStride = sizeof(GPUBVHDispatchArg);
            bvhArgDesc.Usage = RHI::RHIBufferUsage::ShaderResource |
                               RHI::RHIBufferUsage::ShaderResourceStorage |
                               RHI::RHIBufferUsage::Argument;
            bvhArgDesc.MemoryLocation = RHI::RHIMemoryLocation::Device;
            bvhArgDesc.DebugName = m_Desc.DebugName + "_BVHDispatchArgs_" + std::to_string(i);

            RHI::RHIBufferDesc readback{};
            readback.Size = sizeof(GPUInstanceCounters);
            readback.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            readback.DebugName = "M50InstanceStats";
            if (!s.CounterReadback.Init(readback)) return false;
            if (!s.CutConstantsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    1u, sizeof(DAGCutConstants), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_CutConstants_" + std::to_string(i)), &initConst) ||
                !s.InputsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_Desc.MaxInstances, sizeof(DAGInstanceInput), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_Inputs_" + std::to_string(i))) ||
                !s.VisDrawRecordsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_Desc.MaxOutputClusters, sizeof(VisDrawRecord), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_VisRecords_" + std::to_string(i))) ||
                !s.SelectedClustersBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_Desc.MaxOutputClusters, sizeof(GPUSelectedCluster), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_SelectedClusters_" + std::to_string(i))) ||
                !s.MeshTaskArgBuffer.Init(meshArgDesc) ||
                !s.NodeQueueABuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_EffectiveMaxQueueNodes, sizeof(GPUBVHQueueNode), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_NodeQueueA_" + std::to_string(i))) ||
                !s.NodeQueueBBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_EffectiveMaxQueueNodes, sizeof(GPUBVHQueueNode), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_NodeQueueB_" + std::to_string(i))) ||
                !s.QueueCountsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    32u + (m_Desc.MaxInstances + 63u) / 64u + 3u * m_Desc.MaxInstances,
                    sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_QueueCounts_" + std::to_string(i))) ||
                !s.DeferredNodeQueueBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_EffectiveMaxQueueNodes, sizeof(GPUBVHQueueNode), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_DeferredNodeQueue_" + std::to_string(i))) ||
                !s.SWClusterQueueBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_Desc.MaxOutputClusters, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_SWClusterQueue_" + std::to_string(i))) ||
                !s.HWClusterQueueBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_Desc.MaxOutputClusters, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_HWClusterQueue_" + std::to_string(i))) ||
                !s.ProgrammableQueueBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_Desc.MaxOutputClusters, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_ProgrammableQueue_" + std::to_string(i))) ||
                !s.BVHDispatchArgsBuffer.Init(bvhArgDesc)) {
                m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: failed allocating per-slot buffers.";
                return false;
            }

            s.Space2Set = pool->AllocateDescriptorSet(m_Layout, 0u);
            s.Space2TraverseSet = pool->AllocateDescriptorSet(m_TraverseLayout, 0u);
            s.Space8Set = pool->AllocateDescriptorSet(m_Layout, 1u);
            s.Space8TraverseSet = pool->AllocateDescriptorSet(m_TraverseLayout, 1u);
            s.Space8Phase2Set = pool->AllocateDescriptorSet(m_Layout, 1u);
            s.Space8Phase2TraverseSet = pool->AllocateDescriptorSet(m_TraverseLayout, 1u);
            if (!s.Space2Set || !s.Space2TraverseSet || !s.Space8Set ||
                !s.Space8TraverseSet || !s.Space8Phase2Set || !s.Space8Phase2TraverseSet) {
                m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: failed allocating descriptor sets.";
                return false;
            }
        }
        return true;
    }

    bool GPUClusterDAGSelector::BeginFrame() {
        if (!IsValid()) return false;
        auto& device = RHI::RHIDevice::Get();
        if (!device.CanCreateResources() || device.GetEpoch() != m_DeviceEpoch) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_BEGIN_FRAME: device unavailable or epoch changed.";
            return false;
        }
        if (!m_DescriptorRing.EnsureIdleSlot(true)) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_BEGIN_FRAME: EnsureIdleSlot failed.";
            return false;
        }
        m_ActiveSlot = m_DescriptorRing.GetActiveSlotIndex();
        m_Prepared = false;
        return m_ActiveSlot < m_Slots.size();
    }

    bool GPUClusterDAGSelector::Prepare(const DAGCutConstants& constants,
                                        std::span<const DAGInstanceInput> inputs,
                                        const RHI::RHIBuffer& geometryArena,
                                        const RHI::RHIBuffer& instancesBuffer,
                                        const ConservativeHiZPyramid* hiZPyramid,
                                        const RHI::RHIBuffer* deformedArena,
                                        const VirtualGeometrySceneBindings* vgBindings,
                                        uint32_t maxActiveBVHDepth,
                                        const RHI::RHIBuffer* foliageMeta,
                                        const DAGInstanceCullOptions& cull) {
        if (!IsValid()) return false;
        if (!geometryArena.IsValid() || !instancesBuffer.IsValid()) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_PREPARE: invalid arena or instances buffer.";
            return false;
        }
        if (inputs.size() > m_Desc.MaxInstances) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_PREPARE: input instance count exceeds MaxInstances.";
            return false;
        }

        uint64_t needed = 0;
        for (const auto& input : inputs)
            needed = std::max(needed, uint64_t(input.InstanceIndex) + uint64_t{1});
        if (needed * sizeof(GPUInstanceData) > instancesBuffer.GetSize()) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_PREPARE: invalid original instance index.";
            return false;
        }
        if (!BeginFrame()) return false;
        m_ActiveBVHDepth = std::clamp(maxActiveBVHDepth, 1u, kClusterDAGBVHMaxDepth);
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        slot.CounterToken = {};
        slot.Sample = cull.Identity;
        slot.Sample.Valid = false;
        slot.Copied = false;
        DAGCutConstants uploadConst = constants;
        uploadConst.Budgets.x = static_cast<uint32_t>(inputs.size());
        uploadConst.Budgets.y = (constants.Budgets.y > 0u)
            ? std::min(constants.Budgets.y, m_Desc.MaxOutputClusters)
            : m_Desc.MaxOutputClusters;
        if (uploadConst.Budgets.w == 0u) {
            uploadConst.Budgets.w = m_Desc.MaxOutputClusters;
        }
        uploadConst.FlagsAndArena.y = static_cast<uint32_t>(geometryArena.GetSize());
        uploadConst.FlagsAndArena.w = m_IndirectBatch.GetMaxDrawCount();

        constexpr uint32_t instanceHiZ = 1u << 10;
        uploadConst.FlagsAndArena.x &= ~instanceHiZ;
        m_InstanceRetest = cull.RetestInstances && (uploadConst.FlagsAndArena.x & kDAGCutFlagEnableHiZ) &&
            hiZPyramid && hiZPyramid->IsValid() && uploadConst.HiZParams.w > 0.5f &&
            uploadConst.HiZParams.x == float(hiZPyramid->GetWidth()) &&
            uploadConst.HiZParams.y == float(hiZPyramid->GetHeight()) &&
            uploadConst.HiZParams.z == float(hiZPyramid->GetLevelCount());
        if (m_InstanceRetest) uploadConst.FlagsAndArena.x |= instanceHiZ;
        else if (cull.RetestInstances) uploadConst.FlagsAndArena.x &= ~kDAGCutFlagEnableHiZ;

        if (!slot.CutConstantsBuffer.UpdateData(&uploadConst, sizeof(DAGCutConstants))) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_PREPARE: failed updating CutConstantsBuffer.";
            return false;
        }
        if (!inputs.empty()) {
            if (!slot.InputsBuffer.UpdateData(inputs.data(), inputs.size() * sizeof(DAGInstanceInput))) {
                m_Diagnostic = "CLUSTER_DAG_SELECTOR_PREPARE: failed updating InputsBuffer.";
                return false;
            }
        }

        const uint32_t batchSlot = static_cast<uint32_t>(m_ActiveSlot);
        const auto* argBuf = m_IndirectBatch.GetArgumentBuffer(batchSlot);
        const auto* cntBuf = m_IndirectBatch.GetCountBuffer(batchSlot);
        const auto* lkpBuf = m_IndirectBatch.GetInstanceLookupBuffer(batchSlot);
        if (!argBuf || !cntBuf || !lkpBuf) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_PREPARE: indirect batch buffers unavailable for active slot.";
            return false;
        }

        const std::array<nri::Descriptor*, 14> space2UAVs = {
            argBuf->GetUAV(),
            cntBuf->GetUAV(),
            lkpBuf->GetUAV(),
            slot.VisDrawRecordsBuffer.GetUAV(),
            slot.SelectedClustersBuffer.GetUAV(),
            slot.MeshTaskArgBuffer.GetUAV(),
            slot.NodeQueueABuffer.GetUAV(),
            slot.NodeQueueBBuffer.GetUAV(),
            slot.QueueCountsBuffer.GetUAV(),
            slot.DeferredNodeQueueBuffer.GetUAV(),
            slot.SWClusterQueueBuffer.GetUAV(),
            slot.HWClusterQueueBuffer.GetUAV(),
            slot.ProgrammableQueueBuffer.GetUAV(),
            slot.BVHDispatchArgsBuffer.GetUAV()
        };
        const std::span<nri::Descriptor* const> space2TraverseUAVs(space2UAVs.data(), 13u);
        const std::array<nri::Descriptor*, 2> space2SRVs = {
            slot.CutConstantsBuffer.GetSRV(),
            slot.InputsBuffer.GetSRV()
        };
        const RHI::RHIBuffer& activeDeformedArena =
            (deformedArena && deformedArena->IsValid()) ? *deformedArena : geometryArena;
        const bool vgActive = vgBindings && vgBindings->Active &&
            vgBindings->PageTable && vgBindings->PageTable->IsValid() &&
            vgBindings->GroupResidencyMask && vgBindings->GroupResidencyMask->IsValid() &&
            vgBindings->ClusterPageMap && vgBindings->ClusterPageMap->IsValid() &&
            vgBindings->GroupPageMap && vgBindings->GroupPageMap->IsValid() &&
            vgBindings->InstanceStreaming && vgBindings->InstanceStreaming->IsValid() &&
            vgBindings->PageReqHashKeys && vgBindings->PageReqHashKeys->IsValid() &&
            vgBindings->PageReqHashPriorities && vgBindings->PageReqHashPriorities->IsValid();

        const RHI::RHIBuffer& vgPageTable = vgActive ? *vgBindings->PageTable : m_DummyVGPageTableBuf;
        const RHI::RHIBuffer& vgGroupMask = vgActive ? *vgBindings->GroupResidencyMask : m_DummyVGUintBuf;
        const RHI::RHIBuffer& vgClusterMap = vgActive ? *vgBindings->ClusterPageMap : m_DummyVGUintBuf;
        const RHI::RHIBuffer& vgGroupMap = vgActive ? *vgBindings->GroupPageMap : m_DummyVGUintBuf;
        const RHI::RHIBuffer& vgInstStream = vgActive ? *vgBindings->InstanceStreaming : m_DummyVGInstDescBuf;
        const RHI::RHIBuffer& vgReqKeys = vgActive ? *vgBindings->PageReqHashKeys : m_DummyVGUAVBuf;
        const RHI::RHIBuffer& vgReqPrio = vgActive ? *vgBindings->PageReqHashPriorities : m_DummyVGUAVBuf;

        const std::array<nri::Descriptor*, 2> space2VGUAVs = {
            vgReqKeys.GetUAV(),
            vgReqPrio.GetUAV()
        };
        auto coversInputs = [&](const RHI::RHIBuffer* b, size_t stride) {
            return b && b->IsValid() && b->GetDesc().StructureStride == stride && b->GetSize() >= needed * stride;
        };
        const bool hasFoliage = coversInputs(foliageMeta, sizeof(GPUFoliageInstanceMeta));
        const bool hasCull = coversInputs(cull.Metadata, sizeof(GPUInstanceCullMeta));
        const auto& activeFoliageMeta = hasFoliage ? *foliageMeta : m_DummyFoliageMetaBuf;
        const auto& activeCull = hasCull ? *cull.Metadata : m_NeutralCullMeta;
        m_ActiveCullMetaLease = activeCull.AcquireLease();
        m_ActiveCullMetaNative = activeCull.GetNative();
        m_SeedPush = { (hasFoliage ? 1u : 0u) | (hasCull ? 2u : 0u), std::min(cull.RetestCapacity, uploadConst.Budgets.x),
            static_cast<uint32_t>(cull.Strategy), m_EffectiveMaxQueueNodes, 0u,
            std::bit_cast<uint32_t>(cull.DefaultMinScreenSizePx), std::bit_cast<uint32_t>(cull.DistanceScale),
            std::bit_cast<uint32_t>(cull.ScreenSizeScale) };
        const std::array<nri::Descriptor*, 2> space8SRVs = { instancesBuffer.GetSRV(), geometryArena.GetSRV() };
        const std::array<nri::Descriptor*, 8> space8DefSRVs = {
            activeDeformedArena.GetSRV(),
            vgPageTable.GetSRV(),
            vgGroupMask.GetSRV(),
            vgClusterMap.GetSRV(),
            vgGroupMap.GetSRV(),
            vgInstStream.GetSRV(),
            activeFoliageMeta.GetSRV(), activeCull.GetSRV()
        };

        nri::Descriptor* failSRV = m_FailOpenHiZTex.GetSRV();
        std::array<nri::Descriptor*, 16> histTexSRVs{};
        histTexSRVs.fill(failSRV);
        std::array<nri::Descriptor*, 16> curTexSRVs{};
        curTexSRVs.fill(failSRV);
        m_ActiveHistoryHiZLeases.clear();
        m_ActiveCurrentHiZLeases.clear();
        m_ActiveHistoryHiZNatives.clear();
        m_ActiveCurrentHiZNatives.clear();
        m_HasHistoryHiZ = false;
        m_HasCurrentHiZ = false;

        const bool enableHiZ = (uploadConst.FlagsAndArena.x & kDAGCutFlagEnableHiZ) != 0u;
        if (enableHiZ && hiZPyramid && hiZPyramid->IsValid()) {
            const auto curPtrs = const_cast<ConservativeHiZPyramid*>(hiZPyramid)->GetCurrentLevelPtrs();
            for (size_t i = 0u; i < curPtrs.size() && i < 16u; ++i) {
                if (curPtrs[i] && curPtrs[i]->IsValid() && curPtrs[i]->GetSRV()) {
                    curTexSRVs[i] = curPtrs[i]->GetSRV();
                    m_ActiveCurrentHiZLeases.push_back(curPtrs[i]->AcquireLease());
                    m_ActiveCurrentHiZNatives.push_back(curPtrs[i]->GetNative());
                    m_HasCurrentHiZ = true;
                }
            }
            if (uploadConst.HiZParams.w > 0.5f) {
                const auto histPtrs = const_cast<ConservativeHiZPyramid*>(hiZPyramid)->GetHistoryLevelPtrs();
                for (size_t i = 0u; i < histPtrs.size() && i < 16u; ++i) {
                    if (histPtrs[i] && histPtrs[i]->IsValid() && histPtrs[i]->GetSRV()) {
                        histTexSRVs[i] = histPtrs[i]->GetSRV();
                        m_ActiveHistoryHiZLeases.push_back(histPtrs[i]->AcquireLease());
                        m_ActiveHistoryHiZNatives.push_back(histPtrs[i]->GetNative());
                        m_HasHistoryHiZ = true;
                    }
                }
            }
        }

        if (m_InstanceRetest && (m_ActiveHistoryHiZLeases.size() != size_t(uploadConst.HiZParams.z) ||
                                 m_ActiveCurrentHiZLeases.size() != size_t(uploadConst.HiZParams.z))) {
            m_InstanceRetest = false;
            uploadConst.FlagsAndArena.x &= ~(instanceHiZ | kDAGCutFlagEnableHiZ);
            if (!slot.CutConstantsBuffer.UpdateData(&uploadConst, sizeof(uploadConst))) return false;
        }
        if (!pool->UpdateBufferRange(slot.Space2Set, 0u, 0u, space2UAVs) ||
            !pool->UpdateBufferRange(slot.Space2Set, 1u, 0u, space2SRVs) ||
            !pool->UpdateBufferRange(slot.Space2Set, 2u, 0u, space2VGUAVs) ||
            !pool->UpdateBufferRange(slot.Space2TraverseSet, 0u, 0u, space2TraverseUAVs) ||
            !pool->UpdateBufferRange(slot.Space2TraverseSet, 1u, 0u, space2SRVs) ||
            !pool->UpdateBufferRange(slot.Space2TraverseSet, 2u, 0u, space2VGUAVs) ||
            !pool->UpdateBufferRange(slot.Space8Set, 0u, 0u, space8SRVs) ||
            !pool->UpdateTextureRange(slot.Space8Set, 1u, 0u, histTexSRVs) ||
            !pool->UpdateBufferRange(slot.Space8Set, 2u, 0u, space8DefSRVs) ||
            !pool->UpdateBufferRange(slot.Space8TraverseSet, 0u, 0u, space8SRVs) ||
            !pool->UpdateTextureRange(slot.Space8TraverseSet, 1u, 0u, histTexSRVs) ||
            !pool->UpdateBufferRange(slot.Space8TraverseSet, 2u, 0u, space8DefSRVs) ||
            !pool->UpdateBufferRange(slot.Space8Phase2Set, 0u, 0u, space8SRVs) ||
            !pool->UpdateTextureRange(slot.Space8Phase2Set, 1u, 0u, curTexSRVs) ||
            !pool->UpdateBufferRange(slot.Space8Phase2Set, 2u, 0u, space8DefSRVs) ||
            !pool->UpdateBufferRange(slot.Space8Phase2TraverseSet, 0u, 0u, space8SRVs) ||
            !pool->UpdateTextureRange(slot.Space8Phase2TraverseSet, 1u, 0u, curTexSRVs) ||
            !pool->UpdateBufferRange(slot.Space8Phase2TraverseSet, 2u, 0u, space8DefSRVs)) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_PREPARE: failed updating descriptor sets.";
            return false;
        }

        m_PreparedInstanceCount = static_cast<uint32_t>(inputs.size());
        m_ActiveArenaLease = geometryArena.AcquireLease();
        m_ActiveDeformedArenaLease = (deformedArena && deformedArena->IsValid())
            ? deformedArena->AcquireLease()
            : RHI::RHIResourceLease{};
        m_ActiveInstancesLease = instancesBuffer.AcquireLease();
        m_ActiveFoliageMetaLease = activeFoliageMeta.AcquireLease();
        m_ActiveArenaNative = geometryArena.GetNative();
        m_ActiveDeformedArenaNative = (deformedArena && deformedArena->IsValid() && deformedArena != &geometryArena)
            ? deformedArena->GetNative()
            : nullptr;
        m_ActiveInstancesNative = instancesBuffer.GetNative();
        m_ActiveFoliageMetaNative = activeFoliageMeta.GetNative();
        m_ActiveVGLeases.clear();
        m_ActiveVGReadNatives.clear();
        if (vgActive) {
            m_ActiveVGKeysNative = vgReqKeys.GetNative();
            m_ActiveVGPrioNative = vgReqPrio.GetNative();
            m_ActiveVGLeases.push_back(vgPageTable.AcquireLease());
            m_ActiveVGLeases.push_back(vgGroupMask.AcquireLease());
            m_ActiveVGLeases.push_back(vgClusterMap.AcquireLease());
            m_ActiveVGLeases.push_back(vgGroupMap.AcquireLease());
            m_ActiveVGLeases.push_back(vgInstStream.AcquireLease());
            m_ActiveVGLeases.push_back(vgReqKeys.AcquireLease());
            m_ActiveVGLeases.push_back(vgReqPrio.AcquireLease());
            m_ActiveVGReadNatives.push_back(vgPageTable.GetNative());
            m_ActiveVGReadNatives.push_back(vgGroupMask.GetNative());
            m_ActiveVGReadNatives.push_back(vgClusterMap.GetNative());
            m_ActiveVGReadNatives.push_back(vgGroupMap.GetNative());
            m_ActiveVGReadNatives.push_back(vgInstStream.GetNative());
        } else {
            m_ActiveVGKeysNative = m_DummyVGUAVBuf.GetNative();
            m_ActiveVGPrioNative = nullptr;
            m_ActiveVGLeases.push_back(m_DummyVGPageTableBuf.AcquireLease());
            m_ActiveVGLeases.push_back(m_DummyVGUintBuf.AcquireLease());
            m_ActiveVGLeases.push_back(m_DummyVGInstDescBuf.AcquireLease());
            m_ActiveVGLeases.push_back(m_DummyVGUAVBuf.AcquireLease());
            m_ActiveVGReadNatives.push_back(m_DummyVGPageTableBuf.GetNative());
            m_ActiveVGReadNatives.push_back(m_DummyVGUintBuf.GetNative());
            m_ActiveVGReadNatives.push_back(m_DummyVGInstDescBuf.GetNative());
        }
        m_Prepared = true;
        return true;
    }

    bool GPUClusterDAGSelector::DeclareSelectTextures(RenderGraph& graph,
                                                      std::string_view passName,
                                                      std::span<const RenderGraph::Resource> hiZResources,
                                                      RenderGraph::Resource failOpenHiZResource,
                                                      bool usePyramidLevels) const {
        std::vector<RenderGraph::Use> texUses;
        if (failOpenHiZResource != UINT32_MAX) {
            texUses.push_back({ failOpenHiZResource, RHI::RHIResourceLayout::ShaderResource });
        }
        if (usePyramidLevels) {
            for (const auto& res : hiZResources) {
                if (res != UINT32_MAX) {
                    texUses.push_back({ res, RHI::RHIResourceLayout::ShaderResource });
                }
            }
        }
        graph.AddPass(std::string(passName), std::move(texUses));
        return true;
    }

    bool GPUClusterDAGSelector::DeclareSelectPass(RenderGraph& graph,
                                                  std::string_view passName,
                                                  const RHI::RHIBuffer& geometryArena,
                                                  const RHI::RHIBuffer& instancesBuffer,
                                                  const RHI::RHIBuffer* deformedArena,
                                                  const VirtualGeometrySceneBindings* vgBindings,
                                                  const RHI::RHIBuffer* foliageMeta) const {
        if (!m_Prepared || m_ActiveSlot >= m_Slots.size()) return false;
        graph.AddPass(std::string(passName), {});
        return DeclareSelectReads(graph, passName, geometryArena, instancesBuffer, deformedArena, vgBindings, foliageMeta);
    }

    bool GPUClusterDAGSelector::DeclareSelectReads(RenderGraph& graph,
                                                   std::string_view passName,
                                                   const RHI::RHIBuffer& geometryArena,
                                                   const RHI::RHIBuffer& instancesBuffer,
                                                   const RHI::RHIBuffer* deformedArena,
                                                   const VirtualGeometrySceneBindings* vgBindings,
                                                   const RHI::RHIBuffer* foliageMeta) const {
        if (!m_Prepared || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        const uint32_t batchSlot = static_cast<uint32_t>(m_ActiveSlot);
        bool ok =
            graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::ClusterCutAndPhase1Cull)) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                geometryArena.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                RenderGraph::Access::Read, true) &&
            M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                instancesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, slot.CutConstantsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
               graph.DeclareBuffer(passName, slot.InputsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
               graph.DeclareRead(passName, m_FailOpenHiZTex.GetSRV()) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectArgumentBuffer,
                                                   m_IndirectBatch.AcquireArgumentLease(batchSlot), RHI::RHIAccess::ShaderResourceStorage,
                                                   RenderGraph::Access::Write, false) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::IndirectCountBuffer,
                                                   m_IndirectBatch.AcquireCountLease(batchSlot), RHI::RHIAccess::ShaderResourceStorage,
                                                   RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, m_IndirectBatch.AcquireInstanceLookupLease(batchSlot),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, slot.VisDrawRecordsBuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, slot.SelectedClustersBuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, slot.MeshTaskArgBuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, slot.NodeQueueABuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, slot.NodeQueueBBuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, slot.QueueCountsBuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::CopySource,
                                   RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, slot.CounterReadback.AcquireLease(),
                                   RHI::RHIAccess::CopyDest, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, slot.DeferredNodeQueueBuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, slot.SWClusterQueueBuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, slot.HWClusterQueueBuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, slot.ProgrammableQueueBuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
               graph.DeclareBuffer(passName, slot.BVHDispatchArgsBuffer.AcquireLease(),
                                   RHI::RHIAccess::ShaderResourceStorage | RHI::RHIAccess::ArgumentBuffer,
                                   RenderGraph::Access::Write, false);
        if (ok && deformedArena && deformedArena->IsValid() && deformedArena != &geometryArena) {
            ok = graph.DeclareBuffer(
                passName, deformedArena->AcquireLease(),
                RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        }
        if (ok) {
            const RHI::RHIBuffer& activeFoliageMeta =
                (foliageMeta && foliageMeta->IsValid()) ? *foliageMeta : m_DummyFoliageMetaBuf;
            ok = graph.DeclareBuffer(
                passName, m_ActiveFoliageMetaLease.IsLive() ? m_ActiveFoliageMetaLease : activeFoliageMeta.AcquireLease(),
                RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) &&
                graph.DeclareBuffer(passName, m_ActiveCullMetaLease.IsLive() ? m_ActiveCullMetaLease :
                    m_NeutralCullMeta.AcquireLease(), RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
        }
        if (ok) {
            auto declVGRead = [&](const RHI::RHIBuffer& buf) -> bool {
                return graph.DeclareBuffer(passName, buf.AcquireLease(),
                                           RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true);
            };
            auto declVGUAV = [&](const RHI::RHIBuffer& buf) -> bool {
                return graph.DeclareBuffer(passName, buf.AcquireLease(),
                                           RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
            };
            const bool vgActive = vgBindings && vgBindings->Active &&
                vgBindings->PageTable && vgBindings->PageTable->IsValid() &&
                vgBindings->GroupResidencyMask && vgBindings->GroupResidencyMask->IsValid() &&
                vgBindings->ClusterPageMap && vgBindings->ClusterPageMap->IsValid() &&
                vgBindings->GroupPageMap && vgBindings->GroupPageMap->IsValid() &&
                vgBindings->InstanceStreaming && vgBindings->InstanceStreaming->IsValid() &&
                vgBindings->PageReqHashKeys && vgBindings->PageReqHashKeys->IsValid() &&
                vgBindings->PageReqHashPriorities && vgBindings->PageReqHashPriorities->IsValid();
            if (vgActive) {
                ok = declVGRead(*vgBindings->PageTable) &&
                     declVGRead(*vgBindings->GroupResidencyMask) &&
                     declVGRead(*vgBindings->ClusterPageMap) &&
                     declVGRead(*vgBindings->GroupPageMap) &&
                     declVGRead(*vgBindings->InstanceStreaming) &&
                     declVGUAV(*vgBindings->PageReqHashKeys) &&
                     declVGUAV(*vgBindings->PageReqHashPriorities);
            } else {
                ok = declVGRead(m_DummyVGPageTableBuf) &&
                     declVGRead(m_DummyVGUintBuf) &&
                     declVGRead(m_DummyVGInstDescBuf) &&
                     declVGUAV(m_DummyVGUAVBuf);
            }
        }
        return ok;
    }

    bool GPUClusterDAGSelector::DeclarePhase2SelectPass(RenderGraph& graph,
                                                        std::string_view passName,
                                                        const RHI::RHIBuffer& geometryArena,
                                                        const RHI::RHIBuffer& instancesBuffer,
                                                        std::span<const RenderGraph::Resource> currentHiZResources,
                                                        RenderGraph::Resource failOpenHiZResource,
                                                        bool useCurrentPyramidLevels,
                                                        const RHI::RHIBuffer* deformedArena,
                                                        const VirtualGeometrySceneBindings* vgBindings,
                                                        const RHI::RHIBuffer* foliageMeta) const {
        if (!m_Prepared || m_ActiveSlot >= m_Slots.size()) return false;
        return DeclareSelectTextures(graph, passName, currentHiZResources, failOpenHiZResource, useCurrentPyramidLevels) &&
               DeclarePhase2SelectReads(graph, passName, geometryArena, instancesBuffer, deformedArena, vgBindings, foliageMeta);
    }

    bool GPUClusterDAGSelector::DeclarePhase2SelectReads(RenderGraph& graph,
                                                         std::string_view passName,
                                                         const RHI::RHIBuffer& geometryArena,
                                                         const RHI::RHIBuffer& instancesBuffer,
                                                         const RHI::RHIBuffer* deformedArena,
                                                         const VirtualGeometrySceneBindings* vgBindings,
                                                         const RHI::RHIBuffer* foliageMeta) const {
        return DeclareSelectReads(graph, passName, geometryArena, instancesBuffer, deformedArena, vgBindings, foliageMeta);
    }

    bool GPUClusterDAGSelector::RecordBVHTraversalPasses(RHI::RHICommandBuffer& commands, uint32_t phase) {
        const auto& slot = m_Slots[m_ActiveSlot];
        nri::DescriptorSet* s8Set = (phase == 0u) ? slot.Space8Set : slot.Space8Phase2Set;
        nri::DescriptorSet* s8TravSet = (phase == 0u) ? slot.Space8TraverseSet : slot.Space8Phase2TraverseSet;

        thread_local RHI::RHIBarrierGroup group;
        auto addUAV = [&](const RHI::RHIBuffer& buf) {
            if (nri::Buffer* b = buf.GetNative()) {
                group.AddBuffer(b,
                                RHI::RHIAccess::ShaderResourceStorage,
                                RHI::RHIAccess::ShaderResourceStorage,
                                RHI::RHIPipelineStage::ComputeShader,
                                RHI::RHIPipelineStage::ComputeShader);
            }
        };
        auto flushBarriers = [&]() {
            if (!group.IsEmpty()) {
                commands.PipelineBarrier(group);
                group.Clear();
            }
        };

        for (uint32_t levelPass = 0u; levelPass < m_ActiveBVHDepth; ++levelPass) {
            const uint32_t srcQueue = levelPass & 1u;
            const uint32_t dstQueue = 1u - srcQueue;
            const GPUBVHTraversePushConstants push{ srcQueue, dstQueue, levelPass, m_EffectiveMaxQueueNodes, phase, 0u, 0u, 0u };

            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, s8Set, nri::BindPoint::COMPUTE);
            commands.SetPipeline(m_PrepArgsPSO);
            commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
            commands.Dispatch(1u, 1u, 1u);

            group.Clear();
            if (nri::Buffer* argsBuf = slot.BVHDispatchArgsBuffer.GetNative()) {
                group.AddBuffer(argsBuf,
                                RHI::RHIAccess::ShaderResourceStorage,
                                RHI::RHIAccess::ArgumentBuffer,
                                RHI::RHIPipelineStage::ComputeShader,
                                RHI::RHIPipelineStage::Indirect);
            }
            addUAV(slot.QueueCountsBuffer);
            addUAV((srcQueue == 0u) ? slot.NodeQueueABuffer : slot.NodeQueueBBuffer);
            flushBarriers();

            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_TraverseLayout);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2TraverseSet, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, s8TravSet, nri::BindPoint::COMPUTE);
            commands.SetPipeline(m_TraverseLevelPSO);
            commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
            commands.DispatchIndirect(
                slot.BVHDispatchArgsBuffer, static_cast<uint64_t>(srcQueue) * sizeof(GPUBVHDispatchArg));
            if (!commands.IsRecording()) {
                m_Diagnostic = "CLUSTER_DAG_SELECTOR_RECORD: DispatchIndirect failed at level pass " + std::to_string(levelPass);
                return false;
            }

            group.Clear();
            if (nri::Buffer* argsBuf = slot.BVHDispatchArgsBuffer.GetNative()) {
                group.AddBuffer(argsBuf,
                                RHI::RHIAccess::ArgumentBuffer,
                                RHI::RHIAccess::ShaderResourceStorage,
                                RHI::RHIPipelineStage::Indirect,
                                RHI::RHIPipelineStage::ComputeShader);
            }
            addUAV(slot.QueueCountsBuffer);
            addUAV((dstQueue == 0u) ? slot.NodeQueueABuffer : slot.NodeQueueBBuffer);
            flushBarriers();
        }
        return true;
    }

} // namespace Kite
