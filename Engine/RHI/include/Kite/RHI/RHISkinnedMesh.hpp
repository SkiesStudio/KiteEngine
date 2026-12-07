#pragma once
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <Kite/RHI/RHIStreamer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIMorphDeltaArena.hpp>

#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Kite::RHI {

    struct RHISkinnedSubmesh {
        std::string Name = "Submesh";
        std::string SlotId;
        uint32_t MaterialSlotIndex = 0;
        uint32_t IndexOffset = 0;
        uint32_t IndexCount = 0;
        uint32_t VertexOffset = 0;
        uint32_t VertexCount = 0;
        glm::vec3 BoundingMin{ 0.0f };
        glm::vec3 BoundingMax{ 0.0f };
    };

    // Immutable skinned mesh generation captured without GPU work.
    // Retains independent vertex/index leases that survive wrapper replacement or shutdown.
    class RHISkinnedMeshView {
    public:
        bool IsValid() const { return m_Vertices.IsLive() && m_Indices.IsLive() && m_IndexCount > 0; }
        uint64_t GetDeviceEpoch() const { return m_Vertices.GetHandle().Epoch; }

        void Bind(RHICommandBuffer& commands) const;
        void Draw(RHICommandBuffer& commands, uint32_t instances = 1) const;
        void DrawSubmesh(RHICommandBuffer& commands, uint32_t submeshIndex, uint32_t instances = 1) const;

        uint32_t GetVertexCount() const { return m_VertexCount; }
        uint32_t GetIndexCount() const { return m_IndexCount; }
        size_t GetSubmeshCount() const { return m_Submeshes.size(); }
        const std::vector<RHISkinnedSubmesh>& GetSubmeshes() const { return m_Submeshes; }
        const glm::vec3& GetBoundingMin() const { return m_BoundingMin; }
        const glm::vec3& GetBoundingMax() const { return m_BoundingMax; }
        RHIResourceHandle GetVertexHandle() const { return m_Vertices.GetHandle(); }
        RHIResourceHandle GetIndexHandle() const { return m_Indices.GetHandle(); }
        nri::Buffer* GetVertexBufferNative() const { return m_VertexBuffer; }
        nri::Buffer* GetIndexBufferNative() const { return m_IndexBuffer; }
        nri::Descriptor* GetSourceVertexSRV() const { return m_Vertices.IsLive() ? m_SourceVertexSRV : nullptr; }
        nri::Descriptor* GetSourceIndexSRV() const { return m_Indices.IsLive() ? m_SourceIndexSRV : nullptr; }
        RHIResourceLease AcquireVertexLease() const { return m_Vertices; }
        RHIResourceLease AcquireIndexLease() const { return m_Indices; }

        bool HasClusterMetadata() const { return m_ClusterMetadata.IsLive() && m_ClusterMetadataSRV != nullptr; }
        nri::Descriptor* GetClusterMetadataSRV() const { return HasClusterMetadata() ? m_ClusterMetadataSRV : nullptr; }
        nri::Buffer* GetClusterMetadataBufferNative() const { return HasClusterMetadata() ? m_ClusterMetadataBuffer : nullptr; }
        RHIResourceHandle GetClusterMetadataHandle() const { return m_ClusterMetadata.GetHandle(); }
        RHIResourceLease AcquireClusterMetadataLease() const { return m_ClusterMetadata; }
        uint32_t GetClusterCount() const { return m_ClusterCount; }
        uint32_t GetClusterMetadataByteSize() const { return m_ClusterBlobBytes; }
        const std::array<uint32_t, 20>& GetClusterHeaderWords() const { return m_ClusterHeaderWords; }

        bool HasMorphDeltas() const { return !m_MorphDeltas.empty() && m_MorphSourceId != 0ull; }
        std::span<const RHIMorphCSRDelta> GetMorphDeltas() const { return m_MorphDeltas; }
        uint64_t GetMorphSourceId() const { return m_MorphSourceId; }

    private:
        friend class RHISkinnedMesh;
        RHIResourceLease m_Vertices;
        RHIResourceLease m_Indices;
        RHIResourceLease m_ClusterMetadata;
        nri::Buffer* m_VertexBuffer = nullptr;
        nri::Buffer* m_IndexBuffer = nullptr;
        nri::Buffer* m_ClusterMetadataBuffer = nullptr;
        nri::Descriptor* m_SourceVertexSRV = nullptr;
        nri::Descriptor* m_SourceIndexSRV = nullptr;
        nri::Descriptor* m_ClusterMetadataSRV = nullptr;
        uint32_t m_VertexCount = 0;
        uint32_t m_IndexCount = 0;
        uint32_t m_ClusterCount = 0;
        uint32_t m_ClusterBlobBytes = 0;
        std::array<uint32_t, 20> m_ClusterHeaderWords{};
        std::vector<RHISkinnedSubmesh> m_Submeshes;
        glm::vec3 m_BoundingMin{ 0.0f };
        glm::vec3 m_BoundingMax{ 0.0f };
        std::vector<RHIMorphCSRDelta> m_MorphDeltas;
        uint64_t m_MorphSourceId = 0ull;
    };

    class RHISkinnedMesh {
    public:
        KITE_API RHISkinnedMesh() = default;
        KITE_API ~RHISkinnedMesh();

        RHISkinnedMesh(const RHISkinnedMesh&) = delete;
        RHISkinnedMesh& operator=(const RHISkinnedMesh&) = delete;

        KITE_API RHISkinnedMesh(RHISkinnedMesh&& other) noexcept;
        KITE_API RHISkinnedMesh& operator=(RHISkinnedMesh&& other) noexcept;

        // Synchronous VRAM allocation & upload (96-byte RHISkinnedVertex3D, Vertex | SRV).
        KITE_API bool Init(std::span<const RHISkinnedVertex3D> vertices,
                  std::span<const uint32_t> indices,
                  std::span<const RHISkinnedSubmesh> submeshes = {},
                  const std::string& debugName = "SkinnedMesh");

        // Staged upload to Device-local VRAM via RHIStreamer.
        KITE_API bool StreamUpload(RHIStreamer& streamer,
                          RHICommandBuffer& cmdBuffer,
                          std::span<const RHISkinnedVertex3D> vertices,
                          std::span<const uint32_t> indices,
                          std::span<const RHISkinnedSubmesh> submeshes = {},
                          const std::string& debugName = "SkinnedMesh");

        KITE_API bool InitClusterMetadata(std::span<const uint8_t> packedSCLUBlob, uint32_t clusterCount = 0u);
        KITE_API void SetMorphDeltas(std::span<const RHIMorphCSRDelta> deltas);

        KITE_API void Shutdown();
        KITE_API std::shared_ptr<const RHISkinnedMeshView> CaptureView() const;

        KITE_API void Bind(RHICommandBuffer& cmdBuffer) const;
        KITE_API void Draw(RHICommandBuffer& cmdBuffer, uint32_t instanceCount = 1) const;
        KITE_API void DrawSubmesh(RHICommandBuffer& cmdBuffer, uint32_t submeshIndex, uint32_t instanceCount = 1) const;

        bool IsValid() const { return m_VertexBuffer.IsValid() && m_IndexBuffer.IsValid() && m_IndexCount > 0; }
        uint64_t GetDeviceEpoch() const { return m_VertexBuffer.AcquireLease().GetHandle().Epoch; }

        const RHIBuffer& GetVertexBuffer() const { return m_VertexBuffer; }
        const RHIBuffer& GetIndexBuffer() const { return m_IndexBuffer; }
        const RHIBuffer& GetClusterMetadataBuffer() const { return m_ClusterMetadataBuffer; }
        nri::Descriptor* GetSourceVertexSRV() const { return m_VertexBuffer.GetSRV(); }
        nri::Descriptor* GetSourceIndexSRV() const { return m_IndexBuffer.GetSRV(); }
        bool HasClusterMetadata() const { return m_ClusterMetadataBuffer.IsValid() && m_ClusterMetadataBuffer.GetSRV() != nullptr; }
        nri::Descriptor* GetClusterMetadataSRV() const { return m_ClusterMetadataBuffer.GetSRV(); }
        uint32_t GetClusterCount() const { return m_ClusterCount; }
        uint32_t GetClusterMetadataByteSize() const { return m_ClusterBlobBytes; }
        const std::array<uint32_t, 20>& GetClusterHeaderWords() const { return m_ClusterHeaderWords; }
        bool HasMorphDeltas() const { return !m_MorphDeltas.empty() && m_MorphSourceId != 0ull; }
        std::span<const RHIMorphCSRDelta> GetMorphDeltas() const { return m_MorphDeltas; }
        uint64_t GetMorphSourceId() const { return m_MorphSourceId; }
        uint32_t GetVertexCount() const { return m_VertexCount; }
        uint32_t GetIndexCount() const { return m_IndexCount; }
        const std::vector<RHISkinnedSubmesh>& GetSubmeshes() const { return m_Submeshes; }
        size_t GetSubmeshCount() const { return m_Submeshes.size(); }
        const glm::vec3& GetBoundingMin() const { return m_BoundingMin; }
        const glm::vec3& GetBoundingMax() const { return m_BoundingMax; }
        const std::string& GetDebugName() const { return m_DebugName; }

    private:
        void UpdateBoundingBox(std::span<const RHISkinnedVertex3D> vertices);

        RHIBuffer m_VertexBuffer;
        RHIBuffer m_IndexBuffer;
        RHIBuffer m_ClusterMetadataBuffer;
        uint32_t m_VertexCount = 0;
        uint32_t m_IndexCount = 0;
        uint32_t m_ClusterCount = 0;
        uint32_t m_ClusterBlobBytes = 0;
        std::array<uint32_t, 20> m_ClusterHeaderWords{};
        std::vector<RHISkinnedSubmesh> m_Submeshes;
        glm::vec3 m_BoundingMin{ 0.0f };
        glm::vec3 m_BoundingMax{ 0.0f };
        std::string m_DebugName;
        std::vector<RHIMorphCSRDelta> m_MorphDeltas;
        uint64_t m_MorphSourceId = 0ull;
    };

}
