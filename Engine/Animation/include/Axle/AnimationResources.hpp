#pragma once
#include <Axle/AnimationDefinition.hpp>
#include <Axle/Animator.hpp>
#include <Axle/SkeletalMesh.hpp>
#include <cstdint>
#include <vector>

namespace Axle {
    enum class AnimationDependencyKind : uint32_t {
        Skeleton = 0,
        SkeletalGeometry = 1,
        AnimationClip = 2,
        AnimatorController = 3,
        SkeletalMesh = 4,
        Material = 5,
        AvatarMask = 6,
        RetargetProfile = 7,
        SourceImport = 8
    };

    struct AnimationDependencyEdge {
        std::string OwnerField;
        std::string TargetReference;
        AnimationDependencyKind TargetKind = AnimationDependencyKind::Skeleton;
        bool RequiredForRuntime = true;
    };

    void EnumerateSkeletalMeshDependencies(const SkeletalMeshDefinition& def, std::vector<AnimationDependencyEdge>& outEdges);
    void EnumerateAnimationClipDependencies(const AnimationClipDefinition& def, std::vector<AnimationDependencyEdge>& outEdges);
    void EnumerateAnimatorControllerDependencies(const AnimatorControllerDefinition& def, std::vector<AnimationDependencyEdge>& outEdges);
    void EnumerateRetargetProfileDependencies(const AnimationRetargetProfileDefinition& def, std::vector<AnimationDependencyEdge>& outEdges);

    // Reads through FileSystem so cooked resources also work in mounted packages.
    std::string ResolveAnimationReference(const std::string& reference, const std::string& ownerPath = "");
    std::shared_ptr<Skeleton> BuildAnimationSkeleton(const SkeletonDefinition& definition, std::string* diagnostic = nullptr);
    std::string EncodeAnimationRigSnapshot(const SkeletalMeshData& geometry, std::string* diagnostic = nullptr);
    std::shared_ptr<SkeletalMesh> DecodeAnimationRigSnapshot(const std::string& text, std::string* diagnostic = nullptr);
    std::shared_ptr<SkeletalMesh> LoadAnimationMesh(const std::string& reference, const std::string& fallback = "",
                                                 const std::string& ownerPath = "", std::string* diagnostic = nullptr);
    std::shared_ptr<Animator> LoadAnimationAnimator(const std::string& reference, const std::string& fallback,
                                                 bool unique, std::shared_ptr<const Skeleton> rig,
                                                 const std::string& ownerPath = "", std::string* diagnostic = nullptr);
}
