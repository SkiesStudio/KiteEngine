#include <Kite/GPUClusterDAGSelector.hpp>
#include <Kite/GPUClusterCuller.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace Kite {

    namespace {

        bool UploadFailOpenHiZTexture(RHI::RHITexture& tex, float value) {
            auto& device = RHI::RHIDevice::Get();
            if (!device.CanSubmit() || !tex.IsValid()) {
                return false;
            }
            const uint32_t rowAlign = std::max<uint32_t>(
                1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
            const uint32_t rowPitch = (4u + rowAlign - 1u) & ~(rowAlign - 1u);

            RHI::RHIBuffer uploadBuf;
            RHI::RHIBufferDesc bufDesc{};
            bufDesc.Size = rowPitch;
            bufDesc.MemoryLocation = RHI::RHIMemoryLocation::HostUpload;
            bufDesc.Usage = RHI::RHIBufferUsage::ShaderResource;
            bufDesc.DebugName = "DAGSelectorFailOpenHiZUpload";
            std::vector<uint8_t> bytes(rowPitch, 0u);
            std::memcpy(bytes.data(), &value, sizeof(value));
            if (!uploadBuf.Init(bufDesc, bytes.data())) {
                return false;
            }

            RHI::RHICommandBuffer cmd;
            if (!cmd.Init() || !cmd.Begin()) {
                return false;
            }
            cmd.KeepAlive(tex.AcquireLease());
            cmd.KeepAlive(uploadBuf.AcquireLease());
            nri::TextureRegionDesc region{};
            region.width = 1;
            region.height = 1;
            region.depth = 1;
            nri::TextureDataLayoutDesc layout{};
            layout.rowPitch = rowPitch;
            layout.slicePitch = rowPitch;
            cmd.UploadBufferToTexture(*tex.GetNative(), region, *uploadBuf.GetNative(), layout);
            cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopyDest, RHI::RHIResourceLayout::ShaderResource);
            return cmd.End() && cmd.Submit() && device.WaitIdle();
        }

    } // namespace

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

    void GPUClusterDAGSelector::Shutdown() {
        m_Prepared = false;
        m_PreparedInstanceCount = 0u;
        m_HasHistoryHiZ = false;
        m_HasCurrentHiZ = false;
        m_ActiveArenaLease.Reset();
        m_ActiveInstancesLease.Reset();
        m_ActiveHistoryHiZLeases.clear();
        m_ActiveCurrentHiZLeases.clear();
        m_ActiveHistoryHiZNatives.clear();
        m_ActiveCurrentHiZNatives.clear();
        m_ActiveArenaNative = nullptr;
        m_ActiveInstancesNative = nullptr;

        m_Slots.clear();
        m_DescriptorRing.Shutdown();
        m_IndirectBatch.Shutdown();
        m_FailOpenHiZTex.Shutdown();
        m_ClearPSO = nullptr;
        m_SeedRootsPSO = nullptr;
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
            std::array<nri::DescriptorRangeDesc, 2> space2Ranges{};
            space2Ranges[0] = { 0u, space2UavCount, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
            space2Ranges[1] = { 14u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE }; // t14..t15

            std::array<nri::DescriptorRangeDesc, 3> space8Ranges{};
            space8Ranges[0] = { 0u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE }; // t0..t1
            space8Ranges[1] = { 2u, 16u, nri::DescriptorType::TEXTURE, cs, nri::DescriptorRangeBits::ARRAY };        // t2..t17 Hi-Z levels
            space8Ranges[2] = { 18u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE }; // t18 DeformedArena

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
        m_SeedRootsPSO = createPSO(m_Layout, m_SeedRootsCS);
        m_PreparePhase2PSO = createPSO(m_Layout, m_PreparePhase2CS);
        m_SeedPhase2PSO = createPSO(m_TraverseLayout, m_SeedPhase2CS);
        m_PrepArgsPSO = createPSO(m_Layout, m_PrepArgsCS);
        m_TraverseLevelPSO = createPSO(m_TraverseLayout, m_TraverseLevelCS);
        m_FinalizeMeshTaskPSO = createPSO(m_Layout, m_FinalizeMeshTaskCS);

        if (!m_ClearPSO || !m_SeedRootsPSO || !m_PreparePhase2PSO || !m_SeedPhase2PSO ||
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
        ringDesc.PoolDesc.MaxStructuredBuffers = 32u;
        ringDesc.PoolDesc.MaxStorageBuffers = 12u;
        ringDesc.PoolDesc.MaxStorageStructuredBuffers = 32u;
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
                    16u, sizeof(uint32_t), true, RHI::RHIMemoryLocation::Device,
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
                                        const RHI::RHIBuffer* deformedArena) {
        if (!IsValid()) return false;
        if (!geometryArena.IsValid() || !instancesBuffer.IsValid()) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_PREPARE: invalid arena or instances buffer.";
            return false;
        }
        if (inputs.size() > m_Desc.MaxInstances) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_PREPARE: input instance count exceeds MaxInstances.";
            return false;
        }

        if (!BeginFrame()) return false;
        auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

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

        std::vector<nri::Descriptor*> space2UAVs = {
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
        std::vector<nri::Descriptor*> space2TraverseUAVs(space2UAVs.begin(), space2UAVs.begin() + 13u);
        std::vector<nri::Descriptor*> space2SRVs = {
            slot.CutConstantsBuffer.GetSRV(),
            slot.InputsBuffer.GetSRV()
        };
        const RHI::RHIBuffer& activeDeformedArena =
            (deformedArena && deformedArena->IsValid()) ? *deformedArena : geometryArena;
        std::vector<nri::Descriptor*> space8SRVs = { instancesBuffer.GetSRV(), geometryArena.GetSRV() };
        std::vector<nri::Descriptor*> space8DefSRVs = { activeDeformedArena.GetSRV() };

        nri::Descriptor* failSRV = m_FailOpenHiZTex.GetSRV();
        std::vector<nri::Descriptor*> histTexSRVs(16u, failSRV);
        std::vector<nri::Descriptor*> curTexSRVs(16u, failSRV);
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

        if (!pool->UpdateBufferRange(slot.Space2Set, 0u, 0u, space2UAVs) ||
            !pool->UpdateBufferRange(slot.Space2Set, 1u, 0u, space2SRVs) ||
            !pool->UpdateBufferRange(slot.Space2TraverseSet, 0u, 0u, space2TraverseUAVs) ||
            !pool->UpdateBufferRange(slot.Space2TraverseSet, 1u, 0u, space2SRVs) ||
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
        m_ActiveArenaNative = geometryArena.GetNative();
        m_ActiveDeformedArenaNative = (deformedArena && deformedArena->IsValid() && deformedArena != &geometryArena)
            ? deformedArena->GetNative()
            : nullptr;
        m_ActiveInstancesNative = instancesBuffer.GetNative();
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
                                                  const RHI::RHIBuffer* deformedArena) const {
        if (!m_Prepared || m_ActiveSlot >= m_Slots.size()) return false;
        graph.AddPass(std::string(passName), {});
        return DeclareSelectReads(graph, passName, geometryArena, instancesBuffer, deformedArena);
    }

    bool GPUClusterDAGSelector::DeclareSelectReads(RenderGraph& graph,
                                                   std::string_view passName,
                                                   const RHI::RHIBuffer& geometryArena,
                                                   const RHI::RHIBuffer& instancesBuffer,
                                                   const RHI::RHIBuffer* deformedArena) const {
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
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false) &&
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
        return ok;
    }

    bool GPUClusterDAGSelector::DeclarePhase2SelectPass(RenderGraph& graph,
                                                        std::string_view passName,
                                                        const RHI::RHIBuffer& geometryArena,
                                                        const RHI::RHIBuffer& instancesBuffer,
                                                        std::span<const RenderGraph::Resource> currentHiZResources,
                                                        RenderGraph::Resource failOpenHiZResource,
                                                        bool useCurrentPyramidLevels,
                                                        const RHI::RHIBuffer* deformedArena) const {
        if (!m_Prepared || m_ActiveSlot >= m_Slots.size()) return false;
        return DeclareSelectTextures(graph, passName, currentHiZResources, failOpenHiZResource, useCurrentPyramidLevels) &&
               DeclarePhase2SelectReads(graph, passName, geometryArena, instancesBuffer, deformedArena);
    }

    bool GPUClusterDAGSelector::DeclarePhase2SelectReads(RenderGraph& graph,
                                                         std::string_view passName,
                                                         const RHI::RHIBuffer& geometryArena,
                                                         const RHI::RHIBuffer& instancesBuffer,
                                                         const RHI::RHIBuffer* deformedArena) const {
        return DeclareSelectReads(graph, passName, geometryArena, instancesBuffer, deformedArena);
    }

    bool GPUClusterDAGSelector::RecordBVHTraversalPasses(RHI::RHICommandBuffer& commands, uint32_t phase) {
        const auto& slot = m_Slots[m_ActiveSlot];
        nri::DescriptorSet* s8Set = (phase == 0u) ? slot.Space8Set : slot.Space8Phase2Set;
        nri::DescriptorSet* s8TravSet = (phase == 0u) ? slot.Space8TraverseSet : slot.Space8Phase2TraverseSet;

        auto uavBarrier = [&](const RHI::RHIBuffer& buf) {
            commands.TransitionBuffer(buf.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        };

        for (uint32_t levelPass = 0u; levelPass < kClusterDAGBVHMaxDepth; ++levelPass) {
            const uint32_t srcQueue = levelPass & 1u;
            const uint32_t dstQueue = 1u - srcQueue;
            const GPUBVHTraversePushConstants push{ srcQueue, dstQueue, levelPass, m_EffectiveMaxQueueNodes, phase, 0u, 0u, 0u };

            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, s8Set, nri::BindPoint::COMPUTE);
            commands.SetPipeline(m_PrepArgsPSO);
            commands.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::COMPUTE);
            commands.Dispatch(1u, 1u, 1u);

            commands.TransitionBuffer(slot.BVHDispatchArgsBuffer.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ArgumentBuffer,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::Indirect);
            uavBarrier(slot.QueueCountsBuffer);
            uavBarrier((srcQueue == 0u) ? slot.NodeQueueABuffer : slot.NodeQueueBBuffer);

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

            commands.TransitionBuffer(slot.BVHDispatchArgsBuffer.GetNative(),
                                      RHI::RHIAccess::ArgumentBuffer,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::Indirect,
                                      RHI::RHIPipelineStage::ComputeShader);
            uavBarrier(slot.QueueCountsBuffer);
            uavBarrier((dstQueue == 0u) ? slot.NodeQueueABuffer : slot.NodeQueueBBuffer);
        }
        return true;
    }

    bool GPUClusterDAGSelector::RecordSelect(RHI::RHICommandBuffer& commands) {
        if (!m_Prepared || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        const uint32_t batchSlot = static_cast<uint32_t>(m_ActiveSlot);
        const auto* argBuf = m_IndirectBatch.GetArgumentBuffer(batchSlot);
        const auto* cntBuf = m_IndirectBatch.GetCountBuffer(batchSlot);
        const auto* lkpBuf = m_IndirectBatch.GetInstanceLookupBuffer(batchSlot);

        commands.KeepAlive(m_ActiveArenaLease);
        if (m_ActiveDeformedArenaNative) {
            commands.KeepAlive(m_ActiveDeformedArenaLease);
        }
        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_FailOpenHiZTex.AcquireLease());
        for (const auto& lease : m_ActiveHistoryHiZLeases) {
            commands.KeepAlive(lease);
        }
        commands.KeepAlive(slot.CutConstantsBuffer.AcquireLease());
        commands.KeepAlive(slot.InputsBuffer.AcquireLease());
        commands.KeepAlive(slot.VisDrawRecordsBuffer.AcquireLease());
        commands.KeepAlive(slot.SelectedClustersBuffer.AcquireLease());
        commands.KeepAlive(slot.MeshTaskArgBuffer.AcquireLease());
        commands.KeepAlive(slot.NodeQueueABuffer.AcquireLease());
        commands.KeepAlive(slot.NodeQueueBBuffer.AcquireLease());
        commands.KeepAlive(slot.QueueCountsBuffer.AcquireLease());
        commands.KeepAlive(slot.DeferredNodeQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.SWClusterQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.HWClusterQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.ProgrammableQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.BVHDispatchArgsBuffer.AcquireLease());
        commands.KeepAlive(m_IndirectBatch.AcquireArgumentLease(batchSlot));
        commands.KeepAlive(m_IndirectBatch.AcquireCountLease(batchSlot));
        commands.KeepAlive(m_IndirectBatch.AcquireInstanceLookupLease(batchSlot));

        auto ensureUAVState = [&](const RHI::RHIBuffer& buf) {
            commands.TransitionBuffer(buf.GetNative(),
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        };
        auto uavBarrier = [&](const RHI::RHIBuffer& buf) {
            commands.TransitionBuffer(buf.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        };

        if (m_ActiveArenaNative) {
            commands.TransitionBuffer(m_ActiveArenaNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (m_ActiveDeformedArenaNative) {
            commands.TransitionBuffer(m_ActiveDeformedArenaNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (m_ActiveInstancesNative) {
            commands.TransitionBuffer(m_ActiveInstancesNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (!RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative())) {
            for (nri::Texture* tex : m_ActiveHistoryHiZNatives) {
                if (tex) {
                    commands.TransitionTexture(tex, RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResource);
                }
            }
        }
        ensureUAVState(*argBuf);
        ensureUAVState(*cntBuf);
        ensureUAVState(*lkpBuf);
        ensureUAVState(slot.VisDrawRecordsBuffer);
        ensureUAVState(slot.SelectedClustersBuffer);
        ensureUAVState(slot.MeshTaskArgBuffer);
        ensureUAVState(slot.NodeQueueABuffer);
        ensureUAVState(slot.NodeQueueBBuffer);
        ensureUAVState(slot.QueueCountsBuffer);
        ensureUAVState(slot.DeferredNodeQueueBuffer);
        ensureUAVState(slot.SWClusterQueueBuffer);
        ensureUAVState(slot.HWClusterQueueBuffer);
        ensureUAVState(slot.ProgrammableQueueBuffer);
        ensureUAVState(slot.BVHDispatchArgsBuffer);

        const GPUBVHTraversePushConstants zeroPush{ 0u, 1u, 0u, m_EffectiveMaxQueueNodes, 0u, 0u, 0u, 0u };
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Set, nri::BindPoint::COMPUTE);
        commands.SetRootConstants(0u, &zeroPush, sizeof(zeroPush), nri::BindPoint::COMPUTE);

        commands.SetPipeline(m_ClearPSO);
        const uint32_t clearGroups = std::max(1u, (m_IndirectBatch.GetMaxDrawCount() + 63u) / 64u);
        commands.Dispatch(clearGroups, 1u, 1u);

        if (m_PreparedInstanceCount > 0u) {
            uavBarrier(*argBuf);
            uavBarrier(*cntBuf);
            uavBarrier(*lkpBuf);
            uavBarrier(slot.MeshTaskArgBuffer);
            uavBarrier(slot.QueueCountsBuffer);
            uavBarrier(slot.DeferredNodeQueueBuffer);
            uavBarrier(slot.SWClusterQueueBuffer);
            uavBarrier(slot.HWClusterQueueBuffer);
            uavBarrier(slot.ProgrammableQueueBuffer);
            uavBarrier(slot.BVHDispatchArgsBuffer);

            commands.SetPipeline(m_SeedRootsPSO);
            commands.SetRootConstants(0u, &zeroPush, sizeof(zeroPush), nri::BindPoint::COMPUTE);
            const uint32_t seedGroups = std::max(1u, (m_PreparedInstanceCount + 63u) / 64u);
            commands.Dispatch(seedGroups, 1u, 1u);

            uavBarrier(slot.NodeQueueABuffer);
            uavBarrier(slot.DeferredNodeQueueBuffer);
            uavBarrier(slot.QueueCountsBuffer);
            uavBarrier(*cntBuf);

            if (!RecordBVHTraversalPasses(commands, 0u)) {
                return false;
            }

            uavBarrier(*argBuf);
            uavBarrier(*cntBuf);
            uavBarrier(*lkpBuf);
            uavBarrier(slot.VisDrawRecordsBuffer);
            uavBarrier(slot.SelectedClustersBuffer);
            uavBarrier(slot.MeshTaskArgBuffer);
            uavBarrier(slot.QueueCountsBuffer);
            uavBarrier(slot.DeferredNodeQueueBuffer);
            uavBarrier(slot.SWClusterQueueBuffer);
            uavBarrier(slot.HWClusterQueueBuffer);
            uavBarrier(slot.ProgrammableQueueBuffer);
            uavBarrier(slot.BVHDispatchArgsBuffer);

            commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Set, nri::BindPoint::COMPUTE);
            commands.SetPipeline(m_FinalizeMeshTaskPSO);
            commands.SetRootConstants(0u, &zeroPush, sizeof(zeroPush), nri::BindPoint::COMPUTE);
            commands.Dispatch(1u, 1u, 1u);
        }
        return true;
    }

    bool GPUClusterDAGSelector::RecordSelectPhase2(RHI::RHICommandBuffer& commands) {
        if (!m_Prepared || !commands.IsRecording() || m_ActiveSlot >= m_Slots.size()) return false;
        if (m_PreparedInstanceCount == 0u) return true;

        const auto& slot = m_Slots[m_ActiveSlot];
        auto* pool = m_DescriptorRing.GetActivePool();
        if (!pool) return false;

        const uint32_t batchSlot = static_cast<uint32_t>(m_ActiveSlot);
        const auto* argBuf = m_IndirectBatch.GetArgumentBuffer(batchSlot);
        const auto* cntBuf = m_IndirectBatch.GetCountBuffer(batchSlot);
        const auto* lkpBuf = m_IndirectBatch.GetInstanceLookupBuffer(batchSlot);

        commands.KeepAlive(m_ActiveArenaLease);
        if (m_ActiveDeformedArenaNative) {
            commands.KeepAlive(m_ActiveDeformedArenaLease);
        }
        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(m_FailOpenHiZTex.AcquireLease());
        for (const auto& lease : m_ActiveCurrentHiZLeases) {
            commands.KeepAlive(lease);
        }
        commands.KeepAlive(slot.CutConstantsBuffer.AcquireLease());
        commands.KeepAlive(slot.InputsBuffer.AcquireLease());
        commands.KeepAlive(slot.VisDrawRecordsBuffer.AcquireLease());
        commands.KeepAlive(slot.SelectedClustersBuffer.AcquireLease());
        commands.KeepAlive(slot.MeshTaskArgBuffer.AcquireLease());
        commands.KeepAlive(slot.NodeQueueABuffer.AcquireLease());
        commands.KeepAlive(slot.NodeQueueBBuffer.AcquireLease());
        commands.KeepAlive(slot.QueueCountsBuffer.AcquireLease());
        commands.KeepAlive(slot.DeferredNodeQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.SWClusterQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.HWClusterQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.ProgrammableQueueBuffer.AcquireLease());
        commands.KeepAlive(slot.BVHDispatchArgsBuffer.AcquireLease());
        commands.KeepAlive(m_IndirectBatch.AcquireArgumentLease(batchSlot));
        commands.KeepAlive(m_IndirectBatch.AcquireCountLease(batchSlot));
        commands.KeepAlive(m_IndirectBatch.AcquireInstanceLookupLease(batchSlot));

        auto ensureUAVState = [&](const RHI::RHIBuffer& buf) {
            commands.TransitionBuffer(buf.GetNative(),
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        };
        auto uavBarrier = [&](const RHI::RHIBuffer& buf) {
            commands.TransitionBuffer(buf.GetNative(),
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader,
                                      RHI::RHIPipelineStage::ComputeShader);
        };

        if (m_ActiveArenaNative) {
            commands.TransitionBuffer(m_ActiveArenaNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (m_ActiveDeformedArenaNative) {
            commands.TransitionBuffer(m_ActiveDeformedArenaNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (m_ActiveInstancesNative) {
            commands.TransitionBuffer(m_ActiveInstancesNative,
                                      RHI::RHIAccess::None,
                                      RHI::RHIAccess::ShaderResourceRead,
                                      RHI::RHIPipelineStage::None,
                                      RHI::RHIPipelineStage::ComputeShader);
        }
        if (!RHI::RHIDevice::Get().GetResources().HasAccessValidator(commands.GetNative())) {
            for (nri::Texture* tex : m_ActiveCurrentHiZNatives) {
                if (tex) {
                    commands.TransitionTexture(tex, RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ShaderResource);
                }
            }
        }
        ensureUAVState(*argBuf);
        ensureUAVState(*cntBuf);
        ensureUAVState(*lkpBuf);
        ensureUAVState(slot.VisDrawRecordsBuffer);
        ensureUAVState(slot.SelectedClustersBuffer);
        ensureUAVState(slot.MeshTaskArgBuffer);
        ensureUAVState(slot.NodeQueueABuffer);
        ensureUAVState(slot.NodeQueueBBuffer);
        ensureUAVState(slot.QueueCountsBuffer);
        ensureUAVState(slot.DeferredNodeQueueBuffer);
        ensureUAVState(slot.SWClusterQueueBuffer);
        ensureUAVState(slot.HWClusterQueueBuffer);
        ensureUAVState(slot.ProgrammableQueueBuffer);
        ensureUAVState(slot.BVHDispatchArgsBuffer);

        const GPUBVHTraversePushConstants phase2Push{ 0u, 1u, 0u, m_EffectiveMaxQueueNodes, 1u, 0u, 0u, 0u };
        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Phase2Set, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_PreparePhase2PSO);
        commands.SetRootConstants(0u, &phase2Push, sizeof(phase2Push), nri::BindPoint::COMPUTE);
        commands.Dispatch(1u, 1u, 1u);

        commands.TransitionBuffer(slot.BVHDispatchArgsBuffer.GetNative(),
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIAccess::ArgumentBuffer,
                                  RHI::RHIPipelineStage::ComputeShader,
                                  RHI::RHIPipelineStage::Indirect);
        uavBarrier(slot.QueueCountsBuffer);
        uavBarrier(slot.DeferredNodeQueueBuffer);

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_TraverseLayout);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2TraverseSet, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Phase2TraverseSet, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_SeedPhase2PSO);
        commands.SetRootConstants(0u, &phase2Push, sizeof(phase2Push), nri::BindPoint::COMPUTE);
        commands.DispatchIndirect(
            slot.BVHDispatchArgsBuffer, 2ull * sizeof(GPUBVHDispatchArg));
        if (!commands.IsRecording()) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_RECORD_PHASE2: DispatchIndirect failed for CSSeedPhase2Queue.";
            return false;
        }

        commands.TransitionBuffer(slot.BVHDispatchArgsBuffer.GetNative(),
                                  RHI::RHIAccess::ArgumentBuffer,
                                  RHI::RHIAccess::ShaderResourceStorage,
                                  RHI::RHIPipelineStage::Indirect,
                                  RHI::RHIPipelineStage::ComputeShader);
        uavBarrier(slot.NodeQueueABuffer);
        uavBarrier(slot.QueueCountsBuffer);
        uavBarrier(*cntBuf);

        if (!RecordBVHTraversalPasses(commands, 1u)) {
            return false;
        }

        uavBarrier(*argBuf);
        uavBarrier(*cntBuf);
        uavBarrier(*lkpBuf);
        uavBarrier(slot.VisDrawRecordsBuffer);
        uavBarrier(slot.SelectedClustersBuffer);
        uavBarrier(slot.MeshTaskArgBuffer);
        uavBarrier(slot.QueueCountsBuffer);
        uavBarrier(slot.DeferredNodeQueueBuffer);
        uavBarrier(slot.SWClusterQueueBuffer);
        uavBarrier(slot.HWClusterQueueBuffer);
        uavBarrier(slot.ProgrammableQueueBuffer);
        uavBarrier(slot.BVHDispatchArgsBuffer);

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Phase2Set, nri::BindPoint::COMPUTE);
        commands.SetPipeline(m_FinalizeMeshTaskPSO);
        commands.SetRootConstants(0u, &phase2Push, sizeof(phase2Push), nri::BindPoint::COMPUTE);
        commands.Dispatch(1u, 1u, 1u);
        return true;
    }

    void GPUClusterDAGSelector::StampCompletion(RHI::RHICompletionToken token) {
        if (m_DescriptorRing.IsValid()) {
            m_DescriptorRing.StampActiveCompletion(token);
        }
        m_Prepared = false;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetVisDrawRecordsBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].VisDrawRecordsBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetSelectedClustersBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].SelectedClustersBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetMeshTaskArgBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].MeshTaskArgBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetSWClusterQueueBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].SWClusterQueueBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetHWClusterQueueBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].HWClusterQueueBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetProgrammableQueueBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].ProgrammableQueueBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetQueueDispatchArgsBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].BVHDispatchArgsBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetQueueCountsBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].QueueCountsBuffer : nullptr;
    }

    const RHI::RHIBuffer* GPUClusterDAGSelector::GetDeferredNodeQueueBuffer() const {
        return m_ActiveSlot < m_Slots.size() ? &m_Slots[m_ActiveSlot].DeferredNodeQueueBuffer : nullptr;
    }

    bool GPUClusterDAGSelector::ReadbackSelection(DAGCutTelemetry& outTelemetry,
                                                  std::vector<GPUSelectedCluster>& outClusters,
                                                  std::vector<VisDrawRecord>& outVisRecords,
                                                  std::vector<nri::DrawIndexedDesc>& outArgs) const {
        outTelemetry = {};
        outClusters.clear();
        outVisRecords.clear();
        outArgs.clear();
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;

        auto& device = RHI::RHIDevice::Get();
        if (!device.WaitIdle()) return false;

        const uint32_t batchSlot = static_cast<uint32_t>(m_ActiveSlot);
        const auto& slot = m_Slots[m_ActiveSlot];
        const auto* cntBuf = m_IndirectBatch.GetCountBuffer(batchSlot);
        const auto* argBuf = m_IndirectBatch.GetArgumentBuffer(batchSlot);
        if (!cntBuf || !argBuf) return false;

        auto readBuf = [&](const RHI::RHIBuffer& src, void* dst, uint64_t bytes) -> bool {
            if (bytes == 0ull || bytes > src.GetSize()) return false;
            RHI::RHIBufferDesc rbDesc{};
            rbDesc.Size = bytes;
            rbDesc.Usage = RHI::RHIBufferUsage::None;
            rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "ClusterDAGReadback";
            RHI::RHIBuffer rb;
            RHI::RHICommandBuffer cmd;
            if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
            cmd.KeepAlive(src.AcquireLease());
            cmd.KeepAlive(rb.AcquireLease());
            cmd.TransitionBuffer(src.GetNative(),
                                 RHI::RHIAccess::ShaderResourceStorage,
                                 RHI::RHIAccess::CopySource,
                                 RHI::RHIPipelineStage::ComputeShader,
                                 RHI::RHIPipelineStage::Copy);
            cmd.CopyBuffer(*rb.GetNative(), 0ull, *src.GetNative(), 0ull, bytes);
            cmd.TransitionBuffer(src.GetNative(),
                                 RHI::RHIAccess::CopySource,
                                 RHI::RHIAccess::ShaderResourceStorage,
                                 RHI::RHIPipelineStage::Copy,
                                 RHI::RHIPipelineStage::ComputeShader);
            if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
            const void* ptr = rb.Map(0ull, bytes);
            if (!ptr) return false;
            std::memcpy(dst, ptr, static_cast<size_t>(bytes));
            rb.Unmap();
            return true;
        };

        if (!readBuf(*cntBuf, &outTelemetry, sizeof(DAGCutTelemetry))) {
            return false;
        }
        const uint32_t emitted = std::min(outTelemetry.EmittedDrawCount, m_Desc.MaxOutputClusters);
        const uint32_t argCount = std::min(emitted, m_IndirectBatch.GetMaxDrawCount());
        if (emitted > 0u) {
            outClusters.resize(emitted);
            outVisRecords.resize(emitted);
            outArgs.resize(argCount);
            if (!readBuf(slot.SelectedClustersBuffer, outClusters.data(), static_cast<uint64_t>(emitted) * sizeof(GPUSelectedCluster)) ||
                !readBuf(slot.VisDrawRecordsBuffer, outVisRecords.data(), static_cast<uint64_t>(emitted) * sizeof(VisDrawRecord)) ||
                (argCount > 0u && !readBuf(*argBuf, outArgs.data(), static_cast<uint64_t>(argCount) * sizeof(nri::DrawIndexedDesc)))) {
                return false;
            }
        }
        return true;
    }

    bool GPUClusterDAGSelector::ReadbackQueueRouting(DAGQueueRoutingTelemetry& outQueueStats,
                                                     std::vector<uint32_t>& outSWQueue,
                                                     std::vector<uint32_t>& outHWQueue,
                                                     std::vector<uint32_t>& outProgQueue,
                                                     std::vector<GPUBVHDispatchArg>* outDispatchArgs) const {
        outQueueStats = {};
        outSWQueue.clear();
        outHWQueue.clear();
        outProgQueue.clear();
        if (outDispatchArgs) {
            outDispatchArgs->clear();
        }
        if (!IsValid() || m_ActiveSlot >= m_Slots.size()) return false;

        auto& device = RHI::RHIDevice::Get();
        if (!device.WaitIdle()) return false;

        const auto& slot = m_Slots[m_ActiveSlot];
        auto readBuf = [&](const RHI::RHIBuffer& src, void* dst, uint64_t bytes) -> bool {
            if (bytes == 0ull || bytes > src.GetSize()) return false;
            RHI::RHIBufferDesc rbDesc{};
            rbDesc.Size = bytes;
            rbDesc.Usage = RHI::RHIBufferUsage::None;
            rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "ClusterDAGQueueReadback";
            RHI::RHIBuffer rb;
            RHI::RHICommandBuffer cmd;
            if (!rb.Init(rbDesc) || !cmd.Init() || !cmd.Begin()) return false;
            cmd.KeepAlive(src.AcquireLease());
            cmd.KeepAlive(rb.AcquireLease());
            cmd.TransitionBuffer(src.GetNative(),
                                 RHI::RHIAccess::ShaderResourceStorage,
                                 RHI::RHIAccess::CopySource,
                                 RHI::RHIPipelineStage::ComputeShader,
                                 RHI::RHIPipelineStage::Copy);
            cmd.CopyBuffer(*rb.GetNative(), 0ull, *src.GetNative(), 0ull, bytes);
            cmd.TransitionBuffer(src.GetNative(),
                                 RHI::RHIAccess::CopySource,
                                 RHI::RHIAccess::ShaderResourceStorage,
                                 RHI::RHIPipelineStage::Copy,
                                 RHI::RHIPipelineStage::ComputeShader);
            if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
            const void* ptr = rb.Map(0ull, bytes);
            if (!ptr) return false;
            std::memcpy(dst, ptr, static_cast<size_t>(bytes));
            rb.Unmap();
            return true;
        };

        if (!readBuf(slot.QueueCountsBuffer, &outQueueStats, sizeof(DAGQueueRoutingTelemetry))) {
            return false;
        }
        const uint32_t swCount = std::min(outQueueStats.SWClusterCount, m_Desc.MaxOutputClusters);
        const uint32_t hwCount = std::min(outQueueStats.HWClusterCount, m_Desc.MaxOutputClusters);
        const uint32_t progCount = std::min(outQueueStats.ProgrammableClusterCount, m_Desc.MaxOutputClusters);
        if (swCount > 0u) {
            outSWQueue.resize(swCount);
            if (!readBuf(slot.SWClusterQueueBuffer, outSWQueue.data(), static_cast<uint64_t>(swCount) * sizeof(uint32_t))) {
                return false;
            }
        }
        if (hwCount > 0u) {
            outHWQueue.resize(hwCount);
            if (!readBuf(slot.HWClusterQueueBuffer, outHWQueue.data(), static_cast<uint64_t>(hwCount) * sizeof(uint32_t))) {
                return false;
            }
        }
        if (progCount > 0u) {
            outProgQueue.resize(progCount);
            if (!readBuf(slot.ProgrammableQueueBuffer, outProgQueue.data(), static_cast<uint64_t>(progCount) * sizeof(uint32_t))) {
                return false;
            }
        }
        if (outDispatchArgs) {
            outDispatchArgs->resize(6u);
            if (!readBuf(slot.BVHDispatchArgsBuffer, outDispatchArgs->data(), 6ull * sizeof(GPUBVHDispatchArg))) {
                return false;
            }
        }
        return true;
    }

} // namespace Kite
