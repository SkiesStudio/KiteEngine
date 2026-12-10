#pragma once

#include <Kite/AssetImportCommon.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Kite {

    enum class AnimationImportMode : uint8_t {
        Auto = 0,
        Character = 1,
        Motion = 2
    };

    struct AnimationImportRequest {
        std::filesystem::path ProjectPath;        // Required path to .kiteproj
        std::filesystem::path SourcePath;         // Required .fbx/.gltf/.glb file or pack folder
        std::string Selector;                     // Optional filename/path filter when SourcePath is directory
        std::string AssetName;                    // Base character/motion name (defaults to source file stem)
        std::filesystem::path OutputRelativeDir;  // Optional override inside AssetDir (default: characters/<Name> or animations/<Name>)

        AnimationImportMode Mode = AnimationImportMode::Auto;
        bool ImportClips = true;                  // Extract AnimationClips in Character mode
        bool CreateStarterController = false;     // Create starter AnimatorController in Character mode
        bool GenerateLODs = true;                 // Generate skeletal LOD chain in Character mode
        std::filesystem::path TargetSkeletonPath; // Attach clips onto an existing Skeleton .kiteasset in Motion mode

        bool RunLint = true;
        bool DryRun = false;
        std::filesystem::path EnginePluginRoot;
    };

    struct AnimationImportResult {
        bool Success = false;
        bool DryRun = false;
        std::string ErrorMessage;

        std::filesystem::path ProjectPath;
        std::filesystem::path AssetDirectory;
        std::string ResolvedName;
        std::string ResolvedMode; // "character" | "motion"

        std::vector<std::filesystem::path> CandidateSources;
        std::filesystem::path SelectedSource;
        std::filesystem::path OutputDirectory;

        std::filesystem::path SkeletonPath;
        std::string SkeletonVfs;
        std::filesystem::path GeometryPath;
        std::filesystem::path MeshPath;
        std::string MeshVfs;
        std::filesystem::path ControllerPath;
        std::string ControllerVfs;
        std::vector<std::filesystem::path> ClipPaths;
        std::vector<std::string> ClipVfs;

        uint32_t BoneCount = 0;
        uint32_t SubmeshCount = 0;
        uint32_t ClipCount = 0;
        bool AttachedToExistingSkeleton = false;

        bool LintExecuted = false;
        bool LintPassed = true;
        size_t LintErrorCount = 0;
        size_t LintWarningCount = 0;
        AssetLintReport LintReport;

        std::string FormatText() const;
        std::string FormatJsonV1() const;
    };

    class AnimationImporter {
    public:
        static AnimationImportResult Import(const AnimationImportRequest& request);
    };

} // namespace Kite
