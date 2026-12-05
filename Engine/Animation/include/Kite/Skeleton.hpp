#pragma once
#include <Kite/Export.hpp>
#include <Kite/Bone.hpp>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {

    struct BoneLODPlan {
        size_t TotalBoneCount = 0;
        size_t RetainedBoneCount = 0;
        uint64_t LayoutHash = 0;
        std::vector<uint8_t> RetainedMask;
        std::vector<uint32_t> RetainedOrder;
        std::vector<uint32_t> PrunedOrder;
        std::vector<int32_t> NearestRetainedAncestor;
        std::vector<glm::mat4> PrunedToAncestorBind;
        std::vector<glm::mat4> PrunedSkinningOffset;
        std::vector<uint8_t> DirectAncestorSkinning;

        bool IsValidFor(size_t boneCount) const {
            return boneCount > 0 &&
                   TotalBoneCount == boneCount &&
                   RetainedMask.size() == boneCount &&
                   NearestRetainedAncestor.size() == boneCount &&
                   PrunedToAncestorBind.size() == boneCount &&
                   PrunedSkinningOffset.size() == boneCount &&
                   DirectAncestorSkinning.size() == boneCount;
        }

        bool IsFullSkeleton() const {
            return TotalBoneCount > 0 && RetainedBoneCount == TotalBoneCount;
        }
    };

    class Skeleton {
    public:
        static constexpr size_t MaxSupportedJoints = 1024;

        Skeleton() = default;
        explicit Skeleton(std::string name) : m_Name(std::move(name)) {}

        const std::string& GetName() const { return m_Name; }
        void SetName(const std::string& name) { m_Name = name; }

        KITE_API int AddBone(const Bone& bone);
        KITE_API int FindBoneIndex(const std::string& name) const;

        KITE_API const Bone* GetBone(int index) const;
        KITE_API Bone* GetBone(int index);
        KITE_API const Bone* GetBone(const std::string& name) const;
        KITE_API Bone* GetBone(const std::string& name);

        size_t GetBoneCount() const { return m_Bones.size(); }
        uint64_t GetStructureHash() const { return m_StructureHash; }
        const std::vector<Bone>& GetBones() const { return m_Bones; }
        std::vector<Bone>& GetBones() { return m_Bones; }
        const std::vector<int32_t>& GetFlatParentIndices() const { return m_FlatParentIds; }
        const std::vector<glm::mat4>& GetFlatInverseBindMatrices() const { return m_FlatInverseBindMatrices; }
        const std::vector<glm::mat4>& GetFlatBindLocalMatrices() const { return m_FlatBindLocalMatrices; }

        int GetRootBoneIndex() const { return m_RootBoneIndex; }
        void SetRootBoneIndex(int index) { m_RootBoneIndex = index; }
        KITE_API bool IsValid() const;
        KITE_API bool IsTopologicallyOrdered() const;
        KITE_API static bool SortBonesTopologically(std::vector<Bone>& bones, std::vector<int>* outOldToNew = nullptr);
        KITE_API bool BuildEvaluationOrder(std::vector<size_t>& order, std::vector<std::string>* errors = nullptr) const;
        KITE_API bool RebuildDerivedData(std::vector<std::string>* errors = nullptr);

        // Compute bind-pose global transforms: Global[i] = Global[parent] * Local[i]
        KITE_API bool ComputeBindPoseGlobalTransforms(std::vector<glm::mat4>& outGlobalMatrices) const;

        // Auto-compute InverseBindMatrices from bind pose if not explicitly provided
        KITE_API bool ComputeInverseBindMatrices();

        // Build ancestor-closed bone LOD plan with nearest-retained-ancestor fallback tables
        KITE_API bool BuildBoneLODPlan(std::span<const uint32_t> desiredRetainedBones, BoneLODPlan& outPlan) const;
        KITE_API bool BuildPrefixBoneLODPlan(uint32_t prefixBoneCount,
                                    std::span<const uint32_t> requiredBones,
                                    BoneLODPlan& outPlan) const;

    private:
        void SyncFlatCache();

        std::string m_Name;
        std::vector<Bone> m_Bones;
        std::unordered_map<std::string, int> m_BoneNameToIndex;
        std::vector<int32_t> m_FlatParentIds;
        std::vector<glm::mat4> m_FlatInverseBindMatrices;
        std::vector<glm::mat4> m_FlatBindLocalMatrices;
        uint64_t m_StructureHash = 0;
        int m_RootBoneIndex = -1;
    };

}
