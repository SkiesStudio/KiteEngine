#pragma once
#include <Kite/Export.hpp>

#include <Kite/CryptoHash.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    inline constexpr uint32_t kSkeletalMeshLODSchemaVersion = 2u;
    inline constexpr uint32_t kSkeletalMeshMaxLODLevels = 4u;
    inline constexpr char kSkeletalGeometryKTDCDomain[4] = { 'S', 'K', 'L', 'G' };

    enum class SkeletalMeshLODStopReason : uint8_t {
        BaseLevel = 0,
        TargetReached,
        ErrorLimitReached,
        TopologyLocked,
        MinTrianglesReached,
        InsufficientReduction,
        UnsupportedDeformation,
        DegenerateInput
    };

    const char* SkeletalMeshLODStopReasonName(SkeletalMeshLODStopReason reason);
    const char* SkeletalDeformationSupportName(SkeletalDeformationSupport support);

    struct SkeletalMeshLODProfile {
        std::array<float, kSkeletalMeshMaxLODLevels> TargetRatios = { 1.0f, 0.50f, 0.25f, 0.10f };
        std::array<float, kSkeletalMeshMaxLODLevels> MaxRelativeErrors = { 0.0f, 0.02f, 0.05f, 0.12f };
        std::array<uint32_t, kSkeletalMeshMaxLODLevels> ActiveBoneCountTargets = { 0u, 0u, 0u, 0u };
        std::vector<uint32_t> RequiredBones;
        uint32_t LevelCount = kSkeletalMeshMaxLODLevels;
        uint32_t MinTriangleCount = 12u;
        float NormalAttributeWeight = 0.5f;
        float UVAttributeWeight = 0.5f;
        float SkinWeightAttributeWeight = 0.75f;
        bool LockOpenBorders = false;
        bool LockMaterialSeams = true;
        bool PreserveMaterialAssignments = true;
        bool OptimizeVertexCacheAndFetch = true;
        SkeletalDeformationSupport DeformationSupport = SkeletalDeformationSupport::RigidOrLinearBlendSkinning;
    };

    struct SkeletalMeshLODLevel {
        uint32_t LevelIndex = 0;
        float TargetRatio = 1.0f;
        uint32_t TargetTriangleCount = 0;
        uint32_t SourceTriangleCount = 0;
        float RelativeError = 0.0f;
        float ObjectSpaceError = 0.0f;
        SkeletalMeshLODStopReason StopReason = SkeletalMeshLODStopReason::BaseLevel;

        bool CompactPrefixPalette = false;
        uint32_t ActiveBoneCount = 0;
        uint32_t MaxReferencedJoint = 0;
        uint64_t BoneLODLayoutHash = 0;

        std::vector<SkeletalVertex> Vertices;
        std::vector<uint32_t> Indices;
        std::vector<SkeletalSubmesh> Submeshes;
        std::vector<JointLocalBounds> JointBounds;

        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsMax{ 0.0f };
        glm::vec3 BoundingSphereCenter{ 0.0f };
        float BoundingSphereRadius = 0.0f;

        uint32_t TriangleCount() const {
            return static_cast<uint32_t>(Indices.size() / 3u);
        }
    };

    struct SkeletalMeshLODChain {
        uint32_t SchemaVersion = kSkeletalMeshLODSchemaVersion;
        uint32_t MeshOptimizerVersion = 0;
        SkeletalDeformationSupport DeformationSupport = SkeletalDeformationSupport::RigidOrLinearBlendSkinning;
        float SimplifyScale = 0.0f;
        std::vector<SkeletalMeshLODLevel> Levels;
    };

    struct SkeletalMeshLODBuildResult {
        bool Success = false;
        SkeletalMeshLODChain Chain;
        std::string ErrorMessage;
        std::vector<std::string> Diagnostics;
    };

    struct ResolvedSkeletalLODView {
        uint32_t SelectedLOD = 0;
        bool FellBackToBase = false;
        bool CompactPrefixPalette = false;
        uint32_t ActiveBoneCount = 0;
        uint32_t MaxReferencedJoint = 0;
        uint64_t BoneLODLayoutHash = 0;
        std::span<const SkeletalVertex> Vertices;
        std::span<const u32> Indices;
        std::span<const SkeletalSubmesh> Submeshes;
        std::span<const JointLocalBounds> JointBounds;
        glm::vec3 BoundsMin{ 0.0f };
        glm::vec3 BoundsMax{ 0.0f };
        std::string Diagnostic;
    };

    class SkeletalMeshLODBuilder {
    public:
        KITE_API static uint32_t GetMeshOptimizerVersion();
        KITE_API static const char* GetMeshOptimizerPinTag();

        KITE_API static std::array<uint32_t, kSkeletalMeshMaxLODLevels> ComputeDefaultActiveBoneTargets(size_t skeletonBoneCount);

        KITE_API static void ComputeBounds(std::span<const SkeletalVertex> vertices,
                                  glm::vec3& outMin,
                                  glm::vec3& outMax,
                                  glm::vec3& outSphereCenter,
                                  float& outSphereRadius);

        KITE_API static uint32_t ComputeMaxReferencedJoint(std::span<const SkeletalVertex> vertices);

        KITE_API static bool IsContiguousPrefixPlan(const BoneLODPlan& plan);

        KITE_API static bool RemapVerticesToPrefixBoneLODPlan(const Skeleton& skeleton,
                                                      const BoneLODPlan& plan,
                                                      std::span<const SkeletalVertex> srcVertices,
                                                      std::vector<SkeletalVertex>& outVertices,
                                                      std::string* outDiagnostic = nullptr);

        KITE_API static bool ValidateLevel(const SkeletalMeshLODLevel& level,
                                  const Skeleton* skeleton,
                                  size_t materialSlotCount,
                                  std::string* outError = nullptr);

        KITE_API static bool ValidateChain(const SkeletalMeshLODChain& chain,
                                  const Skeleton* skeleton,
                                  size_t materialSlotCount,
                                  std::string* outError = nullptr);

        KITE_API static bool ValidateChainAgainstBase(const SkeletalMeshData& base,
                                             const SkeletalMeshLODChain& chain,
                                             std::string* outError = nullptr);

        KITE_API static SkeletalMeshLODBuildResult Build(const SkeletalMeshData& source,
                                                const SkeletalMeshLODProfile& profile = {},
                                                const std::vector<uint8_t>& lockedVertexMask = {});

        KITE_API static SkeletalMeshLODChain BuildLOD0FallbackChain(const SkeletalMeshData& source);

        KITE_API static SHA256Digest ComputeProfileHash(const SkeletalMeshLODProfile& profile);

        KITE_API static bool SerializeLODSection(const SkeletalMeshLODChain& chain,
                                        std::vector<uint8_t>& outBytes,
                                        std::string* outError = nullptr);

        KITE_API static bool DeserializeLODSection(std::span<const uint8_t> bytes,
                                          SkeletalMeshLODChain& outChain,
                                          std::string* outError = nullptr);

        KITE_API static bool MakeLODSectionInput(const SkeletalMeshLODChain& chain,
                                        SectionedBinaryWriter::SectionInput& outSection,
                                        std::string* outError = nullptr);
    };

} // namespace Kite
