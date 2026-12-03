#pragma once
#include <Kite/Export.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/AnimationClip.hpp>
#include <filesystem>
#include <memory>
#include <vector>

namespace Kite {

    struct SkeletalSourceProbe {
        bool Valid = false;
        bool HasSkinnedMesh = false;
        bool HasSkeleton = false;
        bool HasClips = false;
        uint32_t BoneCount = 0;
        uint32_t SubmeshCount = 0;
        uint32_t ClipCount = 0;
        std::string Diagnostic;
    };

    struct CharacterImportOptions {
        std::string BaseName;
        bool ImportClips = true;
        bool CreateStarterController = false;
        bool GenerateLODs = true;
        bool UseCustomLODProfile = false;
        SkeletalMeshLODProfile LODProfile{};
    };

    struct CharacterImportResult {
        std::filesystem::path SkeletonPath;
        std::filesystem::path GeometryPath;
        std::filesystem::path MeshPath;
        std::vector<std::filesystem::path> ClipPaths;
        std::filesystem::path ControllerPath;
        uint32_t BoneCount = 0;
        uint32_t SubmeshCount = 0;
        uint32_t ClipCount = 0;
    };

    struct MotionImportOptions {
        std::string BaseName;
        std::filesystem::path TargetSkeletonPath;
    };

    struct MotionImportResult {
        std::filesystem::path SkeletonPath;
        std::vector<std::filesystem::path> ClipPaths;
        uint32_t BoneCount = 0;
        uint32_t ClipCount = 0;
        bool AttachedToExistingSkeleton = false;
    };

    class SkeletalMeshImporter {
    public:
        KITE_API static SkeletalSourceProbe ProbeSource(const std::filesystem::path& path);

        KITE_API static bool ImportCharacterToAssets(const std::filesystem::path& sourcePath,
                                            const std::filesystem::path& targetDir,
                                            const CharacterImportOptions& options,
                                            CharacterImportResult& outResult,
                                            std::string* diagnostic = nullptr);

        KITE_API static bool ImportMotionToAssets(const std::filesystem::path& sourcePath,
                                         const std::filesystem::path& targetDir,
                                         const MotionImportOptions& options,
                                         MotionImportResult& outResult,
                                         std::string* diagnostic = nullptr);

        // Automatically dispatches based on file extension (.fbx, .gltf, .glb)
        KITE_API static bool Load(const std::filesystem::path& path,
                         SkeletalMeshData& outMesh,
                         std::shared_ptr<Skeleton>& outSkeleton,
                         std::vector<std::shared_ptr<AnimationClip>>& outClips,
                         std::string* diagnostic = nullptr);

        // Native FBX loading via embedded ufbx
        KITE_API static bool LoadFBX(const std::filesystem::path& path,
                            SkeletalMeshData& outMesh,
                            std::shared_ptr<Skeleton>& outSkeleton,
                            std::vector<std::shared_ptr<AnimationClip>>& outClips,
                            std::string* diagnostic = nullptr);

        // Native glTF 2.0 / GLB loading via embedded cgltf
        KITE_API static bool LoadGLTF(const std::filesystem::path& path,
                             SkeletalMeshData& outMesh,
                             std::shared_ptr<Skeleton>& outSkeleton,
                             std::vector<std::shared_ptr<AnimationClip>>& outClips,
                             std::string* diagnostic = nullptr);

        // Standalone / meshless animation import (does not require mesh geometry).
        // If targetSkeleton != nullptr, clips are validated and bound onto *targetSkeleton (outSkeleton remains null).
        // If targetSkeleton == nullptr, outSkeleton receives the validated source Skeleton when hierarchy & transforms are complete.
        KITE_API static bool LoadAnimation(const std::filesystem::path& path,
                                  const Skeleton* targetSkeleton,
                                  std::shared_ptr<Skeleton>& outSkeleton,
                                  std::vector<std::shared_ptr<AnimationClip>>& outClips,
                                  std::string* diagnostic = nullptr);

        KITE_API static bool LoadAnimationFBX(const std::filesystem::path& path,
                                     const Skeleton* targetSkeleton,
                                     std::shared_ptr<Skeleton>& outSkeleton,
                                     std::vector<std::shared_ptr<AnimationClip>>& outClips,
                                     std::string* diagnostic = nullptr);

        KITE_API static bool LoadAnimationGLTF(const std::filesystem::path& path,
                                      const Skeleton* targetSkeleton,
                                      std::shared_ptr<Skeleton>& outSkeleton,
                                      std::vector<std::shared_ptr<AnimationClip>>& outClips,
                                      std::string* diagnostic = nullptr);

        // Procedural animated humanoid biped rig generator (for automated tests, CI, and fallback)
        KITE_API static bool CreateProceduralBiped(SkeletalMeshData& outMesh,
                                          std::shared_ptr<Skeleton>& outSkeleton,
                                          std::vector<std::shared_ptr<AnimationClip>>& outClips);

        // Generate complete humanoid animation suite (Idle, Walk, Run, Jump, Fall, Land)
        KITE_API static void GenerateHumanoidClips(const Skeleton& skeleton,
                                          std::vector<std::shared_ptr<AnimationClip>>& outClips);
    };

}
