#pragma once
#include <Kite/Export.hpp>

#include <Kite/CryptoHash.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    struct KiteMeshSource;

    KITE_API uint32_t GetMeshOptimizerVersion();
    KITE_API const char* GetMeshOptimizerPinTag();

    inline constexpr uint32_t kStaticMeshLODSchemaVersion = 1u;
    inline constexpr uint32_t kStaticMeshMaxLODLevels = 4u;

    enum class StaticMeshLODStopReason : uint8_t {
        BaseLevel = 0,
        TargetReached,
        ErrorLimitReached,
        TopologyLocked,
        MinTrianglesReached,
        InsufficientReduction,
        DegenerateInput
    };

    const char* StaticMeshLODStopReasonName(StaticMeshLODStopReason reason);

    struct StaticMeshMaterialRange {
        uint32_t MaterialSlot = 0;
        uint32_t IndexOffset = 0;
        uint32_t IndexCount = 0;

        bool operator==(const StaticMeshMaterialRange&) const = default;
    };

    struct StaticMeshLODProfile {
        std::array<float, kStaticMeshMaxLODLevels> TargetRatios = { 1.0f, 0.50f, 0.25f, 0.10f };
        std::array<float, kStaticMeshMaxLODLevels> MaxRelativeErrors = { 0.0f, 0.02f, 0.05f, 0.12f };
        uint32_t LevelCount = kStaticMeshMaxLODLevels;
        uint32_t MinTriangleCount = 12u;
        float NormalAttributeWeight = 0.5f;
        float UVAttributeWeight = 0.5f;
        bool LockOpenBorders = false;
        bool LockMaterialSeams = true;
        bool PreserveMaterialAssignments = true;
        bool OptimizeVertexCacheAndFetch = true;
    };

    struct StaticMeshLODLevel {
        uint32_t LevelIndex = 0;
        float TargetRatio = 1.0f;
        uint32_t TargetTriangleCount = 0;
        uint32_t SourceTriangleCount = 0;
        float RelativeError = 0.0f;
        float ObjectSpaceError = 0.0f;
        StaticMeshLODStopReason StopReason = StaticMeshLODStopReason::BaseLevel;

        std::vector<glm::vec3> Positions;
        std::vector<glm::vec3> Normals;
        std::vector<glm::vec2> UVs;
        std::vector<uint32_t> Indices;
        std::vector<StaticMeshMaterialRange> MaterialRanges;

        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsMax{ 0.0f };
        glm::vec3 BoundingSphereCenter{ 0.0f };
        float BoundingSphereRadius = 0.0f;

        uint32_t TriangleCount() const {
            return static_cast<uint32_t>(Indices.size() / 3u);
        }
    };

    struct StaticMeshLODChain {
        uint32_t SchemaVersion = kStaticMeshLODSchemaVersion;
        uint32_t MeshOptimizerVersion = 0;
        float SimplifyScale = 0.0f;
        std::vector<StaticMeshLODLevel> Levels;
    };

    struct StaticMeshLODBuildResult {
        bool Success = false;
        StaticMeshLODChain Chain;
        std::string ErrorMessage;
        std::vector<std::string> Diagnostics;
    };

    class StaticMeshLODBuilder {
    public:
        KITE_API static void ComputeBounds(const std::vector<glm::vec3>& positions,
                                  glm::vec3& outMin,
                                  glm::vec3& outMax,
                                  glm::vec3& outSphereCenter,
                                  float& outSphereRadius);

        KITE_API static bool ValidateLevel(const StaticMeshLODLevel& level, std::string* outError = nullptr);
        KITE_API static bool ValidateChain(const StaticMeshLODChain& chain, std::string* outError = nullptr);

        KITE_API static StaticMeshLODBuildResult Build(const KiteMeshSource& source,
                                              const StaticMeshLODProfile& profile = {},
                                              const std::vector<StaticMeshMaterialRange>& materialRanges = {},
                                              const std::vector<uint8_t>& lockedVertexMask = {});

        KITE_API static SHA256Digest ComputeProfileHash(const StaticMeshLODProfile& profile);

        KITE_API static StaticMeshLODChain BuildLOD0FallbackChain(const KiteMeshSource& source,
                                                         const std::vector<StaticMeshMaterialRange>& materialRanges = {});

        KITE_API static bool SerializeLODSection(const StaticMeshLODChain& chain,
                                        std::vector<uint8_t>& outBytes,
                                        std::string* outError = nullptr);

        KITE_API static bool DeserializeLODSection(std::span<const uint8_t> bytes,
                                          StaticMeshLODChain& outChain,
                                          std::string* outError = nullptr);

        KITE_API static bool MakeLODSectionInput(const StaticMeshLODChain& chain,
                                        SectionedBinaryWriter::SectionInput& outSection,
                                        std::string* outError = nullptr);
    };

} // namespace Kite
