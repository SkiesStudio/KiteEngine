#pragma once

#include <Kite/AssetLinter.hpp>
#include <Kite/Types.hpp>

#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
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
        std::filesystem::path Height;
    };

    struct ImportedTextureSlot {
        std::string Slot; // Albedo, Normal, Roughness, Metallic, AO, Emissive, ORM, Extra
        std::filesystem::path SourcePath;
        std::filesystem::path DestinationPath;
        std::string VfsReference;
        std::string Origin = "filename";
    };

    struct ResolvedMaterialSettings {
        bool Textured = false;
        std::string TextureMode = "SeparateMaps";
        glm::vec4 AlbedoColor{ 1.0f, 1.0f, 1.0f, 1.0f };
        std::string AlbedoPath;
        bool UseAlbedoMap = false;
        std::string NormalPath;
        bool UseNormalMap = false;
        bool FlipNormalY = false;
        float NormalStrength = 1.0f;
        std::string RoughnessPath;
        bool UseRoughnessMap = false;
        float Roughness = 0.5f;
        std::string MetallicPath;
        bool UseMetallicMap = false;
        float Metallic = 0.0f;
        std::string AOPath;
        bool UseAOMap = false;
        float AOStrength = 1.0f;
        std::string EmissivePath;
        bool UseEmissiveMap = false;
        glm::vec3 EmissionColor{ 0.0f, 0.0f, 0.0f };
        float EmissionIntensity = 0.0f;
        std::string ORMPath;
        bool UseORMMap = false;
        std::string HeightPath;
        bool UseHeightMap = false;
        std::string ReliefMode = "None";
        float HeightScale = 0.03f;
        int ParallaxMinSteps = 8;
        int ParallaxMaxSteps = 32;
        float ParallaxReferencePlane = 0.5f;
        float POMSelfShadowStrength = 0.65f;
        float DisplacementMagnitude = 0.0f;
        float DisplacementCenter = 0.5f;
        bool PackORMHeightInAlpha = false;
        glm::vec2 UVScale{ 1.0f, 1.0f };
        glm::vec2 UVOffset{ 0.0f, 0.0f };
        std::string SurfaceType = "Opaque";
        std::string CullMode = "Back";
        float AlphaCutoff = 0.5f;
    };

    struct ResolvedProjectContext {
        std::filesystem::path ProjectPath;
        std::filesystem::path ProjectRoot;
        std::filesystem::path AssetDirectory;
        uint32_t DevelopmentMaxTextureResolution = 2048u;
    };

    struct ScopedAssetDirectoryGuard {
        std::filesystem::path PreviousAssetDir;
        std::filesystem::path PreviousCwd;

        ScopedAssetDirectoryGuard(const std::filesystem::path& assetDir,
                                  const std::filesystem::path& projectRoot);
        ~ScopedAssetDirectoryGuard();

        ScopedAssetDirectoryGuard(const ScopedAssetDirectoryGuard&) = delete;
        ScopedAssetDirectoryGuard& operator=(const ScopedAssetDirectoryGuard&) = delete;
    };

    namespace AssetImportCommon {

        std::string ToLowerAscii(std::string_view text);
        std::string NormalizedExt(const std::filesystem::path& path);
        std::string StripCarriageReturns(std::string_view input);
        std::string TrimAscii(std::string_view text);
        std::string EscapeJsonString(std::string_view input);
        std::string SanitizeIdentifier(std::string_view raw);

        std::vector<std::string> SplitLowerTokens(std::string_view text);
        bool HasAnyToken(const std::vector<std::string>& tokens, const std::vector<std::string>& targets);

        bool IsSupportedTextureExt(const std::string& ext);
        bool IsAuxiliaryOrThumbnailTexture(const std::filesystem::path& path);
        std::string ClassifyTextureSlot(const std::filesystem::path& path);

        bool IsInsideDirectory(const std::filesystem::path& rootDir, const std::filesystem::path& candidate);
        std::filesystem::path NormalizeExtension(std::filesystem::path path, std::string_view requiredExt);
        std::filesystem::path ResolveRelativeInsideRoot(const std::filesystem::path& root,
                                                        const std::filesystem::path& inputPath,
                                                        std::string& outError);
        bool SameExistingFile(const std::filesystem::path& a, const std::filesystem::path& b);
        std::filesystem::path AbsolutizeFromCallerCwd(const std::filesystem::path& p,
                                                       const std::filesystem::path& callerCwd);
        std::filesystem::path ResolveSceneTargetPath(const std::filesystem::path& sceneInput,
                                                     const std::filesystem::path& assetDir,
                                                     bool createIfMissing,
                                                     std::string& outError);

        bool ResolveProjectContext(const std::filesystem::path& projectPathInput,
                                   ResolvedProjectContext& outCtx,
                                   std::string& outError);

        void DiscoverPBRTextures(const std::filesystem::path& sourcePath,
                                 const std::filesystem::path& selectedModel,
                                 const std::filesystem::path& texDestDir,
                                 bool importTextures,
                                 bool copyAllTextures,
                                 std::string_view preferredResolution,
                                 uint32_t maxResolution,
                                 const PBRTextureSetInput& explicitTextures,
                                 std::vector<ImportedTextureSlot>& outSlots,
                                 std::vector<std::filesystem::path>& outIgnored,
                                 std::string& outError);

        bool MaterializeImportedTextures(const std::vector<ImportedTextureSlot>& textures,
                                         uint32_t maxResolution,
                                         bool skipExisting,
                                         std::string& outError);

        ResolvedMaterialSettings BuildMaterialSettings(const std::vector<ImportedTextureSlot>& textures);

        std::vector<std::string> BuildMaterialSectionLines(const ResolvedMaterialSettings& mat,
                                                           uint64_t materialHandle = 0ull,
                                                           const std::string& materialAssetPath = {});

        std::string ExtractSceneHeaderName(std::string_view text, const std::string& fallbackName);
        std::string ReplaceSceneHeaderName(std::string serialized, const std::string& sceneName);

        AssetLintReport RunProjectLint(const std::filesystem::path& projectPath,
                                       const std::filesystem::path& enginePluginRoot);

        bool WriteRgba8PngFile(const std::filesystem::path& destPath,
                               uint32_t width,
                               uint32_t height,
                               std::span<const uint8_t> rgbaPixels,
                               std::string& outError);

    } // namespace AssetImportCommon

} // namespace Kite
