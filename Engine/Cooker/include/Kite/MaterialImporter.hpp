#pragma once

#include <Kite/AssetImportCommon.hpp>
#include <Kite/HeightFromNormalSolver.hpp>

#include <glm/glm.hpp>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Kite {

    struct MaterialImportRequest {
        std::filesystem::path ProjectPath;            // Required path to .kiteproj
        std::filesystem::path SourcePath;             // Pack directory or texture file (optional if ExplicitTextures set)
        std::string AssetName;                        // Clean base name (defaults to folder/file stem)
        std::string PreferredResolution = "2k";       // Auto-pick priority when multiple resolutions exist
        uint32_t MaxTextureResolution = 0;            // 0 = preserve original; >0 downscales oversized PBR maps (e.g. 2048)
        std::filesystem::path MaterialRelativePath;   // Default: materials/<Name>.kiteasset
        std::filesystem::path TextureRelativeDir;     // Default: textures/<Name>

        bool CopyAllTextures = false;                 // Copy unmapped extra maps (excluding thumbnails/previews)
        bool SkipExisting = false;                    // Reuse existing textures on disk if present
        bool CreateTextureDescriptors = false;        // Also generate TextureDescriptor .kiteasset per texture

        glm::vec4 AlbedoColor{ 1.0f, 1.0f, 1.0f, 1.0f };
        glm::vec2 UVTiling{ 1.0f, 1.0f };
        glm::vec2 UVOffset{ 0.0f, 0.0f };
        std::string SurfaceType = "Opaque";           // Opaque | Cutout | Transparent | Additive
        std::string CullMode = "Back";                // Back | Front | None (TwoSided)
        float AlphaCutoff = 0.5f;
        float NormalStrength = 1.0f;
        std::optional<float> MetallicOverride;
        std::optional<float> RoughnessOverride;

        // M51 Relief, Height, POM & Displacement Controls
        std::optional<std::string> ReliefModeOverride; // None | ParallaxOcclusion | NaniteTessellation | Auto
        std::optional<float> HeightScaleOverride;
        std::optional<int> ParallaxMinStepsOverride;
        std::optional<int> ParallaxMaxStepsOverride;
        std::optional<float> ParallaxReferencePlaneOverride;
        std::optional<float> POMSelfShadowStrengthOverride;
        std::optional<float> DisplacementMagnitudeOverride;
        std::optional<float> DisplacementCenterOverride;
        bool HeightFromNormal = false;                 // Synthesize Height from Normal via periodic Poisson solver
        bool AutoRelief = false;                       // Auto-synthesize Height & enable ReliefMode=Auto when missing height
        bool PackORMHeightInAlpha = false;             // Pack Height [0..250] into ORM.a (leaving 255 as legacy sentinel)
        std::optional<bool> FlipNormalYOverride;       // Optional explicit DirectX (-Y) normal green-channel flip override

        // Optional Master Graph/Instance inheritance (writes MaterialInstance instead of flat Material)
        std::filesystem::path ParentMaterialPath;

        // Optional scene entity material assignment
        std::filesystem::path ScenePath;
        std::string TargetEntityTag;

        bool RunLint = true;
        bool DryRun = false;
        std::filesystem::path EnginePluginRoot;

        PBRTextureSetInput ExplicitTextures;
    };

    struct MaterialImportResult {
        struct MapInfo {
            std::string SourceHash;
            uint32_t Width = 0, Height = 0, TargetWidth = 0, TargetHeight = 0;
        };
        std::vector<MapInfo> MapDetails;
        HeightSynthesis::MaterialPackDisplacementHints Hints;
        std::string NormalOrigin = "default";
        float HeightScale = 0, Magnitude = 0, Center = 0;
        bool PackedHeight = false;
        bool Success = false;
        bool DryRun = false;
        bool IsMaterialInstance = false;
        bool SynthesizedHeightFromNormal = false;
        bool FlipNormalY = false;
        float NormalYCorrelation = 0.0f;
        std::string ErrorMessage;

        std::filesystem::path ProjectPath;
        std::filesystem::path AssetDirectory;
        std::string ResolvedName;
        std::string TextureMode = "SeparateMaps";

        std::filesystem::path MaterialDestinationPath;
        std::string MaterialVfsReference;
        uint64_t MaterialUUID = 0;

        std::vector<ImportedTextureSlot> Textures;
        std::vector<std::filesystem::path> IgnoredTextures;
        std::vector<std::string> TextureDescriptorVfs;

        std::filesystem::path ScenePath;
        uint64_t AssignedEntityUUID = 0;
        std::string AssignedEntityTag;

        bool LintExecuted = false;
        bool LintPassed = true;
        size_t LintErrorCount = 0;
        size_t LintWarningCount = 0;
        AssetLintReport LintReport;

        std::string FormatText() const;
        std::string FormatJsonV1() const;
    };

    class MaterialImporter {
    public:
        static MaterialImportResult Import(const MaterialImportRequest& request);
    };

} // namespace Kite
