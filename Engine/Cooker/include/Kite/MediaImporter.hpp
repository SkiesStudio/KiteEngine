#pragma once

#include <Kite/AssetImportCommon.hpp>

#include <cstdint>
#include <filesystem>
#include <string>

namespace Kite {

    enum class MediaAssetKind : uint8_t {
        Auto = 0,
        Audio = 1,
        Texture = 2,
        HDRI = 3,
        IES = 4,
        ColorLUT = 5,
        VectorField = 6,
        PhysicsMaterial = 7
    };

    struct MediaImportRequest {
        std::filesystem::path ProjectPath;         // Required path to .kiteproj
        std::filesystem::path SourcePath;          // Source file (required except for PhysicsMaterial generation)
        MediaAssetKind Kind = MediaAssetKind::Auto;
        std::string AssetName;                     // Optional clean asset name
        std::filesystem::path OutputRelativePath;  // Optional exact path relative to AssetDir

        // Texture / HDRI options
        bool CreateTextureDescriptor = false;
        std::string TextureType;                   // Color | NormalMap | Data | CubemapHDR
        uint32_t MaxTextureResolution = 0;

        // PhysicsMaterial options
        float Friction = 0.5f;
        float Restitution = 0.0f;
        float Density = 1000.0f;
        std::string SurfaceTag = "Default";
        std::string FrictionCombine = "Average";
        std::string RestitutionCombine = "Max";

        bool SkipExisting = false;
        bool RunLint = true;
        bool DryRun = false;
        std::filesystem::path EnginePluginRoot;
    };

    struct MediaImportResult {
        bool Success = false;
        bool DryRun = false;
        std::string ErrorMessage;

        std::filesystem::path ProjectPath;
        std::filesystem::path AssetDirectory;
        std::string ResolvedName;
        std::string ResolvedKind;

        std::filesystem::path SourcePath;
        std::filesystem::path DestinationPath;
        std::string DestinationVfs;
        std::filesystem::path DescriptorPath;
        std::string DescriptorVfs;

        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t Channels = 0;
        uint32_t AudioSampleRate = 0;
        uint32_t AudioChannels = 0;
        uint32_t VectorFieldDim[3]{ 0u, 0u, 0u };

        bool LintExecuted = false;
        bool LintPassed = true;
        size_t LintErrorCount = 0;
        size_t LintWarningCount = 0;
        AssetLintReport LintReport;

        std::string FormatText() const;
        std::string FormatJsonV1() const;
    };

    class MediaImporter {
    public:
        static MediaImportResult Import(const MediaImportRequest& request);
    };

} // namespace Kite
