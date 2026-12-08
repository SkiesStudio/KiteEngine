#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/Log.hpp>
#include <cmath>
#include <algorithm>

namespace Kite::RHI {
    std::shared_ptr<const RHIMeshView> RHIMesh::CaptureView() const {
        if(!IsValid())return {};
        auto view=std::make_shared<RHIMeshView>();
        view->m_Vertices=m_VertexBuffer.AcquireLease();view->m_Indices=m_IndexBuffer.AcquireLease();
        view->m_VertexBuffer=m_VertexBuffer.GetNative();view->m_IndexBuffer=m_IndexBuffer.GetNative();
        view->m_VertexCount=m_VertexCount;
        view->m_IndexCount=m_IndexCount;view->m_SubmeshCount=m_Submeshes.size();
        view->m_Submeshes=m_Submeshes;
        view->m_LODSlices=m_LODSlices;
        if (view->m_LODSlices.empty() && m_IndexCount > 0u) {
            RHIMeshLODSlice slice{};
            slice.IndexOffset = 0u;
            slice.IndexCount = m_IndexCount;
            slice.VertexOffset = 0u;
            slice.VertexCount = m_VertexCount;
            slice.BoundingMin = m_BoundingMin;
            slice.BoundingMax = m_BoundingMax;
            view->m_LODSlices.push_back(slice);
        }
        view->m_BoundingMin=m_BoundingMin;view->m_BoundingMax=m_BoundingMax;
        return view;
    }
    void RHIMeshView::Bind(RHICommandBuffer& commands) const {
        if(!IsValid()||!commands.KeepAlive(m_Vertices)||!commands.KeepAlive(m_Indices))return;
        commands.SetVertexBuffer(0,m_VertexBuffer,0,sizeof(RHIVertex3D));
        commands.SetIndexBuffer(m_IndexBuffer,0,nri::IndexType::UINT32);
    }
    void RHIMeshView::Draw(RHICommandBuffer& commands,uint32_t instances) const {
        DrawLOD(commands, 0u, instances);
    }
    void RHIMeshView::DrawLOD(RHICommandBuffer& commands, uint32_t lodIndex, uint32_t instances) const {
        if(!IsValid()) return;
        const auto& slice = GetLODSlice(lodIndex);
        if (slice.IndexCount == 0u) {
            commands.DrawIndexed(m_IndexCount, instances, 0u, 0, 0);
            return;
        }
        commands.DrawIndexed(slice.IndexCount, instances, slice.IndexOffset, static_cast<int32_t>(slice.VertexOffset), 0);
    }
    void RHIMeshView::DrawSubmesh(RHICommandBuffer& commands, uint32_t submeshIndex, uint32_t instances) const {
        if (!IsValid() || submeshIndex >= m_Submeshes.size()) return;
        const auto& sub = m_Submeshes[submeshIndex];
        if (sub.IndexCount == 0u) return;
        commands.DrawIndexed(sub.IndexCount, instances, sub.IndexOffset, static_cast<int32_t>(sub.VertexOffset), 0);
    }
    uint32_t RHIMeshView::GetLODIndexCount(uint32_t lodIndex) const {
        if (m_LODSlices.empty()) return m_IndexCount;
        const auto& slice = GetLODSlice(lodIndex);
        return slice.IndexCount > 0u ? slice.IndexCount : m_IndexCount;
    }
    uint32_t RHIMeshView::GetTotalVertexCount() const {
        uint32_t total = m_VertexCount;
        for (const auto& s : m_LODSlices) {
            total = std::max(total, s.VertexOffset + s.VertexCount);
        }
        return total;
    }
    uint32_t RHIMeshView::GetTotalIndexCount() const {
        uint32_t total = m_IndexCount;
        for (const auto& s : m_LODSlices) {
            total = std::max(total, s.IndexOffset + s.IndexCount);
        }
        return total;
    }
    const RHIMeshLODSlice& RHIMeshView::GetLODSlice(uint32_t lodIndex) const {
        static const RHIMeshLODSlice s_Empty{};
        if (m_LODSlices.empty()) return s_Empty;
        const uint32_t clamped = std::min(lodIndex, static_cast<uint32_t>(m_LODSlices.size() - 1u));
        return m_LODSlices[clamped];
    }

    RHIMesh::~RHIMesh() {
        Shutdown();
    }

    RHIMesh::RHIMesh(RHIMesh&& other) noexcept
        : m_VertexBuffer(std::move(other.m_VertexBuffer))
        , m_IndexBuffer(std::move(other.m_IndexBuffer))
        , m_VertexCount(other.m_VertexCount)
        , m_IndexCount(other.m_IndexCount)
        , m_Submeshes(std::move(other.m_Submeshes))
        , m_LODSlices(std::move(other.m_LODSlices))
        , m_BoundingMin(other.m_BoundingMin)
        , m_BoundingMax(other.m_BoundingMax)
        , m_DebugName(std::move(other.m_DebugName))
    {
        other.m_VertexCount = 0;
        other.m_IndexCount = 0;
    }

    RHIMesh& RHIMesh::operator=(RHIMesh&& other) noexcept {
        if (this != &other) {
            Shutdown();
            m_VertexBuffer = std::move(other.m_VertexBuffer);
            m_IndexBuffer = std::move(other.m_IndexBuffer);
            m_VertexCount = other.m_VertexCount;
            m_IndexCount = other.m_IndexCount;
            m_Submeshes = std::move(other.m_Submeshes);
            m_LODSlices = std::move(other.m_LODSlices);
            m_BoundingMin = other.m_BoundingMin;
            m_BoundingMax = other.m_BoundingMax;
            m_DebugName = std::move(other.m_DebugName);

            other.m_VertexCount = 0;
            other.m_IndexCount = 0;
        }
        return *this;
    }

    void RHIMesh::Shutdown() {
        m_VertexBuffer.Shutdown();
        m_IndexBuffer.Shutdown();
        m_VertexCount = 0;
        m_IndexCount = 0;
        m_Submeshes.clear();
        m_LODSlices.clear();
        m_BoundingMin = glm::vec3(0.0f);
        m_BoundingMax = glm::vec3(0.0f);
    }

    void RHIMesh::UpdateBoundingBox(const std::vector<RHIVertex3D>& vertices) {
        if (vertices.empty()) {
            m_BoundingMin = glm::vec3(0.0f);
            m_BoundingMax = glm::vec3(0.0f);
            return;
        }

        m_BoundingMin = glm::vec3(1e9f);
        m_BoundingMax = glm::vec3(-1e9f);
        for (const auto& v : vertices) {
            m_BoundingMin = glm::min(m_BoundingMin, v.Position);
            m_BoundingMax = glm::max(m_BoundingMax, v.Position);
        }
    }

    bool RHIMesh::Init(const std::vector<RHIVertex3D>& vertices, const std::vector<uint32_t>& indices, const std::string& debugName) {
        if (vertices.empty() || indices.empty() || vertices.size() > INT32_MAX || indices.size() > UINT32_MAX ||
            std::any_of(indices.begin(), indices.end(), [&](uint32_t index) { return index >= vertices.size(); }) ||
            std::any_of(vertices.begin(), vertices.end(), [](const RHIVertex3D& vertex) {
                return !std::isfinite(vertex.Position.x) || !std::isfinite(vertex.Position.y) || !std::isfinite(vertex.Position.z);
            })) {
            KITE_CORE_ERROR("RHIMesh::Init failed: Vertex or Index array is empty! (Mesh: '{0}')", debugName);
            return false;
        }

        RHIMesh candidate;
        candidate.m_DebugName = debugName;
        candidate.m_VertexCount = static_cast<uint32_t>(vertices.size());
        candidate.m_IndexCount = static_cast<uint32_t>(indices.size());
        candidate.UpdateBoundingBox(vertices);

        uint64_t vbSize = static_cast<uint64_t>(vertices.size() * sizeof(RHIVertex3D));
        uint64_t ibSize = static_cast<uint64_t>(indices.size() * sizeof(uint32_t));

        // Direct upload to DeviceUpload VRAM
        RHIBufferDesc vbDesc = RHIBufferDesc::Vertex(vbSize, RHIMemoryLocation::DeviceUpload, debugName + "_VB");
        if (RHIDevice::Get().HasRayTracingInterface()) vbDesc.Usage |= RHIBufferUsage::AccelerationStructureBuildInput;
        if (!candidate.m_VertexBuffer.Init(vbDesc, vertices.data())) {
            KITE_CORE_ERROR("RHIMesh::Init failed: Could not allocate Vertex Buffer for '{0}'!", debugName);
            return false;
        }

        RHIBufferDesc ibDesc = RHIBufferDesc::Index(ibSize, RHIMemoryLocation::DeviceUpload, debugName + "_IB");
        if (RHIDevice::Get().HasRayTracingInterface()) ibDesc.Usage |= RHIBufferUsage::AccelerationStructureBuildInput;
        if (!candidate.m_IndexBuffer.Init(ibDesc, indices.data())) {
            KITE_CORE_ERROR("RHIMesh::Init failed: Could not allocate Index Buffer for '{0}'!", debugName);
            return false;
        }

        if (candidate.m_Submeshes.empty()) {
            RHISubmesh defaultSubmesh;
            defaultSubmesh.Name = debugName.empty() ? "MainSubmesh" : debugName;
            defaultSubmesh.IndexOffset = 0;
            defaultSubmesh.IndexCount = candidate.m_IndexCount;
            defaultSubmesh.VertexOffset = 0;
            defaultSubmesh.VertexCount = candidate.m_VertexCount;
            defaultSubmesh.BoundingMin = candidate.m_BoundingMin;
            defaultSubmesh.BoundingMax = candidate.m_BoundingMax;
            candidate.m_Submeshes.push_back(defaultSubmesh);
        }
        RHIMeshLODSlice baseSlice{};
        baseSlice.IndexOffset = 0u;
        baseSlice.IndexCount = candidate.m_IndexCount;
        baseSlice.VertexOffset = 0u;
        baseSlice.VertexCount = candidate.m_VertexCount;
        baseSlice.BoundingMin = candidate.m_BoundingMin;
        baseSlice.BoundingMax = candidate.m_BoundingMax;
        candidate.m_LODSlices.push_back(baseSlice);

        *this = std::move(candidate);
        return true;
    }

    bool RHIMesh::InitWithLODs(const std::vector<RHIMeshLODLevelInput>& levels, const std::string& debugName) {
        if (levels.empty()) {
            return false;
        }
        auto isValidLevel = [](const RHIMeshLODLevelInput& level) -> bool {
            if (level.Vertices.empty() || level.Indices.empty() ||
                level.Vertices.size() > INT32_MAX || level.Indices.size() > UINT32_MAX) {
                return false;
            }
            for (const uint32_t idx : level.Indices) {
                if (idx >= level.Vertices.size()) return false;
            }
            for (const auto& v : level.Vertices) {
                if (!std::isfinite(v.Position.x) || !std::isfinite(v.Position.y) || !std::isfinite(v.Position.z)) {
                    return false;
                }
            }
            return true;
        };
        if (!isValidLevel(levels[0])) {
            KITE_CORE_ERROR("RHIMesh::InitWithLODs failed: invalid LOD0 geometry for '{0}'!", debugName);
            return false;
        }

        std::vector<RHIVertex3D> combinedVertices;
        std::vector<uint32_t> combinedIndices;
        std::vector<RHIMeshLODSlice> slices;
        slices.reserve(levels.size());

        glm::vec3 unionMin(1e9f);
        glm::vec3 unionMax(-1e9f);
        for (size_t lodIdx = 0; lodIdx < levels.size(); ++lodIdx) {
            const auto& level = levels[lodIdx];
            if (!isValidLevel(level)) {
                break;
            }
            const size_t nextVertTotal = combinedVertices.size() + level.Vertices.size();
            const size_t nextIdxTotal = combinedIndices.size() + level.Indices.size();
            if (nextVertTotal > static_cast<size_t>(INT32_MAX) || nextIdxTotal > static_cast<size_t>(UINT32_MAX)) {
                break;
            }
            RHIMeshLODSlice slice{};
            slice.VertexOffset = static_cast<uint32_t>(combinedVertices.size());
            slice.VertexCount = static_cast<uint32_t>(level.Vertices.size());
            slice.IndexOffset = static_cast<uint32_t>(combinedIndices.size());
            slice.IndexCount = static_cast<uint32_t>(level.Indices.size());
            slice.RelativeError = level.RelativeError;
            slice.ObjectSpaceError = level.ObjectSpaceError;
            glm::vec3 lMin(1e9f), lMax(-1e9f);
            for (const auto& v : level.Vertices) {
                lMin = glm::min(lMin, v.Position);
                lMax = glm::max(lMax, v.Position);
            }
            slice.BoundingMin = lMin;
            slice.BoundingMax = lMax;
            unionMin = glm::min(unionMin, lMin);
            unionMax = glm::max(unionMax, lMax);

            combinedVertices.insert(combinedVertices.end(), level.Vertices.begin(), level.Vertices.end());
            combinedIndices.insert(combinedIndices.end(), level.Indices.begin(), level.Indices.end());
            slices.push_back(slice);
        }

        RHIMesh candidate;
        candidate.m_DebugName = debugName;
        candidate.m_VertexCount = slices[0].VertexCount;
        candidate.m_IndexCount = slices[0].IndexCount;
        candidate.m_BoundingMin = unionMin;
        candidate.m_BoundingMax = unionMax;
        candidate.m_LODSlices = std::move(slices);

        const uint64_t vbSize = static_cast<uint64_t>(combinedVertices.size() * sizeof(RHIVertex3D));
        const uint64_t ibSize = static_cast<uint64_t>(combinedIndices.size() * sizeof(uint32_t));

        RHIBufferDesc vbDesc = RHIBufferDesc::Vertex(vbSize, RHIMemoryLocation::DeviceUpload, debugName + "_VB");
        if (RHIDevice::Get().HasRayTracingInterface()) vbDesc.Usage |= RHIBufferUsage::AccelerationStructureBuildInput;
        if (!candidate.m_VertexBuffer.Init(vbDesc, combinedVertices.data())) {
            KITE_CORE_ERROR("RHIMesh::InitWithLODs failed: Could not allocate Vertex Buffer for '{0}'!", debugName);
            return false;
        }

        RHIBufferDesc ibDesc = RHIBufferDesc::Index(ibSize, RHIMemoryLocation::DeviceUpload, debugName + "_IB");
        if (RHIDevice::Get().HasRayTracingInterface()) ibDesc.Usage |= RHIBufferUsage::AccelerationStructureBuildInput;
        if (!candidate.m_IndexBuffer.Init(ibDesc, combinedIndices.data())) {
            KITE_CORE_ERROR("RHIMesh::InitWithLODs failed: Could not allocate Index Buffer for '{0}'!", debugName);
            return false;
        }

        RHISubmesh defaultSubmesh;
        defaultSubmesh.Name = debugName.empty() ? "MainSubmesh" : debugName;
        defaultSubmesh.IndexOffset = 0u;
        defaultSubmesh.IndexCount = candidate.m_IndexCount;
        defaultSubmesh.VertexOffset = 0u;
        defaultSubmesh.VertexCount = candidate.m_VertexCount;
        defaultSubmesh.BoundingMin = candidate.m_BoundingMin;
        defaultSubmesh.BoundingMax = candidate.m_BoundingMax;
        candidate.m_Submeshes.push_back(defaultSubmesh);

        *this = std::move(candidate);
        return true;
    }

    bool RHIMesh::StreamUpload(RHIStreamer& streamer, RHICommandBuffer& cmdBuffer,
                              const std::vector<RHIVertex3D>& vertices, const std::vector<uint32_t>& indices,
                              const std::string& debugName) {
        if (!streamer.IsValid() || !cmdBuffer.IsValid() || !cmdBuffer.IsRecording()) {
            KITE_CORE_ERROR("RHIMesh::StreamUpload failed: Invalid streamer or command buffer is not recording!");
            return false;
        }

        if (vertices.empty() || indices.empty() || vertices.size() > INT32_MAX || indices.size() > UINT32_MAX ||
            std::any_of(indices.begin(), indices.end(), [&](uint32_t index) { return index >= vertices.size(); }) ||
            std::any_of(vertices.begin(), vertices.end(), [](const RHIVertex3D& vertex) {
                return !std::isfinite(vertex.Position.x) || !std::isfinite(vertex.Position.y) || !std::isfinite(vertex.Position.z);
            })) {
            KITE_CORE_ERROR("RHIMesh::StreamUpload failed: Vertex or Index array is empty! (Mesh: '{0}')", debugName);
            return false;
        }

        RHIMesh candidate;
        candidate.m_DebugName = debugName;
        candidate.m_VertexCount = static_cast<uint32_t>(vertices.size());
        candidate.m_IndexCount = static_cast<uint32_t>(indices.size());
        candidate.UpdateBoundingBox(vertices);

        uint64_t vbSize = static_cast<uint64_t>(vertices.size() * sizeof(RHIVertex3D));
        uint64_t ibSize = static_cast<uint64_t>(indices.size() * sizeof(uint32_t));

        // Allocate Device-local high performance VRAM buffers
        RHIBufferDesc vbDesc = RHIBufferDesc::Vertex(vbSize, RHIMemoryLocation::Device, debugName + "_VB");
        if (RHIDevice::Get().HasRayTracingInterface()) vbDesc.Usage |= RHIBufferUsage::AccelerationStructureBuildInput;
        if (!candidate.m_VertexBuffer.Init(vbDesc)) {
            KITE_CORE_ERROR("RHIMesh::StreamUpload: Device-local VB allocation failed for '{0}'!", debugName);
            return false;
        }

        RHIBufferDesc ibDesc = RHIBufferDesc::Index(ibSize, RHIMemoryLocation::Device, debugName + "_IB");
        if (RHIDevice::Get().HasRayTracingInterface()) ibDesc.Usage |= RHIBufferUsage::AccelerationStructureBuildInput;
        if (!candidate.m_IndexBuffer.Init(ibDesc)) {
            KITE_CORE_ERROR("RHIMesh::StreamUpload: Device-local IB allocation failed for '{0}'!", debugName);
            return false;
        }

        // Staged upload via RHIStreamer
        RHICopyBatch copyBatch = streamer.BeginCopyBatch();
        if (!copyBatch || !streamer.StreamBufferUpload(copyBatch, candidate.m_VertexBuffer, 0, vertices.data(), vbSize) ||
            !streamer.StreamBufferUpload(copyBatch, candidate.m_IndexBuffer, 0, indices.data(), ibSize)) return false;
        // Failed unconsumed batches are discarded by EndFrame, never recorded.

        // Transition destination buffers to CopyDest state before copy
        cmdBuffer.TransitionBuffer(candidate.m_VertexBuffer.GetNative(), RHIAccess::None, RHIAccess::CopyDest,
                                   RHIPipelineStage::AllCommands, RHIPipelineStage::Copy);
        cmdBuffer.TransitionBuffer(candidate.m_IndexBuffer.GetNative(), RHIAccess::None, RHIAccess::CopyDest,
                                   RHIPipelineStage::AllCommands, RHIPipelineStage::Copy);

        // Record GPU copy command
        streamer.CmdCopyStreamedData(cmdBuffer, copyBatch);

        // Transition destination buffers to Vertex/Index input state
        cmdBuffer.TransitionBuffer(candidate.m_VertexBuffer.GetNative(), RHIAccess::CopyDest, RHIAccess::VertexBuffer,
                                   RHIPipelineStage::Copy, RHIPipelineStage::VertexShader);
        cmdBuffer.TransitionBuffer(candidate.m_IndexBuffer.GetNative(), RHIAccess::CopyDest, RHIAccess::IndexBuffer,
                                   RHIPipelineStage::Copy, RHIPipelineStage::IndexInput);

        if (candidate.m_Submeshes.empty()) {
            RHISubmesh defaultSubmesh;
            defaultSubmesh.Name = debugName.empty() ? "MainSubmesh" : debugName;
            defaultSubmesh.IndexOffset = 0;
            defaultSubmesh.IndexCount = candidate.m_IndexCount;
            defaultSubmesh.VertexOffset = 0;
            defaultSubmesh.VertexCount = candidate.m_VertexCount;
            defaultSubmesh.BoundingMin = candidate.m_BoundingMin;
            defaultSubmesh.BoundingMax = candidate.m_BoundingMax;
            candidate.m_Submeshes.push_back(defaultSubmesh);
        }
        RHIMeshLODSlice baseSlice{};
        baseSlice.IndexOffset = 0u;
        baseSlice.IndexCount = candidate.m_IndexCount;
        baseSlice.VertexOffset = 0u;
        baseSlice.VertexCount = candidate.m_VertexCount;
        baseSlice.BoundingMin = candidate.m_BoundingMin;
        baseSlice.BoundingMax = candidate.m_BoundingMax;
        candidate.m_LODSlices.push_back(baseSlice);

        *this = std::move(candidate);
        return true;
    }

    void RHIMesh::Bind(RHICommandBuffer& cmdBuffer) const {
        if (!IsValid()) return;
        cmdBuffer.SetVertexBuffer(0, m_VertexBuffer, 0, sizeof(RHIVertex3D));
        cmdBuffer.SetIndexBuffer(m_IndexBuffer, 0, nri::IndexType::UINT32);
    }

    const RHIMeshLODSlice& RHIMesh::GetLODSlice(uint32_t lodIndex) const {
        static const RHIMeshLODSlice s_Empty{};
        if (m_LODSlices.empty()) return s_Empty;
        const uint32_t clamped = std::min(lodIndex, static_cast<uint32_t>(m_LODSlices.size() - 1u));
        return m_LODSlices[clamped];
    }

    void RHIMesh::Draw(RHICommandBuffer& cmdBuffer, uint32_t instanceCount) const {
        DrawLOD(cmdBuffer, 0u, instanceCount);
    }

    void RHIMesh::DrawLOD(RHICommandBuffer& cmdBuffer, uint32_t lodIndex, uint32_t instanceCount) const {
        if (!IsValid() || m_IndexCount == 0) return;
        const auto& slice = GetLODSlice(lodIndex);
        if (slice.IndexCount == 0u) {
            cmdBuffer.DrawIndexed(m_IndexCount, instanceCount, 0u, 0, 0);
            return;
        }
        cmdBuffer.DrawIndexed(slice.IndexCount, instanceCount, slice.IndexOffset, static_cast<int32_t>(slice.VertexOffset), 0);
    }

    void RHIMesh::DrawSubmesh(RHICommandBuffer& cmdBuffer, uint32_t submeshIndex, uint32_t instanceCount) const {
        if (!IsValid() || submeshIndex >= m_Submeshes.size()) return;
        const auto& sub = m_Submeshes[submeshIndex];
        cmdBuffer.DrawIndexed(sub.IndexCount, instanceCount, sub.IndexOffset, static_cast<int32_t>(sub.VertexOffset), 0);
    }

    // --- Procedural Geometry Generators ---

} // namespace Kite::RHI
