#pragma once

#include <Kite/Export.hpp>
#include <Kite/AnimationClip.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/CryptoHash.hpp>
#include <Kite/Skeleton.hpp>
#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    inline constexpr char kPoseSearchKTDCDomain[4] = { 'P', 'O', 'S', 'E' };
    inline constexpr char kPoseSearchSectionFourCC[4] = { 'P', 'S', 'D', 'B' };
    inline constexpr uint32_t kPoseSearchSchemaVersion = 1u;
    inline constexpr uint32_t kPoseFeatureDim = 27u;
    inline constexpr std::array<float, 3> kPoseTrajectoryHorizons = { 0.3f, 0.6f, 1.0f };

    struct PoseSearchDatabaseDefinition {
        uint32_t SchemaVersion = 1;
        AnimationId Id;
        std::string Name = "PoseSearchDatabase";
        std::string SkeletonRef;
        std::string CompatibilitySignature;
        float SampleRate = 30.0f;
        std::string PelvisBoneName = "Hips";
        std::string LeftFootBoneName = "LeftFoot";
        std::string RightFootBoneName = "RightFoot";
        std::vector<std::string> ClipRefs;
        float TrajectoryWeight = 1.5f;
        float PoseWeight = 1.0f;
        float VelocityWeight = 0.75f;
        float ContinuingPoseBias = -0.15f;
        float InertializeDuration = 0.2f;

        KITE_API bool Validate(std::vector<std::string>* outErrors = nullptr) const;
    };

    struct PoseSearchQuery {
        std::array<glm::vec2, 3> TrajectoryPosXZ{ {
            glm::vec2(0.0f), glm::vec2(0.0f), glm::vec2(0.0f)
        } };
        std::array<glm::vec2, 3> TrajectoryFacingXZ{ {
            glm::vec2(0.0f, 1.0f), glm::vec2(0.0f, 1.0f), glm::vec2(0.0f, 1.0f)
        } };
        glm::vec3 LeftFootPos{ 0.0f };
        glm::vec3 RightFootPos{ 0.0f };
        glm::vec3 LeftFootVel{ 0.0f };
        glm::vec3 RightFootVel{ 0.0f };
        glm::vec3 PelvisVel{ 0.0f };
        bool UsePoseFeatures = true;
    };

    struct PoseSearchEntry {
        uint32_t ClipIndex = 0;
        uint32_t Flags = 0;
        float SampleTime = 0.0f;
        float ClipDuration = 0.0f;
    };

    struct PoseSearchKDNode {
        uint32_t SplitDim = 0;
        float SplitValue = 0.0f;
        int32_t LeftChild = -1;
        int32_t RightChild = -1;
        uint32_t FirstEntry = 0;
        uint32_t EntryCount = 0;

        bool IsLeaf() const noexcept { return LeftChild < 0 && RightChild < 0; }
    };

    struct PoseSearchResult {
        bool Valid = false;
        uint32_t EntryIndex = 0;
        uint32_t ClipIndex = 0;
        float SampleTime = 0.0f;
        float Cost = 0.0f;
        uint32_t NodesVisited = 0;
        uint32_t CandidatesEvaluated = 0;
    };

    /// Compact, KD-tree indexed pose search database (KTDC domain 'POSE', section 'PSDB').
    /// Reports resident heap memory under MemoryDomain::PoseSearchDatabase and performs
    /// zero heap allocations during Query().
    class PoseSearchDatabase {
    public:
        PoseSearchDatabase() = default;
        KITE_API ~PoseSearchDatabase();

        KITE_API PoseSearchDatabase(const PoseSearchDatabase& other);
        KITE_API PoseSearchDatabase& operator=(const PoseSearchDatabase& other);
        KITE_API PoseSearchDatabase(PoseSearchDatabase&& other) noexcept;
        KITE_API PoseSearchDatabase& operator=(PoseSearchDatabase&& other) noexcept;

        KITE_API static bool BuildFromClips(
            const PoseSearchDatabaseDefinition& def,
            const Skeleton& rig,
            const std::vector<std::shared_ptr<const AnimationClip>>& clips,
            std::shared_ptr<PoseSearchDatabase>& outDb,
            std::string* outError = nullptr);

        KITE_API PoseSearchResult Query(const PoseSearchQuery& query,
                                        uint32_t currentClipIndex = UINT32_MAX,
                                        float currentTime = 0.0f) const noexcept;

        KITE_API PoseSearchResult QueryLinear(const PoseSearchQuery& query,
                                              uint32_t currentClipIndex = UINT32_MAX,
                                              float currentTime = 0.0f) const noexcept;

        KITE_API bool SerializeToKTDC(const SHA256Digest& productKey,
                                      std::vector<uint8_t>& outBytes,
                                      std::string* outError = nullptr) const;

        KITE_API static bool DeserializeFromKTDC(std::span<const uint8_t> bytes,
                                                 std::shared_ptr<PoseSearchDatabase>& outDb,
                                                 std::string* outError = nullptr);

        const std::string& GetName() const noexcept { return m_Name; }
        const std::string& GetCompatibilitySignature() const noexcept { return m_CompatibilitySignature; }
        const std::vector<std::string>& GetClipRefs() const noexcept { return m_ClipRefs; }
        const std::vector<PoseSearchEntry>& GetEntries() const noexcept { return m_Entries; }
        const std::vector<PoseSearchKDNode>& GetKDNodes() const noexcept { return m_KDNodes; }
        size_t GetEntryCount() const noexcept { return m_Entries.size(); }
        size_t GetClipCount() const noexcept { return m_ClipRefs.size(); }
        size_t GetKDNodeCount() const noexcept { return m_KDNodes.size(); }
        float GetSampleRate() const noexcept { return m_SampleRate; }
        float GetContinuingPoseBias() const noexcept { return m_ContinuingPoseBias; }
        float GetInertializeDuration() const noexcept { return m_InertializeDuration; }
        uint64_t GetMemoryUsageBytes() const noexcept { return m_TrackedTelemetryBytes; }
        bool IsEmpty() const noexcept { return m_Entries.empty() || m_KDNodes.empty(); }

    private:
        struct RawSample {
            PoseSearchEntry Entry;
            std::array<float, kPoseFeatureDim> Features{};
        };

        void BuildKDTreeRecursive(int32_t nodeIdx, uint32_t first, uint32_t count);
        void NormalizeQuery(const PoseSearchQuery& query, std::array<float, kPoseFeatureDim>& outVec) const noexcept;
        void UpdateTelemetryAccounting() noexcept;
        void ReleaseTelemetryAccounting() noexcept;
        uint64_t ComputeResidentByteSize() const noexcept;

        std::string m_Name;
        std::string m_CompatibilitySignature;
        std::vector<std::string> m_ClipRefs;
        float m_SampleRate = 30.0f;
        float m_TrajectoryWeight = 1.5f;
        float m_PoseWeight = 1.0f;
        float m_VelocityWeight = 0.75f;
        float m_ContinuingPoseBias = -0.15f;
        float m_InertializeDuration = 0.2f;

        std::array<float, kPoseFeatureDim> m_FeatureMeans{};
        std::array<float, kPoseFeatureDim> m_FeatureInvStdWeight{};
        std::vector<PoseSearchEntry> m_Entries;
        std::vector<float> m_NormalizedFeatures; // m_Entries.size() * kPoseFeatureDim
        std::vector<PoseSearchKDNode> m_KDNodes;
        uint64_t m_TrackedTelemetryBytes = 0;
    };

} // namespace Kite
