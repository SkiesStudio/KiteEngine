#pragma once
#include <Kite/Export.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/Animator.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Kite {
    struct CompiledControllerProgram;
    class PoseSearchDatabase;

    enum class AnimationDependencyKind : uint32_t {
        Skeleton = 0,
        SkeletalGeometry = 1,
        AnimationClip = 2,
        AnimatorController = 3,
        SkeletalMesh = 4,
        Material = 5,
        AvatarMask = 6,
        RetargetProfile = 7,
        SourceImport = 8,
        PoseSearchDatabase = 9
    };

    struct AnimationDependencyEdge {
        std::string OwnerField;
        std::string TargetReference;
        AnimationDependencyKind TargetKind = AnimationDependencyKind::Skeleton;
        bool RequiredForRuntime = true;
    };

    /// Unified thread-safe weak-pointer flyweight cache for immutable animation runtime resources.
    class AnimationResourceCache {
    public:
        KITE_API static AnimationResourceCache& Get();

        std::shared_ptr<const Skeleton> FindSkeleton(const std::string& pathKey, uint64_t revision) const;
        void StoreSkeleton(const std::string& pathKey, uint64_t revision, const std::shared_ptr<const Skeleton>& skeleton);

        std::shared_ptr<const AnimationClip> FindClip(const std::string& pathKey,
                                                      uint64_t revision,
                                                      const std::string& rigSignature) const;
        void StoreClip(const std::string& pathKey,
                       uint64_t revision,
                       const std::string& rigSignature,
                       const std::shared_ptr<const AnimationClip>& clip);

        std::shared_ptr<const SkeletalMesh> FindMesh(const std::string& pathKey, uint64_t revision) const;
        void StoreMesh(const std::string& pathKey, uint64_t revision, const std::shared_ptr<const SkeletalMesh>& mesh);

        std::shared_ptr<const CompiledControllerProgram> FindProgram(const std::string& assetKey,
                                                                     uint64_t semanticRevision,
                                                                     const std::string& rigSignature) const;
        void StoreProgram(const std::string& assetKey,
                          uint64_t semanticRevision,
                          const std::string& rigSignature,
                          const std::shared_ptr<const CompiledControllerProgram>& program);

        std::shared_ptr<const PoseSearchDatabase> FindPoseDatabase(const std::string& pathKey,
                                                                   uint64_t revision,
                                                                   const std::string& rigSignature) const;
        void StorePoseDatabase(const std::string& pathKey,
                               uint64_t revision,
                               const std::string& rigSignature,
                               const std::shared_ptr<const PoseSearchDatabase>& db);

        KITE_API void Clear();
        size_t GetCachedCount() const;
    };

    void EnumerateSkeletalMeshDependencies(const SkeletalMeshDefinition& def, std::vector<AnimationDependencyEdge>& outEdges);
    void EnumerateAnimationClipDependencies(const AnimationClipDefinition& def, std::vector<AnimationDependencyEdge>& outEdges);
    void EnumerateAnimatorControllerDependencies(const AnimatorControllerDefinition& def, std::vector<AnimationDependencyEdge>& outEdges);
    void EnumerateRetargetProfileDependencies(const AnimationRetargetProfileDefinition& def, std::vector<AnimationDependencyEdge>& outEdges);

    // Reads through FileSystem so cooked resources also work in mounted packages.
    KITE_API std::string ResolveAnimationReference(const std::string& reference, const std::string& ownerPath = "");
    KITE_API std::shared_ptr<Skeleton> BuildAnimationSkeleton(const SkeletonDefinition& definition, std::string* diagnostic = nullptr);
    KITE_API std::shared_ptr<const Skeleton> LoadAnimationSkeleton(const std::string& reference,
                                                                   const std::string& ownerPath = "",
                                                                   std::string* diagnostic = nullptr);
    KITE_API std::shared_ptr<const AnimationClip> LoadAnimationClipResource(const std::string& reference,
                                                                   const std::shared_ptr<const Skeleton>& rig,
                                                                   const std::string& ownerPath = "",
                                                                   std::string* diagnostic = nullptr);
    std::shared_ptr<const SkeletalMesh> LoadAnimationMesh(const std::string& reference,
                                                          const std::string& ownerPath = "",
                                                          std::string* diagnostic = nullptr);
    std::shared_ptr<Animator> LoadAnimationAnimator(const std::string& reference,
                                                    std::shared_ptr<const Skeleton> rig,
                                                    const std::string& ownerPath = "",
                                                    std::string* diagnostic = nullptr);
    KITE_API std::shared_ptr<const PoseSearchDatabase> LoadPoseSearchDatabaseResource(
        const std::string& reference,
        const std::shared_ptr<const Skeleton>& rig,
        const std::string& ownerPath = "",
        std::string* diagnostic = nullptr);
}
