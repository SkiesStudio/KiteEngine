#pragma once
#include <Kite/Export.hpp>

#include <Kite/CryptoHash.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticMeshLOD.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    struct KiteMeshSource;

    inline constexpr uint32_t kStaticMeshletSchemaVersion      = 1u;
    inline constexpr uint32_t kStaticMeshletDefaultMaxVertices = 64u;
    inline constexpr uint32_t kStaticMeshletDefaultMaxTriangles = 126u;
    inline constexpr uint32_t kStaticMeshletHardMaxVertices    = 256u;
    inline constexpr uint32_t kStaticMeshletHardMaxTriangles   = 512u;

    inline constexpr uint32_t kStaticMeshletFlagConeCullable       = 1u << 0;
    inline constexpr uint32_t kStaticMeshletFlagHasOpenBorder      = 1u << 1;
    inline constexpr uint32_t kStaticMeshletFlagHasMaterialSeam    = 1u << 2;
    inline constexpr uint32_t kStaticMeshletFlagHasClusterBoundary = 1u << 3;

    inline constexpr uint8_t kStaticMeshletVertexBoundaryCluster      = 1u << 0;
    inline constexpr uint8_t kStaticMeshletVertexBoundaryOpenBorder   = 1u << 1;
    inline constexpr uint8_t kStaticMeshletVertexBoundaryMaterialSeam = 1u << 2;
    inline constexpr uint8_t kStaticMeshletVertexBoundaryCallerLocked = 1u << 3;

    struct StaticMeshletProfile {
        uint32_t MaxVertices = kStaticMeshletDefaultMaxVertices;
        uint32_t MaxTriangles = kStaticMeshletDefaultMaxTriangles;
        float ConeWeight = 0.25f;
        bool OptimizeMeshletLocality = true;
        bool LockMaterialSeams = true;
        bool LockOpenBorders = true;
    };

    struct StaticMeshletDescriptor {
        uint64_t StableClusterID = 0ull;
        uint32_t MaterialSlot = 0u;
        uint32_t VertexOffset = 0u;
        uint32_t VertexCount = 0u;
        uint32_t TriangleOffset = 0u; // Byte offset into MeshletTriangles (3 * firstTriangle)
        uint32_t TriangleCount = 0u;
        uint32_t SourceTriangleOffset = 0u; // Offset into SourceTriangleIndices
        uint32_t Flags = 0u;
        uint32_t LockedBoundaryVertexCount = 0u;
        uint32_t LockedBoundaryEdgeCount = 0u;
        uint64_t BoundaryVertexMask = 0ull; // Bitmask over local vertices [0..63]

        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsMax{ 0.0f };
        glm::vec3 BoundingSphereCenter{ 0.0f };
        float BoundingSphereRadius = 0.0f;

        glm::vec3 ConeApex{ 0.0f };
        glm::vec3 ConeAxis{ 0.0f };
        float ConeCutoff = 1.0f;
        int8_t ConeAxisS8[3]{ 0, 0, 0 };
        int8_t ConeCutoffS8 = 127;

        bool operator==(const StaticMeshletDescriptor&) const = default;
    };

    struct StaticMeshletData {
        uint32_t SchemaVersion = kStaticMeshletSchemaVersion;
        uint32_t MeshOptimizerVersion = 0u;
        uint32_t MaxVertices = kStaticMeshletDefaultMaxVertices;
        uint32_t MaxTriangles = kStaticMeshletDefaultMaxTriangles;
        uint32_t SourceVertexCount = 0u;
        uint32_t SourceIndexCount = 0u;
        SHA256Digest SourceGeometryHash{};
        SHA256Digest ProfileHash{};

        std::vector<StaticMeshMaterialRange> MaterialRanges;
        std::vector<StaticMeshletDescriptor> Meshlets;
        std::vector<uint32_t> MeshletVertices;
        std::vector<uint8_t> MeshletTriangles;
        std::vector<uint32_t> SourceTriangleIndices;
        std::vector<uint8_t> MeshletVertexBoundaryFlags;

        bool Empty() const { return Meshlets.empty(); }
        uint32_t TotalTriangleCount() const { return static_cast<uint32_t>(SourceTriangleIndices.size()); }
        void BuildExpandedIndices(std::vector<uint32_t>& outIndices) const;

        bool operator==(const StaticMeshletData&) const = default;
    };

    struct StaticMeshletBuildResult {
        bool Success = false;
        StaticMeshletData Data;
        std::string ErrorMessage;
        std::vector<std::string> Diagnostics;
    };

    class StaticMeshletBuilder {
    public:
        KITE_API static SHA256Digest ComputeProfileHash(const StaticMeshletProfile& profile);
        KITE_API static SHA256Digest ComputeSourceGeometryHash(const KiteMeshSource& source);

        KITE_API static bool Validate(const StaticMeshletData& data,
                             const KiteMeshSource* optionalSource = nullptr,
                             std::string* outError = nullptr);

        KITE_API static StaticMeshletBuildResult Build(const KiteMeshSource& source,
                                              const StaticMeshletProfile& profile = {},
                                              const std::vector<StaticMeshMaterialRange>& materialRanges = {},
                                              const std::vector<uint8_t>& lockedVertexMask = {});

        KITE_API static bool SerializeMeshletSection(const StaticMeshletData& data,
                                            std::vector<uint8_t>& outBytes,
                                            std::string* outError = nullptr);

        KITE_API static bool DeserializeMeshletSection(std::span<const uint8_t> bytes,
                                              StaticMeshletData& outData,
                                              std::string* outError = nullptr);

        KITE_API static bool MakeMeshletSectionInput(const StaticMeshletData& data,
                                            SectionedBinaryWriter::SectionInput& outSection,
                                            std::string* outError = nullptr);
    };

} // namespace Kite
