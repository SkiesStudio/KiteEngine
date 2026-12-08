#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Log.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>

namespace Kite::RHI {

    static_assert(sizeof(RHISkinnedVertex3D) == 48, "RHISkinnedVertex3D must remain 48 bytes");

    namespace {
        bool ValidateSkinnedMeshInputs(std::span<const RHISkinnedVertex3D> vertices,
                                       std::span<const uint32_t> indices,
                                       std::span<const RHISkinnedSubmesh> submeshes,
                                       const std::string& debugName) {
            if (vertices.empty() || indices.empty()) {
                KITE_CORE_ERROR("RHISkinnedMesh failed: vertex or index span is empty ('{0}').", debugName);
                return false;
            }
            if (vertices.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max()) ||
                indices.size() > static_cast<size_t>(std::numeric_limits<uint32_t>::max())) {
                KITE_CORE_ERROR("RHISkinnedMesh failed: vertex/index count overflow ('{0}').", debugName);
                return false;
            }
            for (const auto& v : vertices) {
                if (!std::isfinite(v.Position.x) || !std::isfinite(v.Position.y) || !std::isfinite(v.Position.z)) {
                    KITE_CORE_ERROR("RHISkinnedMesh failed: non-finite vertex position ('{0}').", debugName);
                    return false;
                }
            }
            const size_t vertCount = vertices.size();
            for (uint32_t idx : indices) {
                if (static_cast<size_t>(idx) >= vertCount) {
                    KITE_CORE_ERROR("RHISkinnedMesh failed: index {0} >= vertex count {1} ('{2}').",
                                    idx, vertCount, debugName);
                    return false;
                }
            }
            const uint64_t totalIdx = static_cast<uint64_t>(indices.size());
            const uint64_t totalVerts = static_cast<uint64_t>(vertices.size());
            for (size_t i = 0; i < submeshes.size(); ++i) {
                const auto& sub = submeshes[i];
                if (sub.IndexCount == 0 ||
                    static_cast<uint64_t>(sub.IndexOffset) + static_cast<uint64_t>(sub.IndexCount) > totalIdx) {
                    KITE_CORE_ERROR("RHISkinnedMesh failed: submesh {0} index range out of bounds ('{1}').",
                                    i, debugName);
                    return false;
                }
                if (static_cast<uint64_t>(sub.VertexOffset) > totalVerts ||
                    (sub.VertexCount > 0 &&
                     static_cast<uint64_t>(sub.VertexOffset) + static_cast<uint64_t>(sub.VertexCount) > totalVerts)) {
                    KITE_CORE_ERROR("RHISkinnedMesh failed: submesh {0} vertex range out of bounds ('{1}').",
                                    i, debugName);
                    return false;
                }
            }
            return true;
        }

        void PopulateDefaultSubmeshIfEmpty(std::vector<RHISkinnedSubmesh>& submeshes,
                                           std::span<const RHISkinnedSubmesh> provided,
                                           uint32_t vertexCount,
                                           uint32_t indexCount,
                                           const glm::vec3& bMin,
                                           const glm::vec3& bMax,
                                           const std::string& debugName) {
            submeshes.assign(provided.begin(), provided.end());
            if (submeshes.empty()) {
                RHISkinnedSubmesh def;
                def.Name = debugName.empty() ? "MainSubmesh" : debugName;
                def.SlotId = "slot_0";
                def.MaterialSlotIndex = 0;
                def.IndexOffset = 0;
                def.IndexCount = indexCount;
                def.VertexOffset = 0;
                def.VertexCount = vertexCount;
                def.BoundingMin = bMin;
                def.BoundingMax = bMax;
                submeshes.push_back(std::move(def));
            }
        }
    } // namespace

    void RHISkinnedMeshView::Bind(RHICommandBuffer& commands) const {
        if (!IsValid() || !commands.KeepAlive(m_Vertices) || !commands.KeepAlive(m_Indices)) {
            return;
        }
        commands.SetVertexBuffer(0, m_VertexBuffer, 0, sizeof(RHISkinnedVertex3D));
        commands.SetIndexBuffer(m_IndexBuffer, 0, nri::IndexType::UINT32);
    }

    void RHISkinnedMeshView::Draw(RHICommandBuffer& commands, uint32_t instances) const {
        if (!IsValid() || instances == 0) return;
        commands.DrawIndexed(m_IndexCount, instances, 0, 0, 0);
    }

    void RHISkinnedMeshView::DrawSubmesh(RHICommandBuffer& commands, uint32_t submeshIndex, uint32_t instances) const {
        if (!IsValid() || instances == 0 || submeshIndex >= m_Submeshes.size()) return;
        const auto& sub = m_Submeshes[submeshIndex];
        commands.DrawIndexed(sub.IndexCount, instances, sub.IndexOffset, static_cast<int32_t>(sub.VertexOffset), 0);
    }

    RHISkinnedMesh::~RHISkinnedMesh() {
        Shutdown();
    }

    RHISkinnedMesh::RHISkinnedMesh(RHISkinnedMesh&& other) noexcept
        : m_VertexBuffer(std::move(other.m_VertexBuffer))
        , m_IndexBuffer(std::move(other.m_IndexBuffer))
        , m_ClusterMetadataBuffer(std::move(other.m_ClusterMetadataBuffer))
        , m_VertexCount(other.m_VertexCount)
        , m_IndexCount(other.m_IndexCount)
        , m_ClusterCount(other.m_ClusterCount)
        , m_ClusterBlobBytes(other.m_ClusterBlobBytes)
        , m_ClusterHeaderWords(other.m_ClusterHeaderWords)
        , m_Submeshes(std::move(other.m_Submeshes))
        , m_BoundingMin(other.m_BoundingMin)
        , m_BoundingMax(other.m_BoundingMax)
        , m_DebugName(std::move(other.m_DebugName))
        , m_MorphDeltas(std::move(other.m_MorphDeltas))
        , m_MorphSourceId(other.m_MorphSourceId) {
        other.m_VertexCount = 0;
        other.m_IndexCount = 0;
        other.m_ClusterCount = 0;
        other.m_ClusterBlobBytes = 0;
        other.m_ClusterHeaderWords = {};
        other.m_MorphSourceId = 0ull;
    }

    RHISkinnedMesh& RHISkinnedMesh::operator=(RHISkinnedMesh&& other) noexcept {
        if (this != &other) {
            Shutdown();
            m_VertexBuffer = std::move(other.m_VertexBuffer);
            m_IndexBuffer = std::move(other.m_IndexBuffer);
            m_ClusterMetadataBuffer = std::move(other.m_ClusterMetadataBuffer);
            m_VertexCount = other.m_VertexCount;
            m_IndexCount = other.m_IndexCount;
            m_ClusterCount = other.m_ClusterCount;
            m_ClusterBlobBytes = other.m_ClusterBlobBytes;
            m_ClusterHeaderWords = other.m_ClusterHeaderWords;
            m_Submeshes = std::move(other.m_Submeshes);
            m_BoundingMin = other.m_BoundingMin;
            m_BoundingMax = other.m_BoundingMax;
            m_DebugName = std::move(other.m_DebugName);
            m_MorphDeltas = std::move(other.m_MorphDeltas);
            m_MorphSourceId = other.m_MorphSourceId;
            other.m_VertexCount = 0;
            other.m_IndexCount = 0;
            other.m_ClusterCount = 0;
            other.m_ClusterBlobBytes = 0;
            other.m_ClusterHeaderWords = {};
            other.m_MorphSourceId = 0ull;
        }
        return *this;
    }

    void RHISkinnedMesh::Shutdown() {
        m_ClusterMetadataBuffer.Shutdown();
        m_VertexBuffer.Shutdown();
        m_IndexBuffer.Shutdown();
        m_VertexCount = 0;
        m_IndexCount = 0;
        m_ClusterCount = 0;
        m_ClusterBlobBytes = 0;
        m_ClusterHeaderWords = {};
        m_Submeshes.clear();
        m_BoundingMin = glm::vec3(0.0f);
        m_BoundingMax = glm::vec3(0.0f);
        m_MorphDeltas.clear();
        m_MorphSourceId = 0ull;
    }

    void RHISkinnedMesh::UpdateBoundingBox(std::span<const RHISkinnedVertex3D> vertices) {
        if (vertices.empty()) {
            m_BoundingMin = glm::vec3(0.0f);
            m_BoundingMax = glm::vec3(0.0f);
            return;
        }
        glm::vec3 bMin(1e9f);
        glm::vec3 bMax(-1e9f);
        for (const auto& v : vertices) {
            bMin = glm::min(bMin, v.Position);
            bMax = glm::max(bMax, v.Position);
        }
        m_BoundingMin = bMin;
        m_BoundingMax = bMax;
    }

    bool RHISkinnedMesh::Init(std::span<const RHISkinnedVertex3D> vertices,
                              std::span<const uint32_t> indices,
                              std::span<const RHISkinnedSubmesh> submeshes,
                              const std::string& debugName) {
        if (!ValidateSkinnedMeshInputs(vertices, indices, submeshes, debugName)) {
            return false;
        }
        if (!RHIDevice::Get().CanCreateResources()) {
            KITE_CORE_ERROR("RHISkinnedMesh::Init failed: RHI device is not ready for resource creation ('{0}').",
                            debugName);
            return false;
        }

        RHISkinnedMesh candidate;
        candidate.m_DebugName = debugName.empty() ? "SkinnedMesh" : debugName;
        candidate.m_VertexCount = static_cast<uint32_t>(vertices.size());
        candidate.m_IndexCount = static_cast<uint32_t>(indices.size());
        candidate.UpdateBoundingBox(vertices);

        const uint64_t vbSize = static_cast<uint64_t>(vertices.size()) * sizeof(RHISkinnedVertex3D);
        const uint64_t ibSize = static_cast<uint64_t>(indices.size()) * sizeof(uint32_t);

        RHIBufferDesc vbDesc = RHIBufferDesc::Vertex(vbSize, RHIMemoryLocation::DeviceUpload, candidate.m_DebugName + "_VB");
        vbDesc.Usage = RHIBufferUsage::Vertex | RHIBufferUsage::ShaderResource;
        if (RHIDevice::Get().HasRayTracingInterface()) vbDesc.Usage |= RHIBufferUsage::AccelerationStructureBuildInput;
        vbDesc.StructureStride = sizeof(RHISkinnedVertex3D);
        if (!candidate.m_VertexBuffer.Init(vbDesc, vertices.data())) {
            KITE_CORE_ERROR("RHISkinnedMesh::Init failed: VertexBuffer creation failed ('{0}').", candidate.m_DebugName);
            return false;
        }

        RHIBufferDesc ibDesc = RHIBufferDesc::Index(ibSize, RHIMemoryLocation::DeviceUpload, candidate.m_DebugName + "_IB");
        ibDesc.Usage = RHIBufferUsage::Index | RHIBufferUsage::ShaderResource;
        if (RHIDevice::Get().HasRayTracingInterface()) ibDesc.Usage |= RHIBufferUsage::AccelerationStructureBuildInput;
        ibDesc.StructureStride = sizeof(uint32_t);
        if (!candidate.m_IndexBuffer.Init(ibDesc, indices.data())) {
            KITE_CORE_ERROR("RHISkinnedMesh::Init failed: IndexBuffer creation failed ('{0}').", candidate.m_DebugName);
            return false;
        }

        PopulateDefaultSubmeshIfEmpty(candidate.m_Submeshes, submeshes, candidate.m_VertexCount,
                                      candidate.m_IndexCount, candidate.m_BoundingMin, candidate.m_BoundingMax,
                                      candidate.m_DebugName);
        *this = std::move(candidate);
        return true;
    }

    bool RHISkinnedMesh::StreamUpload(RHIStreamer& streamer,
                                      RHICommandBuffer& cmdBuffer,
                                      std::span<const RHISkinnedVertex3D> vertices,
                                      std::span<const uint32_t> indices,
                                      std::span<const RHISkinnedSubmesh> submeshes,
                                      const std::string& debugName) {
        if (!streamer.IsValid() || !cmdBuffer.IsValid() || !cmdBuffer.IsRecording()) {
            KITE_CORE_ERROR("RHISkinnedMesh::StreamUpload failed: invalid streamer or non-recording command buffer ('{0}').",
                            debugName);
            return false;
        }
        if (!ValidateSkinnedMeshInputs(vertices, indices, submeshes, debugName)) {
            return false;
        }
        if (!RHIDevice::Get().CanCreateResources()) {
            return false;
        }

        RHISkinnedMesh candidate;
        candidate.m_DebugName = debugName.empty() ? "SkinnedMesh" : debugName;
        candidate.m_VertexCount = static_cast<uint32_t>(vertices.size());
        candidate.m_IndexCount = static_cast<uint32_t>(indices.size());
        candidate.UpdateBoundingBox(vertices);

        const uint64_t vbSize = static_cast<uint64_t>(vertices.size()) * sizeof(RHISkinnedVertex3D);
        const uint64_t ibSize = static_cast<uint64_t>(indices.size()) * sizeof(uint32_t);

        RHIBufferDesc vbDesc = RHIBufferDesc::Vertex(vbSize, RHIMemoryLocation::Device, candidate.m_DebugName + "_VB");
        vbDesc.Usage = RHIBufferUsage::Vertex | RHIBufferUsage::ShaderResource;
        if (RHIDevice::Get().HasRayTracingInterface()) vbDesc.Usage |= RHIBufferUsage::AccelerationStructureBuildInput;
        vbDesc.StructureStride = sizeof(RHISkinnedVertex3D);
        if (!candidate.m_VertexBuffer.Init(vbDesc)) {
            return false;
        }

        RHIBufferDesc ibDesc = RHIBufferDesc::Index(ibSize, RHIMemoryLocation::Device, candidate.m_DebugName + "_IB");
        ibDesc.Usage = RHIBufferUsage::Index | RHIBufferUsage::ShaderResource;
        if (RHIDevice::Get().HasRayTracingInterface()) ibDesc.Usage |= RHIBufferUsage::AccelerationStructureBuildInput;
        ibDesc.StructureStride = sizeof(uint32_t);
        if (!candidate.m_IndexBuffer.Init(ibDesc)) {
            return false;
        }

        RHICopyBatch copyBatch = streamer.BeginCopyBatch();
        if (!copyBatch ||
            !streamer.StreamBufferUpload(copyBatch, candidate.m_VertexBuffer, 0, vertices.data(), vbSize) ||
            !streamer.StreamBufferUpload(copyBatch, candidate.m_IndexBuffer, 0, indices.data(), ibSize)) {
            return false;
        }

        cmdBuffer.TransitionBuffer(candidate.m_VertexBuffer.GetNative(), RHIAccess::None, RHIAccess::CopyDest,
                                   RHIPipelineStage::AllCommands, RHIPipelineStage::Copy);
        cmdBuffer.TransitionBuffer(candidate.m_IndexBuffer.GetNative(), RHIAccess::None, RHIAccess::CopyDest,
                                   RHIPipelineStage::AllCommands, RHIPipelineStage::Copy);

        streamer.CmdCopyStreamedData(cmdBuffer, copyBatch);

        cmdBuffer.TransitionBuffer(candidate.m_VertexBuffer.GetNative(), RHIAccess::CopyDest, RHIAccess::VertexBuffer,
                                   RHIPipelineStage::Copy, RHIPipelineStage::VertexShader);
        cmdBuffer.TransitionBuffer(candidate.m_IndexBuffer.GetNative(), RHIAccess::CopyDest, RHIAccess::IndexBuffer,
                                   RHIPipelineStage::Copy, RHIPipelineStage::IndexInput);

        PopulateDefaultSubmeshIfEmpty(candidate.m_Submeshes, submeshes, candidate.m_VertexCount,
                                      candidate.m_IndexCount, candidate.m_BoundingMin, candidate.m_BoundingMax,
                                      candidate.m_DebugName);
        *this = std::move(candidate);
        return true;
    }

    bool RHISkinnedMesh::InitClusterMetadata(std::span<const uint8_t> packedSCLUBlob, uint32_t clusterCount) {
        if (!IsValid() || packedSCLUBlob.empty() || !RHIDevice::Get().CanCreateResources()) {
            return false;
        }
        const uint32_t alignedSize = static_cast<uint32_t>((packedSCLUBlob.size() + 15u) & ~15ull);
        std::vector<uint8_t> paddedBlob(alignedSize, 0u);
        std::memcpy(paddedBlob.data(), packedSCLUBlob.data(), packedSCLUBlob.size());

        RHIBufferDesc scluDesc{};
        scluDesc.Size = paddedBlob.size();
        scluDesc.StructureStride = 0u;
        scluDesc.Usage = RHIBufferUsage::ShaderResource;
        scluDesc.MemoryLocation = RHIMemoryLocation::DeviceUpload;
        scluDesc.ByteAddress = true;
        scluDesc.DebugName = (m_DebugName.empty() ? "SkinnedMesh" : m_DebugName) + "_SCLU";

        RHIBuffer candidate;
        if (!candidate.Init(scluDesc, paddedBlob.data())) {
            KITE_CORE_ERROR("RHISkinnedMesh::InitClusterMetadata failed for '{0}'.", m_DebugName);
            return false;
        }
        m_ClusterMetadataBuffer = std::move(candidate);
        m_ClusterCount = clusterCount;
        m_ClusterBlobBytes = static_cast<uint32_t>(paddedBlob.size());
        m_ClusterHeaderWords = {};
        if (packedSCLUBlob.size() >= sizeof(uint32_t) * m_ClusterHeaderWords.size()) {
            std::memcpy(m_ClusterHeaderWords.data(), packedSCLUBlob.data(), sizeof(uint32_t) * m_ClusterHeaderWords.size());
        }
        return true;
    }

    void RHISkinnedMesh::SetMorphDeltas(std::span<const RHIMorphCSRDelta> deltas) {
        m_MorphDeltas.assign(deltas.begin(), deltas.end());
        if (m_MorphDeltas.empty()) {
            m_MorphSourceId = 0ull;
        } else {
            static std::atomic<uint64_t> s_NextMorphSourceId{ 1ull };
            m_MorphSourceId = s_NextMorphSourceId.fetch_add(1ull, std::memory_order_relaxed);
        }
    }

    std::shared_ptr<const RHISkinnedMeshView> RHISkinnedMesh::CaptureView() const {
        if (!IsValid()) return {};
        auto view = std::make_shared<RHISkinnedMeshView>();
        view->m_Vertices = m_VertexBuffer.AcquireLease();
        view->m_Indices = m_IndexBuffer.AcquireLease();
        view->m_VertexBuffer = m_VertexBuffer.GetNative();
        view->m_IndexBuffer = m_IndexBuffer.GetNative();
        view->m_SourceVertexSRV = m_VertexBuffer.GetSRV();
        view->m_SourceIndexSRV = m_IndexBuffer.GetSRV();
        if (m_ClusterMetadataBuffer.IsValid()) {
            view->m_ClusterMetadata = m_ClusterMetadataBuffer.AcquireLease();
            view->m_ClusterMetadataBuffer = m_ClusterMetadataBuffer.GetNative();
            view->m_ClusterMetadataSRV = m_ClusterMetadataBuffer.GetSRV();
            view->m_ClusterCount = m_ClusterCount;
            view->m_ClusterBlobBytes = m_ClusterBlobBytes;
            view->m_ClusterHeaderWords = m_ClusterHeaderWords;
        }
        view->m_VertexCount = m_VertexCount;
        view->m_IndexCount = m_IndexCount;
        view->m_Submeshes = m_Submeshes;
        view->m_BoundingMin = m_BoundingMin;
        view->m_BoundingMax = m_BoundingMax;
        view->m_MorphDeltas = m_MorphDeltas;
        view->m_MorphSourceId = m_MorphSourceId;
        return view;
    }

    void RHISkinnedMesh::Bind(RHICommandBuffer& cmdBuffer) const {
        if (!IsValid()) return;
        cmdBuffer.SetVertexBuffer(0, m_VertexBuffer, 0, sizeof(RHISkinnedVertex3D));
        cmdBuffer.SetIndexBuffer(m_IndexBuffer, 0, nri::IndexType::UINT32);
    }

    void RHISkinnedMesh::Draw(RHICommandBuffer& cmdBuffer, uint32_t instanceCount) const {
        if (!IsValid() || instanceCount == 0 || m_IndexCount == 0) return;
        cmdBuffer.DrawIndexed(m_IndexCount, instanceCount, 0, 0, 0);
    }

    void RHISkinnedMesh::DrawSubmesh(RHICommandBuffer& cmdBuffer, uint32_t submeshIndex, uint32_t instanceCount) const {
        if (!IsValid() || instanceCount == 0 || submeshIndex >= m_Submeshes.size()) return;
        const auto& sub = m_Submeshes[submeshIndex];
        cmdBuffer.DrawIndexed(sub.IndexCount, instanceCount, sub.IndexOffset, static_cast<int32_t>(sub.VertexOffset), 0);
    }

}
