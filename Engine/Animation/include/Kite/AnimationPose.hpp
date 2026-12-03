#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/Skeleton.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <span>
#include <vector>

namespace Kite {

    struct PackedBoneMatrix3x4 {
        glm::vec4 Row0{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec4 Row1{ 0.0f, 1.0f, 0.0f, 0.0f };
        glm::vec4 Row2{ 0.0f, 0.0f, 1.0f, 0.0f };
    };
    static_assert(sizeof(PackedBoneMatrix3x4) == 48, "PackedBoneMatrix3x4 must be 48 bytes");

    struct BoneTransform {
        glm::vec3 Translation{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f }; // Identity w=1, x=y=z=0
        glm::vec3 Scale{ 1.0f };

        BoneTransform() = default;
        BoneTransform(const glm::vec3& translation, const glm::quat& rotation, const glm::vec3& scale = glm::vec3(1.0f))
            : Translation(translation), Rotation(rotation), Scale(scale) {}

        glm::mat4 ToMatrix() const;
        bool IsValid() const;
        static bool TryFromMatrix(const glm::mat4& mat, BoneTransform& out);
        static BoneTransform FromMatrix(const glm::mat4& mat);
        static BoneTransform Blend(const BoneTransform& a, const BoneTransform& b, float weight);
    };

    struct AnimationPose {
        std::vector<BoneTransform> Transforms;

        AnimationPose() = default;
        KITE_API explicit AnimationPose(size_t boneCount);

        KITE_API void Resize(size_t boneCount);
        size_t GetBoneCount() const { return Transforms.size(); }
        bool IsEmpty() const { return Transforms.empty(); }

        KITE_API bool InitFromSkeletonBindPose(const Skeleton& skeleton);

        // Blends two poses with factor [0..1]: 0.0 = 100% a, 1.0 = 100% b
        KITE_API static bool Blend(const AnimationPose& a, const AnimationPose& b, float weight, AnimationPose& outPose);
        // Zero-allocation blend when outPose is pre-sized to match a.
        KITE_API static bool BlendInPlace(const AnimationPose& a, const AnimationPose& b, float weight, AnimationPose& outPose);
        KITE_API static bool BlendInPlaceMasked(const AnimationPose& a, const AnimationPose& b, float weight,
                                       const BoneLODPlan& lodPlan, AnimationPose& outPose);

        // Transient rig binding; the caller owns the rig for the lifetime of a sampled pose.
        void BindSkeleton(const Skeleton& skeleton) { m_SkeletonBinding = &skeleton; }
        const Skeleton* GetSkeletonBinding() const { return m_SkeletonBinding; }

        // Convert local bone transforms to local 4x4 matrices
        KITE_API void ToLocalMatrices(std::vector<glm::mat4>& outLocalMatrices) const;

        // Compute forward kinematics hierarchical global matrices
        KITE_API bool ComputeGlobalMatrices(const Skeleton& skeleton, std::vector<glm::mat4>& outGlobalMatrices) const;
        KITE_API bool ComputeGlobalMatricesWithOrder(const Skeleton& skeleton, const std::vector<size_t>& evalOrder,
                                            std::vector<glm::mat4>& outGlobalMatrices) const;
        // Fast linear 0..activeBoneCount-1 forward kinematics (falls back to BuildEvaluationOrder if unsorted)
        KITE_API bool ComputeLinearGlobalMatrices(const Skeleton& skeleton, uint32_t activeBoneCount,
                                         std::vector<glm::mat4>& outGlobalMatrices) const;
        // Ancestor-closed Bone LOD FK with rigid nearest-retained-ancestor fallback for all pruned bones
        KITE_API bool ComputeGlobalMatricesWithLOD(const Skeleton& skeleton, const BoneLODPlan& lodPlan,
                                          std::vector<glm::mat4>& outGlobalMatrices) const;

        // Compute final skinning palette matrices for GPU upload: Global[i] * InverseBindMatrix[i]
        KITE_API bool ComputeSkinningMatrices(const Skeleton& skeleton, std::vector<glm::mat4>& outSkinningMatrices) const;
        KITE_API bool ComputeSkinningMatricesScratch(const Skeleton& skeleton, const std::vector<size_t>& evalOrder,
                                            std::vector<glm::mat4>& scratchGlobals,
                                            std::vector<glm::mat4>& outSkinningMatrices) const;
        KITE_API bool ComputePackedSkinningMatrices(const Skeleton& skeleton, uint32_t activeBoneCount,
                                           std::vector<glm::mat4>& scratchGlobals,
                                           std::vector<PackedBoneMatrix3x4>& outPacked) const;
        KITE_API bool ComputeSkinningMatricesWithLOD(const Skeleton& skeleton, const BoneLODPlan& lodPlan,
                                            std::vector<glm::mat4>& scratchGlobals,
                                            std::vector<glm::mat4>& outSkinningMatrices) const;
        KITE_API bool ComputePackedSkinningMatricesWithLOD(const Skeleton& skeleton, const BoneLODPlan& lodPlan,
                                                  std::vector<glm::mat4>& scratchGlobals,
                                                  std::vector<PackedBoneMatrix3x4>& outPacked,
                                                  bool allowPrefixTruncation = false) const;

        KITE_API static bool ComputeDeformedBounds(const Skeleton& skeleton,
                                          std::span<const JointLocalBounds> jointBounds,
                                          std::span<const glm::mat4> globalMatrices,
                                          glm::vec3& outMin,
                                          glm::vec3& outMax);
    private:
        const Skeleton* m_SkeletonBinding = nullptr;
    };

}
