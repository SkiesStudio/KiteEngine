#pragma once
#include <Kite/AssetLinter.hpp>
#include <Kite/Types.hpp>

#include <glm/glm.hpp>
#include <filesystem>
#include <string>
#include <vector>

namespace Kite {

    struct PBRTextureSetInput {
        std::filesystem::path Albedo;
        std::filesystem::path Normal;
        std::filesystem::path Roughness;
        std::filesystem::path Metallic;
        std::filesystem::path AO;
        std::filesystem::path Emissive;
        std::filesystem::path ORM;
    };

    struct AssetImportRequest {
        std::filesystem::path ProjectPath;        // Required path to .kiteproj
        std::filesystem::path SourcePath;         // Required model file (.fbx/.gltf/.glb/.obj/.kiteasset) or pack directory
        std::string ModelSelector;                // Optional substring/path filter when SourcePath is a directory
        std::string AssetName;                    // Optional clean asset name (defaults to selected model stem)
        std::string PreferredResolution = "2k";   // Preferred resolution token (e.g. "2k", "4k", "1k") when auto-picking PBR maps
        std::filesystem::path MeshRelativePath;   // Optional override inside AssetDir (default: models/<Name>.kiteasset)
        std::filesystem::path TextureRelativeDir; // Optional override inside AssetDir (default: textures/<Name>)

        bool ImportTextures = true;
        bool CopyAllTextures = false;             // Also copy unmapped auxiliary maps (excluding thumbnails/previews)
        bool SplitSubmeshes = true;
        bool SkipExisting = false;                // Reuse existing destination mesh/textures instead of overwriting

        bool CreatePrefab = false;
        std::filesystem::path PrefabRelativePath; // Default when CreatePrefab=true: prefabs/<Name>.kiteasset

        std::filesystem::path ScenePath;          // Optional target .kitescene (relative to AssetDir/Project or inside AssetDir)
        bool CreateSceneIfMissing = false;
        bool ReplaceExistingEntity = false;       // Destroy existing root entity matching EntityTag before adding
        std::string EntityTag;                    // Defaults to AssetName
        glm::vec3 Position{ 0.0f, 0.0f, 0.0f };
        glm::vec3 RotationEulerDeg{ 0.0f, 0.0f, 0.0f };
        glm::vec3 Scale{ 1.0f, 1.0f, 1.0f };

        bool RunLint = true;
        bool DryRun = false;
        std::filesystem::path EnginePluginRoot;   // Optional Engine/Plugins root forwarded to AssetLinter

        PBRTextureSetInput ExplicitTextures;
    };

    struct ImportedTextureSlot {
        std::string Slot;                         // Albedo, Normal, Roughness, Metallic, AO, Emissive, ORM, Extra
        std::filesystem::path SourcePath;
        std::filesystem::path DestinationPath;
        std::string VfsReference;
    };

    struct AssetImportResult {
        bool Success = false;
        bool DryRun = false;
        std::string ErrorMessage;

        std::filesystem::path ProjectPath;
        std::filesystem::path AssetDirectory;
        std::string ResolvedName;

        std::vector<std::filesystem::path> CandidateModels;
        std::filesystem::path SelectedModelSource;
        std::filesystem::path MeshDestinationPath;
        std::string MeshVfsReference;
        bool IsModelPackage = false;
        size_t MeshPartCount = 0;

        std::vector<ImportedTextureSlot> Textures;
        std::vector<std::filesystem::path> IgnoredTextures;

        std::filesystem::path PrefabDestinationPath;
        std::string PrefabVfsReference;

        std::filesystem::path ScenePath;
        u64 SpawnedEntityUUID = 0;
        std::string SpawnedEntityTag;

        bool LintExecuted = false;
        bool LintPassed = true;
        size_t LintErrorCount = 0;
        size_t LintWarningCount = 0;
        AssetLintReport LintReport;

        std::string FormatText() const;
        std::string FormatJsonV1() const;
    };

    class AssetImporter {
    public:
        static AssetImportResult Import(const AssetImportRequest& request);
    };

} // namespace Kite
