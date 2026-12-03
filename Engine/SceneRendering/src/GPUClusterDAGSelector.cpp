#include <Kite/GPUClusterDAGSelector.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace Kite {

    GPUClusterDAGSelector::~GPUClusterDAGSelector() {
        Shutdown();
    }

    bool GPUClusterDAGSelector::IsValid() const {
        return m_Initialized &&
               m_Layout.IsValid() &&
               m_ClearPSO != nullptr &&
               m_SelectPSO != nullptr &&
               m_FinalizeMeshTaskPSO != nullptr &&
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
        m_Desc.MaxInstances = std::clamp(m_Desc.MaxInstances, 1u, 65536u);
        m_Desc.MaxOutputClusters = std::clamp(m_Desc.MaxOutputClusters, 1u, kVisBufferMaxDrawRecords);
        m_Desc.FrameSlotCount = std::clamp(m_Desc.FrameSlotCount, 1u, 8u);

        RHI::RHIIndirectCommandBatchDesc batchDesc{};
        batchDesc.MaxDrawCount = m_Desc.MaxOutputClusters;
        batchDesc.FrameSlotCount = m_Desc.FrameSlotCount;
        batchDesc.CommandStride = sizeof(nri::DrawIndexedDesc);
        batchDesc.RequestedMode = m_Desc.RequestedCountMode;
        batchDesc.ByteAddress = false;
        batchDesc.CountCapacity = kClusterDAGTelemetryCount;
        batchDesc.EnableInstanceLookup = true;
        batchDesc.MaxInstanceLookupCount = m_Desc.MaxOutputClusters;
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
        m_ActiveArenaLease.Reset();
        m_ActiveInstancesLease.Reset();

        m_Slots.clear();
        m_DescriptorRing.Shutdown();
        m_IndirectBatch.Shutdown();
        m_ClearPSO = nullptr;
        m_SelectPSO = nullptr;
        m_FinalizeMeshTaskPSO = nullptr;
        m_ClearCS = {};
        m_SelectCS = {};
        m_FinalizeMeshTaskCS = {};
        m_Layout.Shutdown();

        m_DeviceEpoch = 0ull;
        m_Initialized = false;
    }

    bool GPUClusterDAGSelector::CreatePipeline() {
        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        nri::RootDescriptorDesc rootCutCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs }; // b0, space0 (2 DWORDs)

        std::array<nri::DescriptorRangeDesc, 2> space2Ranges{};
        space2Ranges[0] = { 0u, 6u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE }; // u0..u5
        space2Ranges[1] = { 6u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };         // t6

        nri::DescriptorRangeDesc space8Range{ 0u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

        std::array<nri::DescriptorSetDesc, 2> sets{};
        sets[0] = { 2u, space2Ranges.data(), static_cast<uint32_t>(space2Ranges.size()) };
        sets[1] = { 8u, &space8Range, 1u };

        nri::PipelineLayoutDesc pl{};
        pl.rootRegisterSpace = 0u;
        pl.rootDescriptors = &rootCutCB;
        pl.rootDescriptorNum = 1u;
        pl.descriptorSets = sets.data();
        pl.descriptorSetNum = static_cast<uint32_t>(sets.size());
        pl.shaderStages = cs;

        RHI::RHIAutoPipelineLayout autoCheck;
        autoCheck.ShaderStages = cs;
        autoCheck.RootDescriptors.push_back(rootCutCB);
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
        if (!m_Layout.Init(pl)) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: failed creating pipeline layout.";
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
        if (!RHI::RHIShaderLibrary::Get().LoadShader("ClusterDAGCutSelect.hlsl", loaded, &loadErr)) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: failed to load ClusterDAGCutSelect.hlsl: " + loadErr;
            return false;
        }

        auto compile = [&](const char* entry, RHI::RHIShaderBytecode& out) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            const auto res = compiler.Compile(cd);
            if (!res.Success) {
                m_Diagnostic = std::string("CLUSTER_DAG_SELECTOR_SHADER(") + entry + "): " + res.ErrorMessage;
                return false;
            }
            out = res.Bytecode;
            return out.IsValid();
        };

        if (!compile("CSClear", m_ClearCS) ||
            !compile("CSSelectCut", m_SelectCS) ||
            !compile("CSFinalizeMeshTaskArg", m_FinalizeMeshTaskCS)) {
            return false;
        }

        RHI::RHIComputePipelineDesc clearDesc{};
        clearDesc.Layout = &m_Layout;
        clearDesc.ComputeShader = m_ClearCS;
        m_ClearPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(clearDesc);

        RHI::RHIComputePipelineDesc selDesc{};
        selDesc.Layout = &m_Layout;
        selDesc.ComputeShader = m_SelectCS;
        m_SelectPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(selDesc);

        RHI::RHIComputePipelineDesc finDesc{};
        finDesc.Layout = &m_Layout;
        finDesc.ComputeShader = m_FinalizeMeshTaskCS;
        m_FinalizeMeshTaskPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(finDesc);

        if (!m_ClearPSO || !m_SelectPSO || !m_FinalizeMeshTaskPSO) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: failed creating compute PSOs.";
            return false;
        }
        return true;
    }

    bool GPUClusterDAGSelector::InitSlots() {
        RHI::RHIDescriptorRingDesc ringDesc{};
        ringDesc.MinSlots = m_Desc.FrameSlotCount;
        ringDesc.MaxSlots = m_Desc.FrameSlotCount;
        ringDesc.PoolDesc.MaxDescriptorSets = 4u;
        ringDesc.PoolDesc.MaxStructuredBuffers = 12u;
        ringDesc.PoolDesc.MaxStorageBuffers = 12u;
        ringDesc.PoolDesc.MaxStorageStructuredBuffers = 16u;
        ringDesc.DebugName = m_Desc.DebugName + "_DescRing";
        if (!m_DescriptorRing.Init(ringDesc)) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: descriptor ring init failed.";
            return false;
        }

        m_Slots.resize(m_DescriptorRing.GetSlotCount());
        const std::vector<uint8_t> zerosCB(256u, 0u);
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

            if (!s.CutConstantsCB.Init(RHI::RHIBufferDesc::Constant(
                    256u, RHI::RHIMemoryLocation::HostUpload, m_Desc.DebugName + "_CutCB_" + std::to_string(i)), zerosCB.data()) ||
                !s.InputsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_Desc.MaxInstances, sizeof(DAGInstanceInput), false, RHI::RHIMemoryLocation::HostUpload,
                    m_Desc.DebugName + "_Inputs_" + std::to_string(i))) ||
                !s.VisDrawRecordsBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_Desc.MaxOutputClusters, sizeof(VisDrawRecord), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_VisRecords_" + std::to_string(i))) ||
                !s.SelectedClustersBuffer.Init(RHI::RHIBufferDesc::Structured(
                    m_Desc.MaxOutputClusters, sizeof(GPUSelectedCluster), true, RHI::RHIMemoryLocation::Device,
                    m_Desc.DebugName + "_SelectedClusters_" + std::to_string(i))) ||
                !s.MeshTaskArgBuffer.Init(meshArgDesc)) {
                m_Diagnostic = "CLUSTER_DAG_SELECTOR_INIT: failed allocating per-slot buffers.";
                return false;
            }

            s.Space2Set = pool->AllocateDescriptorSet(m_Layout, 0u);
            s.Space8Set = pool->AllocateDescriptorSet(m_Layout, 1u);
            if (!s.Space2Set || !s.Space8Set) {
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
                                        const RHI::RHIBuffer& instancesBuffer) {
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
            uploadConst.Budgets.w = kClusterDAGMaxGPUNodesPerMesh;
        }
        uploadConst.FlagsAndArena.y = static_cast<uint32_t>(geometryArena.GetSize());

        if (!slot.CutConstantsCB.UpdateData(&uploadConst, sizeof(DAGCutConstants))) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_PREPARE: failed updating CutConstantsCB.";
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
        if (!argBuf || !cntBuf || !lkpBuf) return false;

        std::vector<nri::Descriptor*> space2UAVs = {
            argBuf->GetUAV(),
            cntBuf->GetUAV(),
            lkpBuf->GetUAV(),
            slot.VisDrawRecordsBuffer.GetUAV(),
            slot.SelectedClustersBuffer.GetUAV(),
            slot.MeshTaskArgBuffer.GetUAV()
        };
        std::vector<nri::Descriptor*> space2SRVs = { slot.InputsBuffer.GetSRV() };
        std::vector<nri::Descriptor*> space8SRVs = { instancesBuffer.GetSRV(), geometryArena.GetSRV() };

        if (!pool->UpdateBufferRange(slot.Space2Set, 0u, 0u, space2UAVs) ||
            !pool->UpdateBufferRange(slot.Space2Set, 1u, 0u, space2SRVs) ||
            !pool->UpdateBufferRange(slot.Space8Set, 0u, 0u, space8SRVs)) {
            m_Diagnostic = "CLUSTER_DAG_SELECTOR_PREPARE: failed updating descriptor sets.";
            return false;
        }

        m_PreparedInstanceCount = static_cast<uint32_t>(inputs.size());
        m_ActiveArenaLease = geometryArena.AcquireLease();
        m_ActiveInstancesLease = instancesBuffer.AcquireLease();
        m_Prepared = true;
        return true;
    }

    bool GPUClusterDAGSelector::DeclareSelectPass(RenderGraph& graph,
                                                  std::string_view passName,
                                                  const RHI::RHIBuffer& geometryArena,
                                                  const RHI::RHIBuffer& instancesBuffer) const {
        if (!m_Prepared || m_ActiveSlot >= m_Slots.size()) return false;
        graph.AddPass(std::string(passName), {});
        return DeclareSelectReads(graph, passName, geometryArena, instancesBuffer);
    }

    bool GPUClusterDAGSelector::DeclareSelectReads(RenderGraph& graph,
                                                   std::string_view passName,
                                                   const RHI::RHIBuffer& geometryArena,
                                                   const RHI::RHIBuffer& instancesBuffer) const {
        if (!m_Prepared || m_ActiveSlot >= m_Slots.size()) return false;
        const auto& slot = m_Slots[m_ActiveSlot];
        const uint32_t batchSlot = static_cast<uint32_t>(m_ActiveSlot);
        return graph.RequirePassFeatures(passName, M23GraphContract::RequiredFeaturesForPass(M23GraphContract::M23PassKind::ClusterCutAndPhase1Cull)) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::UnifiedGeometryArena,
                                                   geometryArena.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                   RenderGraph::Access::Read, true) &&
               M23GraphContract::DeclareBufferRole(graph, passName, M23GraphContract::M23GraphResourceRole::InstanceStream,
                                                   instancesBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead,
                                                   RenderGraph::Access::Read, true) &&
               graph.DeclareBuffer(passName, slot.InputsBuffer.AcquireLease(), RHI::RHIAccess::ShaderResourceRead) &&
               graph.DeclareBuffer(passName, slot.CutConstantsCB.AcquireLease(), RHI::RHIAccess::ConstantBuffer) &&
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
                                   RHI::RHIAccess::ShaderResourceStorage, RenderGraph::Access::Write, false);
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
        commands.KeepAlive(m_ActiveInstancesLease);
        commands.KeepAlive(slot.CutConstantsCB.AcquireLease());
        commands.KeepAlive(slot.InputsBuffer.AcquireLease());
        commands.KeepAlive(slot.VisDrawRecordsBuffer.AcquireLease());
        commands.KeepAlive(slot.SelectedClustersBuffer.AcquireLease());
        commands.KeepAlive(slot.MeshTaskArgBuffer.AcquireLease());
        commands.KeepAlive(m_IndirectBatch.AcquireArgumentLease(batchSlot));
        commands.KeepAlive(m_IndirectBatch.AcquireCountLease(batchSlot));
        commands.KeepAlive(m_IndirectBatch.AcquireInstanceLookupLease(batchSlot));

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
        pool->Bind(commands.GetNative());
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, slot.Space2Set, nri::BindPoint::COMPUTE);
        RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 1u, slot.Space8Set, nri::BindPoint::COMPUTE);
        commands.SetRootDescriptor(0u, slot.CutConstantsCB.GetCBV(), 0u, nri::BindPoint::COMPUTE);

        commands.SetPipeline(m_ClearPSO);
        const uint32_t clearGroups = std::max(1u, (m_Desc.MaxOutputClusters + 63u) / 64u);
        commands.Dispatch(clearGroups, 1u, 1u);

        if (m_PreparedInstanceCount > 0u) {
            commands.TransitionBuffer(argBuf->GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
            commands.TransitionBuffer(cntBuf->GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
            commands.TransitionBuffer(lkpBuf->GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
            commands.TransitionBuffer(slot.MeshTaskArgBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

            commands.SetPipeline(m_SelectPSO);
            commands.Dispatch(m_PreparedInstanceCount, 1u, 1u);

            commands.TransitionBuffer(cntBuf->GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);
            commands.TransitionBuffer(slot.MeshTaskArgBuffer.GetNative(), RHI::RHIAccess::ShaderResourceStorage, RHI::RHIAccess::ShaderResourceStorage,
                                      RHI::RHIPipelineStage::ComputeShader, RHI::RHIPipelineStage::ComputeShader);

            commands.SetPipeline(m_FinalizeMeshTaskPSO);
            commands.Dispatch(1u, 1u, 1u);
        }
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
            cmd.CopyBuffer(*rb.GetNative(), 0ull, *src.GetNative(), 0ull, bytes);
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
        if (emitted > 0u) {
            outClusters.resize(emitted);
            outVisRecords.resize(emitted);
            outArgs.resize(emitted);
            if (!readBuf(slot.SelectedClustersBuffer, outClusters.data(), static_cast<uint64_t>(emitted) * sizeof(GPUSelectedCluster)) ||
                !readBuf(slot.VisDrawRecordsBuffer, outVisRecords.data(), static_cast<uint64_t>(emitted) * sizeof(VisDrawRecord)) ||
                !readBuf(*argBuf, outArgs.data(), static_cast<uint64_t>(emitted) * sizeof(nri::DrawIndexedDesc))) {
                return false;
            }
        }
        return true;
    }

} // namespace Kite
