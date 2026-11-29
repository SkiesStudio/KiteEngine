#pragma once
#include <Axle/Bone.hpp>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace Axle {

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

        int AddBone(const Bone& bone);
        int FindBoneIndex(const std::string& name) const;

        const Bone* GetBone(int index) const;
        Bone* GetBone(int index);
        const Bone* GetBone(const std::string& name) const;
        Bone* GetBone(const std::string& name);

        size_t GetBoneCount() const { return m_Bones.size(); }
        const std::vector<Bone>& GetBones() const { return m_Bones; }
        std::vector<Bone>& GetBones() { return m_Bones; }

        int GetRootBoneIndex() const { return m_RootBoneIndex; }
        void SetRootBoneIndex(int index) { m_RootBoneIndex = index; }
        bool IsValid() const;
        bool IsTopologicallyOrdered() const;
        static bool SortBonesTopologically(std::vector<Bone>& bones, std::vector<int>* outOldToNew = nullptr);
        bool BuildEvaluationOrder(std::vector<size_t>& order, std::vector<std::string>* errors = nullptr) const;
        bool RebuildDerivedData(std::vector<std::string>* errors = nullptr);

        // Compute bind-pose global transforms: Global[i] = Global[parent] * Local[i]
        bool ComputeBindPoseGlobalTransforms(std::vector<glm::mat4>& outGlobalMatrices) const;

        // Auto-compute InverseBindMatrices from bind pose if not explicitly provided
        bool ComputeInverseBindMatrices();

        // Build ancestor-closed bone LOD plan with nearest-retained-ancestor fallback tables
        bool BuildBoneLODPlan(std::span<const uint32_t> desiredRetainedBones, BoneLODPlan& outPlan) const;
        bool BuildPrefixBoneLODPlan(uint32_t prefixBoneCount,
                                    std::span<const uint32_t> requiredBones,
                                    BoneLODPlan& outPlan) const;

    private:
        std::string m_Name;
        std::vector<Bone> m_Bones;
        std::unordered_map<std::string, int> m_BoneNameToIndex;
        int m_RootBoneIndex = -1;
    };

}
