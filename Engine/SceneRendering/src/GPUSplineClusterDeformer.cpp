#include <Kite/GPUSplineClusterDeformer.hpp>
#include <Kite/ComputeSkinningArena.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace Kite {

    namespace {
        uint64_t AlignUpSpline(uint64_t value, uint64_t alignment) noexcept {
            return (value + (alignment - 1ull)) & ~(alignment - 1ull);
        }

        struct SplineAxisMap {
            uint32_t FwdComp = 2u;
            uint32_t LatComp = 0u;
            float FwdSign = 1.0f;
            float LatSign = -1.0f;
            float AxisMin = 0.0f;
            float AxisMax = 1.0f;
            float LatSpan = 1.0f;
        };

        SplineAxisMap ResolveSplineAxisMap(uint32_t axisMode,
                                           const glm::vec3& localMin,
                                           const glm::vec3& localMax,
                                           float overrideMin,
                                           float overrideMax) noexcept {
            uint32_t resolved = axisMode;
            if (resolved == 0u) {
                const float sx = localMax.x - localMin.x;
                const float sz = localMax.z - localMin.z;
                resolved = (sz >= sx) ? 1u : 3u;
            }
            SplineAxisMap m{};
            switch (resolved) {
                case 2u: // NegZ
                    m = { 2u, 0u, -1.0f, 1.0f, localMin.z, localMax.z, std::max(0.05f, localMax.x - localMin.x) };
                    break;
                case 3u: // PosX
                    m = { 0u, 2u, 1.0f, 1.0f, localMin.x, localMax.x, std::max(0.05f, localMax.z - localMin.z) };
                    break;
                case 4u: // NegX
                    m = { 0u, 2u, -1.0f, -1.0f, localMin.x, localMax.x, std::max(0.05f, localMax.z - localMin.z) };
                    break;
                case 1u: // PosZ
                default:
                    m = { 2u, 0u, 1.0f, -1.0f, localMin.z, localMax.z, std::max(0.05f, localMax.x - localMin.x) };
                    break;
            }
            if (overrideMax > overrideMin + 1e-4f) {
                m.AxisMin = overrideMin;
                m.AxisMax = overrideMax;
            }
            return m;
        }
    } // namespace

    bool GPUSplineClusterDeformer::Init(RHI::RHIDevice& device) {
        if (m_Initialized && m_Device == &device && m_DeviceEpoch == device.GetEpoch()) {
            return true;
        }
        Shutdown();
        m_Device = &device;
        m_DeviceEpoch = device.GetEpoch();

        if (!CreatePipelines(device)) {
            Shutdown();
            return false;
        }
        for (size_t i = 0u; i < m_Slots.size(); ++i) {
            if (!EnsureSlotBuffers(m_Slots[i], i, 64u, 8u)) {
                Shutdown();
                return false;
            }
        }
        m_ComputeReady = true;
        m_Initialized = true;
        return true;
    }

    void GPUSplineClusterDeformer::Shutdown() {
        m_Pending.clear();
        m_Prepared = false;
        m_ActiveGeometryArenaBuf = nullptr;
        m_ActiveGeometryArenaLease.Reset();
        for (auto& slot : m_Slots) {
            slot.Pool.Shutdown();
            slot.SamplesBuffer.Shutdown();
            slot.DispatchCBBuffer.Shutdown();
            slot.SampleCapacity = 0u;
            slot.CBCapacitySlices = 0u;
        }
        m_DeformVerticesPSO = nullptr;
        m_RefitClustersPSO = nullptr;
        m_RefitBVHInitPSO = nullptr;
        m_RefitBVHInternalPSO = nullptr;
        m_DeformVerticesCS = {};
        m_RefitClustersCS = {};
        m_RefitBVHInitCS = {};
        m_RefitBVHInternalCS = {};
        m_Layout.Shutdown();
        m_Device = nullptr;
        m_DeviceEpoch = 0ull;
        m_ComputeReady = false;
        m_Initialized = false;
    }

    void GPUSplineClusterDeformer::ClearFrame() {
        m_Pending.clear();
        m_Prepared = false;
        m_ActiveGeometryArenaBuf = nullptr;
        m_ActiveGeometryArenaLease.Reset();
    }

    uint64_t GPUSplineClusterDeformer::EstimateRequiredArenaBytes(const RenderWorld& world) const {
        uint64_t total = 0ull;
        for (const auto& desc : world.SplineDeforms) {
            if (desc.WorldMeshIndex >= world.Meshes.size() || !desc.Samples || desc.Samples->empty()) continue;
            const auto* meshRec = world.FindMeshRecord(world.Meshes[desc.WorldMeshIndex]);
            if (!meshRec || !meshRec->NativeView || !meshRec->NativeView->IsValid()) continue;
            const auto& slices = meshRec->NativeView->GetLODSlices();
            const uint32_t v = !slices.empty() ? slices[0].VertexCount : meshRec->NativeView->GetVertexCount();
            const uint32_t idx = !slices.empty() ? slices[0].IndexCount : meshRec->NativeView->GetIndexCount();
            if (v == 0u || idx < 3u) continue;
            const uint32_t c = (idx / 3u + 63u) / 64u;
            uint32_t maxD = 0u;
            uint32_t pow4 = 1u;
            while (pow4 * 64u < c && maxD < 4u) { pow4 *= 4u; ++maxD; }
            uint32_t bvhN = 0u, lvl = 1u;
            for (uint32_t d = 0u; d <= maxD; ++d) { bvhN += lvl; lvl *= 4u; }
            total += AlignUpSpline(static_cast<uint64_t>(v) * 64ull, kArenaAlignmentBytes) +
                     AlignUpSpline(static_cast<uint64_t>(v) * 16ull, kArenaAlignmentBytes) +
                     AlignUpSpline(64ull + static_cast<uint64_t>(bvhN) * 256ull +
                                   static_cast<uint64_t>(c) * 104ull +
                                   static_cast<uint64_t>(idx) * 4ull + 128ull, kArenaAlignmentBytes);
        }
        return total;
    }

    bool GPUSplineClusterDeformer::CreatePipelines(RHI::RHIDevice& device) {
        const nri::StageBits cs = nri::StageBits::COMPUTE_SHADER;
        nri::RootDescriptorDesc rootCB{ 0u, nri::DescriptorType::CONSTANT_BUFFER, cs };

        std::array<nri::DescriptorRangeDesc, 2> s2Ranges{};
        s2Ranges[0] = { 0u, 2u, nri::DescriptorType::STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };
        s2Ranges[1] = { 2u, 1u, nri::DescriptorType::STORAGE_STRUCTURED_BUFFER, cs, nri::DescriptorRangeBits::NONE };

        nri::DescriptorSetDesc s2Set{ 2u, s2Ranges.data(), static_cast<uint32_t>(s2Ranges.size()), nri::DescriptorSetBits::NONE };
        nri::PipelineLayoutDesc pl{};
        pl.rootRegisterSpace = 0u;
        pl.rootDescriptors = &rootCB;
        pl.rootDescriptorNum = 1u;
        pl.descriptorSets = &s2Set;
        pl.descriptorSetNum = 1u;
        pl.shaderStages = cs;

        RHI::RHIAutoPipelineLayout autoCheck{};
        autoCheck.ShaderStages = cs;
        autoCheck.RootDescriptors.push_back(rootCB);
        autoCheck.DescriptorSets.push_back({ 2u, { s2Ranges[0], s2Ranges[1] } });
        const auto val = ValidateM23PipelineRootSignature(autoCheck, M23PipelineFamily::ComputeSkeletalSkinning);
        if (!val.Valid || !m_Layout.Init(pl)) {
            m_Diagnostic = std::string("GPUSplineClusterDeformer layout invalid: ") + val.Diagnostic;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        RHI::LoadedShaderSource loaded;
        std::string loadErr;
        if (!RHI::RHIShaderLibrary::Get().LoadShader("VisBufferSplineDeform.hlsl", loaded, &loadErr)) {
            m_Diagnostic = "VisBufferSplineDeform.hlsl load failed: " + loadErr;
            KITE_CORE_ERROR("{0}", m_Diagnostic);
            return false;
        }

        const RHI::RHIShaderFormat fmt = (device.GetBackend() == RHI::RHIType::Vulkan)
            ? RHI::RHIShaderFormat::SPIRV
            : RHI::RHIShaderFormat::DXIL;
        auto& compiler = RHI::RHIShaderCompiler::Get();
        auto compileEntry = [&](const char* entry, RHI::RHIShaderBytecode& outCode) -> bool {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = loaded.Source;
            cd.SourcePath = loaded.VirtualPath;
            cd.IncludeDirs = loaded.IncludeDirs;
            cd.EntryPoint = entry;
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            const auto res = compiler.Compile(cd);
            if (!res.Success) {
                m_Diagnostic = std::string("VisBufferSplineDeform ") + entry + " compile failed: " + res.ErrorMessage;
                KITE_CORE_ERROR("{0}", m_Diagnostic);
                return false;
            }
            outCode = std::move(res.Bytecode);
            return outCode.IsValid();
        };

        if (!compileEntry("CSSplineDeformVertices", m_DeformVerticesCS) ||
            !compileEntry("CSRefitSplineClusters", m_RefitClustersCS) ||
            !compileEntry("CSRefitSplineBVHInitAndLeaves", m_RefitBVHInitCS) ||
            !compileEntry("CSRefitSplineBVHInternal", m_RefitBVHInternalCS)) {
            return false;
        }

        auto createPSO = [&](const RHI::RHIShaderBytecode& code, nri::Pipeline*& outPSO) -> bool {
            RHI::RHIComputePipelineDesc pdesc{};
            pdesc.Layout = &m_Layout;
            pdesc.ComputeShader = code;
            outPSO = RHI::RHIPipelineCache::Get().GetOrCreateComputePipeline(pdesc);
            return outPSO != nullptr;
        };
        if (!createPSO(m_DeformVerticesCS, m_DeformVerticesPSO) ||
            !createPSO(m_RefitClustersCS, m_RefitClustersPSO) ||
            !createPSO(m_RefitBVHInitCS, m_RefitBVHInitPSO) ||
            !createPSO(m_RefitBVHInternalCS, m_RefitBVHInternalPSO)) {
            m_Diagnostic = "GPUSplineClusterDeformer PSO creation failed.";
            return false;
        }
        return true;
    }

    bool GPUSplineClusterDeformer::EnsureSlotBuffers(FrameSlot& slot,
                                                     size_t slotIdx,
                                                     uint32_t requiredSamples,
                                                     uint32_t requiredCBSlices) {
        const uint32_t targetSamples = std::max<uint32_t>(64u, requiredSamples);
        if (!slot.SamplesBuffer.IsValid() || slot.SampleCapacity < targetSamples) {
            uint32_t newCap = std::max<uint32_t>(64u, slot.SampleCapacity * 2u);
            while (newCap < targetSamples) newCap *= 2u;
            RHI::RHIBuffer sampBuf;
            if (!sampBuf.Init(RHI::RHIBufferDesc::Structured(
                    newCap, sizeof(RenderSplineSampleGPU), false, RHI::RHIMemoryLocation::HostUpload,
                    "SplineDeformSamples_Slot" + std::to_string(slotIdx)))) {
                return false;
            }
            slot.SamplesBuffer = std::move(sampBuf);
            slot.SampleCapacity = newCap;
        }

        const uint32_t targetSlices = std::max<uint32_t>(8u, requiredCBSlices);
        if (!slot.DispatchCBBuffer.IsValid() || slot.CBCapacitySlices < targetSlices) {
            uint32_t newSlices = std::max<uint32_t>(8u, slot.CBCapacitySlices * 2u);
            while (newSlices < targetSlices) newSlices *= 2u;
            RHI::RHIBuffer cbBuf;
            if (!cbBuf.Init(RHI::RHIBufferDesc::DynamicConstantPool(
                    newSlices, 256u, RHI::RHIMemoryLocation::HostUpload,
                    "SplineDeformCB_Slot" + std::to_string(slotIdx)))) {
                return false;
            }
            slot.DispatchCBBuffer = std::move(cbBuf);
            slot.CBCapacitySlices = newSlices;
        }

        const uint32_t neededSets = std::max<uint32_t>(4u, requiredCBSlices);
        if (!slot.Pool.IsValid() || slot.Pool.GetDesc().MaxDescriptorSets < neededSets) {
            RHI::RHIDescriptorPoolDesc poolDesc{};
            poolDesc.MaxDescriptorSets = neededSets * 2u;
            poolDesc.MaxStructuredBuffers = neededSets * 4u;
            poolDesc.MaxStorageStructuredBuffers = neededSets * 2u;
            poolDesc.DebugName = "SplineDeformPool_Slot" + std::to_string(slotIdx);
            if (!slot.Pool.Init(poolDesc)) return false;
        } else {
            slot.Pool.Reset();
        }
        return true;
    }

    bool GPUSplineClusterDeformer::PrepareFrame(size_t slotIdx,
                                                const RenderWorld& world,
                                                UnifiedGeometryArena* geometryArena,
                                                RHI::RHICommandBuffer* uploadCmd,
                                                RHI::RHIBuffer& deformedArenaBuffer,
                                                uint64_t& ioCursorBytes,
                                                uint64_t maxSlotBytes,
                                                ComputeSkinningFrameSlice& outSlice,
                                                uint32_t& ioTotalVertices,
                                                uint32_t& ioTotalClusters) {
        ClearFrame();
        outSlice.SplineMeshAllocations.assign(world.Meshes.size(), DeformedSkinAllocation{});
        outSlice.ActiveSplineCount = 0u;

        if (!IsReady() || world.SplineDeforms.empty() || !geometryArena || !geometryArena->IsValid() ||
            !geometryArena->GetBuffer() || !geometryArena->GetBuffer()->GetSRV() ||
            slotIdx >= m_Slots.size() || !deformedArenaBuffer.IsValid()) {
            return true;
        }

        struct PlannedSpline {
            uint32_t MeshIdx = 0u;
            uint32_t VertexCount = 0u;
            uint32_t IndexCount = 0u;
            uint32_t ClusterCount = 0u;
            uint32_t BVHNodeCount = 0u;
            uint32_t MaxBVHDepth = 0u;
            uint32_t SrcBaseVertex = 0u;
            uint32_t SrcBaseIndex = 0u;
            uint32_t VertByteOffset = 0u;
            uint32_t PrevPosByteOffset = 0u;
            uint32_t CBVHByteOffset = 0u;
            uint32_t BVHNodesByteOffset = 0u;
            uint32_t ClusterIndicesByteOffset = 0u;
            uint32_t DAGNodesByteOffset = 0u;
            uint32_t ParentErrorsByteOffset = 0u;
            uint32_t IndicesByteOffset = 0u;
            uint32_t TotalCBVHBytes = 0u;
            uint32_t SampleBaseOffset = 0u;
            uint32_t SampleCount = 0u;
            SplineAxisMap AxisMap{};
            const RenderSplineDeformDesc* Desc = nullptr;
            glm::vec3 ConservativeLocalMin{ 0.0f };
            glm::vec3 ConservativeLocalMax{ 0.0f };
        };

        std::vector<PlannedSpline> planned;
        std::vector<RenderSplineSampleGPU> packedSamples;
        planned.reserve(world.SplineDeforms.size());

        for (const auto& desc : world.SplineDeforms) {
            if (desc.WorldMeshIndex >= world.Meshes.size() || !desc.Samples || desc.Samples->empty()) continue;
            const auto& meshInst = world.Meshes[desc.WorldMeshIndex];
            const auto* meshRec = world.FindMeshRecord(meshInst);
            if (!meshRec || !meshRec->NativeView || !meshRec->NativeView->IsValid()) continue;

            const ArenaGeometryHandle geo = geometryArena->AdmitMeshView(meshRec->NativeView, uploadCmd);
            if (!geo.Valid || geo.VertexCount == 0u || geo.IndexCount < 3u) continue;

            const auto& slices = meshRec->NativeView->GetLODSlices();
            const uint32_t vertCount = !slices.empty() ? slices[0].VertexCount : geo.VertexCount;
            const uint32_t indexCount = !slices.empty() ? slices[0].IndexCount : geo.IndexCount;
            const uint32_t srcBaseIndex = geo.BaseIndex + (!slices.empty() ? slices[0].IndexOffset : 0u);
            const int32_t srcBaseVertexSigned = geo.BaseVertex + (!slices.empty() ? static_cast<int32_t>(slices[0].VertexOffset) : 0);
            if (vertCount == 0u || indexCount < 3u || srcBaseVertexSigned < 0) continue;

            const uint32_t totalTris = indexCount / 3u;
            const uint32_t clusterCount = (totalTris + 63u) / 64u;
            if (clusterCount == 0u) continue;

            uint32_t maxDepth = 0u;
            uint32_t pow4 = 1u;
            while (pow4 * 64u < clusterCount && maxDepth < 4u) {
                pow4 *= 4u;
                ++maxDepth;
            }
            uint32_t bvhNodeCount = 0u;
            uint32_t lvl = 1u;
            for (uint32_t d = 0u; d <= maxDepth; ++d) {
                bvhNodeCount += lvl;
                lvl *= 4u;
            }

            const uint64_t vertBytes = AlignUpSpline(static_cast<uint64_t>(vertCount) * 64ull, kArenaAlignmentBytes);
            const uint64_t prevPosBytes = AlignUpSpline(static_cast<uint64_t>(vertCount) * 16ull, kArenaAlignmentBytes);
            const uint64_t bvhNodesOff = 64ull;
            const uint64_t bvhNodesBytes = AlignUpSpline(static_cast<uint64_t>(bvhNodeCount) * 256ull, kArenaAlignmentBytes);
            const uint64_t clusterIndicesOff = bvhNodesOff + bvhNodesBytes;
            const uint64_t clusterIndicesBytes = AlignUpSpline(static_cast<uint64_t>(clusterCount) * 4ull, 16ull);
            const uint64_t dagNodesOff = clusterIndicesOff + clusterIndicesBytes;
            const uint64_t dagNodesBytes = AlignUpSpline(static_cast<uint64_t>(clusterCount) * 96ull, 16ull);
            const uint64_t parentErrOff = dagNodesOff + dagNodesBytes;
            const uint64_t parentErrBytes = AlignUpSpline(static_cast<uint64_t>(clusterCount) * 4ull, 16ull);
            const uint64_t indicesOff = parentErrOff + parentErrBytes;
            const uint64_t indicesBytes = AlignUpSpline(static_cast<uint64_t>(indexCount) * 4ull, kArenaAlignmentBytes);
            const uint64_t cbvhTotalBytes = AlignUpSpline(indicesOff + indicesBytes, kArenaAlignmentBytes);
            const uint64_t totalNeed = vertBytes + prevPosBytes + cbvhTotalBytes;

            if (ioCursorBytes + totalNeed > maxSlotBytes || ioCursorBytes + totalNeed > static_cast<uint64_t>(UINT32_MAX)) {
                continue;
            }

            const glm::vec3 srcMin = meshRec->NativeView->GetBoundingMin();
            const glm::vec3 srcMax = meshRec->NativeView->GetBoundingMax();
            const SplineAxisMap axisMap = ResolveSplineAxisMap(
                desc.DeformAxis, srcMin, srcMax, desc.SourceAxisMin, desc.SourceAxisMax);

            glm::vec3 splMin(std::numeric_limits<float>::max());
            glm::vec3 splMax(-std::numeric_limits<float>::max());
            for (const auto& smp : *desc.Samples) {
                const glm::vec3 p(smp.PositionAndArcLength);
                splMin = glm::min(splMin, p);
                splMax = glm::max(splMax, p);
            }
            const float maxHeight = std::max(std::abs(srcMin.y), std::abs(srcMax.y));
            const float padExtent = 0.5f * std::max(axisMap.LatSpan, 0.25f) + maxHeight +
                                    std::abs(desc.LateralOffset) + std::abs(desc.VerticalOffset) + 1.0f;

            PlannedSpline ps{};
            ps.MeshIdx = desc.WorldMeshIndex;
            ps.VertexCount = vertCount;
            ps.IndexCount = indexCount;
            ps.ClusterCount = clusterCount;
            ps.BVHNodeCount = bvhNodeCount;
            ps.MaxBVHDepth = maxDepth;
            ps.SrcBaseVertex = static_cast<uint32_t>(srcBaseVertexSigned);
            ps.SrcBaseIndex = srcBaseIndex;
            ps.VertByteOffset = static_cast<uint32_t>(ioCursorBytes);
            ps.PrevPosByteOffset = static_cast<uint32_t>(ioCursorBytes + vertBytes);
            ps.CBVHByteOffset = static_cast<uint32_t>(ioCursorBytes + vertBytes + prevPosBytes);
            ps.BVHNodesByteOffset = static_cast<uint32_t>(bvhNodesOff);
            ps.ClusterIndicesByteOffset = static_cast<uint32_t>(clusterIndicesOff);
            ps.DAGNodesByteOffset = static_cast<uint32_t>(dagNodesOff);
            ps.ParentErrorsByteOffset = static_cast<uint32_t>(parentErrOff);
            ps.IndicesByteOffset = static_cast<uint32_t>(indicesOff);
            ps.TotalCBVHBytes = static_cast<uint32_t>(cbvhTotalBytes);
            ps.SampleBaseOffset = static_cast<uint32_t>(packedSamples.size());
            ps.SampleCount = static_cast<uint32_t>(desc.Samples->size());
            ps.AxisMap = axisMap;
            ps.Desc = &desc;
            ps.ConservativeLocalMin = splMin - glm::vec3(padExtent);
            ps.ConservativeLocalMax = splMax + glm::vec3(padExtent);

            packedSamples.insert(packedSamples.end(), desc.Samples->begin(), desc.Samples->end());
            planned.push_back(std::move(ps));
            ioCursorBytes += totalNeed;
            ioTotalVertices += vertCount;
            ioTotalClusters += clusterCount;
        }

        if (planned.empty()) {
            return true;
        }

        auto& slot = m_Slots[slotIdx];
        const uint32_t reqSlices = static_cast<uint32_t>(planned.size()) * 2u;
        if (!EnsureSlotBuffers(slot, slotIdx, static_cast<uint32_t>(packedSamples.size()), reqSlices)) {
            m_Diagnostic = "GPUSplineClusterDeformer: EnsureSlotBuffers failed.";
            return false;
        }
        if (!slot.SamplesBuffer.UpdateData(
                packedSamples.data(),
                static_cast<uint64_t>(packedSamples.size()) * sizeof(RenderSplineSampleGPU),
                0ull)) {
            m_Diagnostic = "GPUSplineClusterDeformer: SamplesBuffer upload failed.";
            return false;
        }

        std::vector<uint8_t> cbBytes(static_cast<size_t>(reqSlices) * 256ull, 0u);
        const RHI::RHIBuffer* geoBuf = geometryArena->GetBuffer();
        for (size_t pi = 0u; pi < planned.size(); ++pi) {
            const auto& ps = planned[pi];
            const uint32_t propSliceOff = static_cast<uint32_t>(pi * 2u * 256u);
            const uint32_t finSliceOff = static_cast<uint32_t>((pi * 2u + 1u) * 256u);
            const float totalLen = ps.Desc->Samples->back().PositionAndArcLength.w;

            DispatchCBData cb{};
            cb.VertexCount = ps.VertexCount;
            cb.IndexCount = ps.IndexCount;
            cb.ClusterCount = ps.ClusterCount;
            cb.SampleCount = ps.SampleCount;
            cb.SrcBaseVertex = ps.SrcBaseVertex;
            cb.SrcBaseIndex = ps.SrcBaseIndex;
            cb.DstVertByteOffset = ps.VertByteOffset;
            cb.DstPrevPosByteOffset = ps.PrevPosByteOffset;
            cb.DstCBVHByteOffset = ps.CBVHByteOffset;
            cb.DAGNodesByteOffset = ps.DAGNodesByteOffset;
            cb.BVHNodesByteOffset = ps.BVHNodesByteOffset;
            cb.ClusterIndicesByteOffset = ps.ClusterIndicesByteOffset;
            cb.IndicesByteOffset = ps.IndicesByteOffset;
            cb.ParentErrorsByteOffset = ps.ParentErrorsByteOffset;
            cb.TotalCBVHBytes = ps.TotalCBVHBytes;
            cb.BVHNodeCount = ps.BVHNodeCount;
            cb.RootBVHNodeIndex = 0u;
            cb.MaxBVHDepth = ps.MaxBVHDepth;
            cb.PassFlags = ps.Desc->ScaleToWidth ? 1u : 0u;
            cb.SampleBaseOffset = ps.SampleBaseOffset;
            cb.FwdComp = ps.AxisMap.FwdComp;
            cb.LatComp = ps.AxisMap.LatComp;
            cb.FwdSignBits = std::bit_cast<uint32_t>(ps.AxisMap.FwdSign);
            cb.LatSignBits = std::bit_cast<uint32_t>(ps.AxisMap.LatSign);
            cb.AxisAndRange = glm::vec4(ps.AxisMap.AxisMin, ps.AxisMap.AxisMax,
                                        ps.Desc->SegmentStartArc, ps.Desc->SegmentEndArc);
            cb.OffsetsAndSpan = glm::vec4(ps.Desc->LateralOffset, ps.Desc->VerticalOffset,
                                          ps.AxisMap.LatSpan, std::max(totalLen, 1e-4f));
            std::memcpy(cbBytes.data() + propSliceOff, &cb, sizeof(cb));
            cb.PassFlags |= 2u;
            std::memcpy(cbBytes.data() + finSliceOff, &cb, sizeof(cb));

            nri::DescriptorSet* s2Set = slot.Pool.AllocateDescriptorSet(m_Layout, 0u);
            if (!s2Set ||
                !slot.Pool.UpdateStructuredBuffer(s2Set, 0u, 0u, geoBuf->GetSRV()) ||
                !slot.Pool.UpdateStructuredBuffer(s2Set, 0u, 1u, slot.SamplesBuffer.GetSRV()) ||
                !slot.Pool.UpdateStructuredBuffer(s2Set, 1u, 0u, deformedArenaBuffer.GetUAV())) {
                m_Diagnostic = "GPUSplineClusterDeformer: failed updating space2 descriptor set.";
                return false;
            }

            m_Pending.push_back({
                ps.VertexCount, ps.ClusterCount, ps.BVHNodeCount, ps.MaxBVHDepth,
                propSliceOff, finSliceOff, s2Set
            });

            const auto& meshInst = world.Meshes[ps.MeshIdx];
            auto& alloc = outSlice.SplineMeshAllocations[ps.MeshIdx];
            alloc.SkinIndex = ps.MeshIdx;
            alloc.VertexByteOffset = ps.VertByteOffset;
            alloc.PrevPosByteOffset = ps.PrevPosByteOffset;
            alloc.CBVHByteOffset = ps.CBVHByteOffset;
            alloc.CBVHByteSize = ps.TotalCBVHBytes;
            alloc.IndicesByteOffset = ps.CBVHByteOffset + ps.IndicesByteOffset;
            alloc.TotalIndexCount = ps.IndexCount;
            alloc.VertexCount = ps.VertexCount;
            alloc.ClusterCount = ps.ClusterCount;
            alloc.ConservativeLocalMin = ps.ConservativeLocalMin;
            alloc.ConservativeLocalMax = ps.ConservativeLocalMax;
            alloc.PrevWorldTransform = meshInst.HasMotionHistory ? meshInst.PrevWorldTransform : meshInst.WorldTransform;
            alloc.HasMotionHistory = meshInst.HasMotionHistory;
            alloc.Valid = true;
            ++outSlice.ActiveSplineCount;
        }

        if (!slot.DispatchCBBuffer.UpdateData(cbBytes.data(), cbBytes.size(), 0ull)) {
            ClearFrame();
            return false;
        }
        m_ActiveGeometryArenaBuf = const_cast<RHI::RHIBuffer*>(geoBuf);
        m_ActiveGeometryArenaLease = geoBuf->AcquireLease();
        m_Prepared = true;
        return true;
    }

    bool GPUSplineClusterDeformer::DeclareReads(RenderGraph& graph,
                                                std::string_view passName,
                                                size_t slotIdx) const {
        if (!HasPendingDispatches() || slotIdx >= m_Slots.size()) return true;
        const auto& slot = m_Slots[slotIdx];
        if (!graph.DeclareBuffer(passName, slot.SamplesBuffer.AcquireLease(),
                                 RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true) ||
            !graph.DeclareBuffer(passName, slot.DispatchCBBuffer.AcquireLease(),
                                 RHI::RHIAccess::ConstantBuffer, RenderGraph::Access::Read, true)) {
            return false;
        }
        if (m_ActiveGeometryArenaBuf && m_ActiveGeometryArenaBuf->IsValid()) {
            if (!graph.DeclareBuffer(passName, m_ActiveGeometryArenaBuf->AcquireLease(),
                                     RHI::RHIAccess::ShaderResourceRead, RenderGraph::Access::Read, true)) {
                return false;
            }
        }
        return true;
    }

    bool GPUSplineClusterDeformer::RecordDispatches(RHI::RHICommandBuffer& commands,
                                                    size_t slotIdx,
                                                    RHI::RHIBuffer& deformedArenaBuffer,
                                                    uint32_t* outDispatchCount) {
        if (!HasPendingDispatches() || slotIdx >= m_Slots.size() || !commands.IsRecording()) {
            return true;
        }
        auto& slot = m_Slots[slotIdx];
        nri::Buffer* arenaNative = deformedArenaBuffer.GetNative();
        if (!arenaNative || !slot.DispatchCBBuffer.GetCBV()) return false;

        commands.KeepAlive(slot.Pool.AcquireLease());
        commands.KeepAlive(slot.SamplesBuffer.AcquireLease());
        commands.KeepAlive(slot.DispatchCBBuffer.AcquireLease());
        if (m_ActiveGeometryArenaLease.IsLive()) {
            commands.KeepAlive(m_ActiveGeometryArenaLease);
        }

        commands.SetPipelineLayout(nri::BindPoint::COMPUTE, m_Layout);
        slot.Pool.Bind(commands.GetNative());

        uint32_t dispatches = 0u;
        auto barrierUAV = [&]() {
            commands.TransitionBuffer(
                arenaNative,
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIAccess::ShaderResourceStorage,
                RHI::RHIPipelineStage::ComputeShader,
                RHI::RHIPipelineStage::ComputeShader);
        };

        for (const auto& pd : m_Pending) {
            if (!pd.Space2Set) continue;
            RHI::RHIDescriptorPool::BindDescriptorSet(commands.GetNative(), 0u, pd.Space2Set, nri::BindPoint::COMPUTE);
            commands.SetRootDescriptor(0u, slot.DispatchCBBuffer.GetCBV(), pd.PropagateCBSliceOffset, nri::BindPoint::COMPUTE);

            commands.SetPipeline(m_DeformVerticesPSO);
            commands.Dispatch((pd.VertexCount + 63u) / 64u, 1u, 1u);
            ++dispatches;
            barrierUAV();

            commands.SetPipeline(m_RefitClustersPSO);
            commands.Dispatch(pd.ClusterCount, 1u, 1u);
            ++dispatches;
            barrierUAV();

            const uint32_t initCount = std::max(pd.BVHNodeCount, pd.ClusterCount);
            commands.SetPipeline(m_RefitBVHInitPSO);
            commands.Dispatch((initCount + 63u) / 64u, 1u, 1u);
            ++dispatches;
            barrierUAV();

            const uint32_t bvhGroups = (pd.BVHNodeCount + 63u) / 64u;
            const uint32_t levels = std::min<uint32_t>(pd.MaxBVHDepth + 1u, 8u);
            commands.SetPipeline(m_RefitBVHInternalPSO);
            for (uint32_t lvl = 0u; lvl < levels; ++lvl) {
                commands.Dispatch(bvhGroups, 1u, 1u);
                ++dispatches;
                barrierUAV();
            }

            commands.SetRootDescriptor(0u, slot.DispatchCBBuffer.GetCBV(), pd.FinalizeCBSliceOffset, nri::BindPoint::COMPUTE);
            commands.Dispatch(bvhGroups, 1u, 1u);
            ++dispatches;
        }
        if (outDispatchCount) {
            *outDispatchCount += dispatches;
        }
        return true;
    }

} // namespace Kite
