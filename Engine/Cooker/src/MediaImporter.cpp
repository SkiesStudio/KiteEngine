#include <Kite/MediaImporter.hpp>

#include <Kite/DecodedImage.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ParticleVectorField.hpp>
#include <Kite/Path.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/TextureDescriptor.hpp>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace Kite {
namespace {

    using namespace AssetImportCommon;

    const char* MediaKindToString(MediaAssetKind kind) {
        switch (kind) {
            case MediaAssetKind::Audio:           return "audio";
            case MediaAssetKind::Texture:         return "texture";
            case MediaAssetKind::HDRI:            return "hdri";
            case MediaAssetKind::IES:             return "ies";
            case MediaAssetKind::ColorLUT:        return "lut";
            case MediaAssetKind::VectorField:     return "vectorfield";
            case MediaAssetKind::PhysicsMaterial: return "physics-material";
            case MediaAssetKind::Auto:
            default:                              return "auto";
        }
    }

    MediaAssetKind DetectMediaKindFromExtension(const std::filesystem::path& path) {
        const std::string ext = NormalizedExt(path);
        if (ext == ".wav" || ext == ".mp3" || ext == ".ogg" || ext == ".flac") return MediaAssetKind::Audio;
        if (ext == ".hdr" || ext == ".exr") return MediaAssetKind::HDRI;
        if (ext == ".ies") return MediaAssetKind::IES;
        if (ext == ".cube") return MediaAssetKind::ColorLUT;
        if (ext == ".fga") return MediaAssetKind::VectorField;
        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".webp") {
            return MediaAssetKind::Texture;
        }
        return MediaAssetKind::Auto;
    }

    bool ValidateAudioBytes(std::span<const uint8_t> bytes,
                            const std::string& ext,
                            uint32_t& outSampleRate,
                            uint32_t& outChannels,
                            std::string& outError) {
        outSampleRate = 0u;
        outChannels = 0u;
        outError.clear();
        if (bytes.size() < 12u) {
            outError = "Audio file is empty or truncated";
            return false;
        }

        auto readU16LE = [&](size_t off) -> uint16_t {
            return static_cast<uint16_t>(bytes[off]) | (static_cast<uint16_t>(bytes[off + 1u]) << 8);
        };
        auto readU32LE = [&](size_t off) -> uint32_t {
            return static_cast<uint32_t>(bytes[off]) |
                   (static_cast<uint32_t>(bytes[off + 1u]) << 8) |
                   (static_cast<uint32_t>(bytes[off + 2u]) << 16) |
                   (static_cast<uint32_t>(bytes[off + 3u]) << 24);
        };

        if (ext == ".wav") {
            if (std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
                outError = "Invalid RIFF/WAVE header";
                return false;
            }
            size_t off = 12u;
            bool foundFmt = false;
            while (off + 8u <= bytes.size()) {
                const uint32_t chunkSize = readU32LE(off + 4u);
                if (std::memcmp(bytes.data() + off, "fmt ", 4) == 0 && off + 24u <= bytes.size()) {
                    outChannels = readU16LE(off + 10u);
                    outSampleRate = readU32LE(off + 12u);
                    foundFmt = (outChannels > 0u && outSampleRate > 0u);
                    break;
                }
                const size_t step = 8u + static_cast<size_t>(chunkSize) + (chunkSize & 1u);
                if (step == 0u || off + step > bytes.size()) break;
                off += step;
            }
            if (!foundFmt) {
                outError = "Missing valid fmt chunk in WAV file";
                return false;
            }
            return true;
        }
        if (ext == ".ogg") {
            if (std::memcmp(bytes.data(), "OggS", 4) != 0) {
                outError = "Invalid OggS container signature";
                return false;
            }
            return true;
        }
        if (ext == ".flac") {
            if (std::memcmp(bytes.data(), "fLaC", 4) != 0) {
                outError = "Invalid fLaC signature";
                return false;
            }
            return true;
        }
        if (ext == ".mp3") {
            const bool id3 = (std::memcmp(bytes.data(), "ID3", 3) == 0);
            const bool mpegSync = (bytes[0] == 0xFFu && (bytes[1] & 0xE0u) == 0xE0u);
            if (!id3 && !mpegSync) {
                outError = "Invalid MP3 (ID3/MPEG sync) header";
                return false;
            }
            return true;
        }
        outError = "Unsupported audio format: " + ext;
        return false;
    }

    std::filesystem::path DefaultOutputRelForMedia(MediaAssetKind kind,
                                                   const std::string& name,
                                                   const std::filesystem::path& sourcePath) {
        const std::string ext = sourcePath.empty() ? ".kiteasset" : NormalizedExt(sourcePath);
        switch (kind) {
            case MediaAssetKind::Audio:           return std::filesystem::path("audio") / (name + ext);
            case MediaAssetKind::Texture:         return std::filesystem::path("textures") / (name + ext);
            case MediaAssetKind::HDRI:
            case MediaAssetKind::IES:
            case MediaAssetKind::ColorLUT:        return std::filesystem::path("lighting") / (name + ext);
            case MediaAssetKind::VectorField:     return std::filesystem::path("vfx") / (name + ext);
            case MediaAssetKind::PhysicsMaterial: return std::filesystem::path("physics") / (name + ".kiteasset");
            default:                              return std::filesystem::path("assets") / (name + ext);
        }
    }

} // namespace

    MediaImportResult MediaImporter::Import(const MediaImportRequest& rawRequest) {
        MediaImportResult result{};
        result.DryRun = rawRequest.DryRun;

        std::error_code ec;
        const std::filesystem::path callerCwd = std::filesystem::current_path(ec);
        MediaImportRequest request = rawRequest;
        request.ProjectPath = AbsolutizeFromCallerCwd(request.ProjectPath, callerCwd);
        request.SourcePath = AbsolutizeFromCallerCwd(request.SourcePath, callerCwd);
        request.EnginePluginRoot = AbsolutizeFromCallerCwd(request.EnginePluginRoot, callerCwd);

        ResolvedProjectContext projCtx{};
        if (!ResolveProjectContext(request.ProjectPath, projCtx, result.ErrorMessage)) {
            return result;
        }
        result.ProjectPath = projCtx.ProjectPath;
        result.AssetDirectory = projCtx.AssetDirectory;

        MediaAssetKind resolvedKind = request.Kind;
        if (resolvedKind == MediaAssetKind::Auto) {
            if (request.SourcePath.empty()) {
                result.ErrorMessage = "Missing SourcePath (specify --source or --kind physics-material)";
                return result;
            }
            resolvedKind = DetectMediaKindFromExtension(request.SourcePath);
            if (resolvedKind == MediaAssetKind::Auto) {
                result.ErrorMessage = "Could not detect media kind from extension: " + PathToUtf8(request.SourcePath);
                return result;
            }
        }
        result.ResolvedKind = MediaKindToString(resolvedKind);

        if (resolvedKind != MediaAssetKind::PhysicsMaterial) {
            if (request.SourcePath.empty() || !std::filesystem::is_regular_file(request.SourcePath, ec)) {
                result.ErrorMessage = "Media source file does not exist: " + PathToUtf8(request.SourcePath);
                return result;
            }
            result.SourcePath = std::filesystem::weakly_canonical(request.SourcePath, ec);
            if (ec || result.SourcePath.empty()) result.SourcePath = request.SourcePath;
        }

        result.ResolvedName = SanitizeIdentifier(
            request.AssetName.empty()
                ? (result.SourcePath.empty() ? std::string("NewPhysicsMaterial") : PathToUtf8(result.SourcePath.stem()))
                : request.AssetName);

        std::optional<ScopedAssetDirectoryGuard> assetDirGuard;
        assetDirGuard.emplace(projCtx.AssetDirectory, projCtx.ProjectRoot);

        // Pre-validate payload before writing anything
        if (resolvedKind == MediaAssetKind::Texture || resolvedKind == MediaAssetKind::HDRI) {
            const auto bytes = FileSystem::ReadBinaryFile(result.SourcePath);
            ImageInfo info{};
            if (!ProbeImageInfo(bytes, info, &result.ErrorMessage)) {
                if (result.ErrorMessage.empty()) result.ErrorMessage = "Failed probing image header";
                return result;
            }
            result.Width = info.Width;
            result.Height = info.Height;
            result.Channels = info.Channels;
        } else if (resolvedKind == MediaAssetKind::Audio) {
            const auto bytes = FileSystem::ReadBinaryFile(result.SourcePath);
            if (!ValidateAudioBytes(bytes, NormalizedExt(result.SourcePath),
                                    result.AudioSampleRate, result.AudioChannels, result.ErrorMessage)) {
                return result;
            }
        } else if (resolvedKind == MediaAssetKind::VectorField) {
            ParticleVectorFieldData vf{};
            if (!ParticleVectorFieldData::LoadFromFile(PathToUtf8(result.SourcePath), vf, &result.ErrorMessage) || !vf.IsValid()) {
                if (result.ErrorMessage.empty()) result.ErrorMessage = "Invalid .fga vector field source";
                return result;
            }
            result.VectorFieldDim[0] = vf.SizeX;
            result.VectorFieldDim[1] = vf.SizeY;
            result.VectorFieldDim[2] = vf.SizeZ;
        }

        std::filesystem::path outRel = request.OutputRelativePath.empty()
            ? DefaultOutputRelForMedia(resolvedKind, result.ResolvedName, result.SourcePath)
            : request.OutputRelativePath;
        if (resolvedKind == MediaAssetKind::PhysicsMaterial) {
            outRel = NormalizeExtension(outRel, ".kiteasset");
        }
        if ((resolvedKind == MediaAssetKind::Texture) && request.MaxTextureResolution > 0u &&
            (result.Width > request.MaxTextureResolution || result.Height > request.MaxTextureResolution)) {
            outRel.replace_extension(".png");
        }

        result.DestinationPath = ResolveRelativeInsideRoot(projCtx.AssetDirectory, outRel, result.ErrorMessage);
        if (!result.ErrorMessage.empty()) return result;
        FileSystem::MakeAssetReference(result.DestinationPath, result.DestinationVfs);

        if ((resolvedKind == MediaAssetKind::Texture || resolvedKind == MediaAssetKind::HDRI) && request.CreateTextureDescriptor) {
            result.DescriptorPath = result.DestinationPath;
            result.DescriptorPath.replace_extension(".kiteasset");
            FileSystem::MakeAssetReference(result.DescriptorPath, result.DescriptorVfs);
        }

        if (request.DryRun) {
            result.Success = true;
            return result;
        }

        std::filesystem::create_directories(result.DestinationPath.parent_path(), ec);

        if (resolvedKind == MediaAssetKind::PhysicsMaterial) {
            PhysicsMaterial mat{};
            mat.Name = result.ResolvedName;
            mat.Friction = request.Friction;
            mat.Restitution = request.Restitution;
            mat.Density = request.Density;
            mat.SurfaceTag = request.SurfaceTag.empty() ? std::string("Default") : request.SurfaceTag;
            PhysicsMaterial::CombineModeFromString(request.FrictionCombine, mat.FrictionCombine);
            PhysicsMaterial::CombineModeFromString(request.RestitutionCombine, mat.RestitutionCombine);
            if (!PhysicsMaterial::Save(result.DestinationPath, mat)) {
                result.ErrorMessage = "PhysicsMaterial::Save failed: " + PathToUtf8(result.DestinationPath);
                return result;
            }
        } else if (resolvedKind == MediaAssetKind::Texture) {
            const std::string slotName = (ToLowerAscii(request.TextureType) == "normalmap") ? "Normal"
                : (ToLowerAscii(request.TextureType) == "data" ? "Roughness" : "Albedo");
            std::vector<ImportedTextureSlot> single{ { slotName, result.SourcePath, result.DestinationPath, result.DestinationVfs } };
            if (!MaterializeImportedTextures(single, request.MaxTextureResolution, request.SkipExisting, result.ErrorMessage)) {
                return result;
            }
        } else {
            if (!SameExistingFile(result.SourcePath, result.DestinationPath) &&
                !(request.SkipExisting && std::filesystem::exists(result.DestinationPath, ec))) {
                if (!std::filesystem::copy_file(result.SourcePath, result.DestinationPath,
                                                std::filesystem::copy_options::overwrite_existing, ec)) {
                    result.ErrorMessage = "Failed copying media file: " + ec.message();
                    return result;
                }
            }
        }

        if (!result.DescriptorPath.empty()) {
            TextureDescriptor desc = TextureDescriptor::CreateFromImageFile(result.DestinationPath, projCtx.AssetDirectory);
            desc.Source = result.DestinationVfs;
            if (!request.TextureType.empty()) desc.Type = request.TextureType;
            else if (resolvedKind == MediaAssetKind::HDRI) desc.Type = "CubemapHDR";
            if (request.MaxTextureResolution > 0u) desc.MaxResolution = request.MaxTextureResolution;
            if (!TextureDescriptor::Save(PathToUtf8(result.DescriptorPath), desc)) {
                result.ErrorMessage = "Failed saving TextureDescriptor: " + PathToUtf8(result.DescriptorPath);
                return result;
            }
        }

        assetDirGuard.reset();

        if (request.RunLint) {
            result.LintReport = RunProjectLint(result.ProjectPath, request.EnginePluginRoot);
            result.LintExecuted = true;
            result.LintPassed = result.LintReport.Passed();
            result.LintErrorCount = result.LintReport.ErrorCount;
            result.LintWarningCount = result.LintReport.WarningCount;
        }

        result.Success = true;
        return result;
    }

    std::string MediaImportResult::FormatText() const {
        std::ostringstream oss;
        if (!Success) {
            oss << "KiteCooker import-media FAIL: " << ErrorMessage << "\n";
            return oss.str();
        }
        oss << "KiteCooker import-media " << (DryRun ? "DRY-RUN PASS" : "PASS")
            << " [" << ResolvedName << "]\n"
            << "  Project:   " << PathToUtf8(ProjectPath) << "\n"
            << "  Kind:      " << ResolvedKind << "\n"
            << "  Output:    " << PathToUtf8(DestinationPath) << " (vfs=" << DestinationVfs << ")\n";
        if (!DescriptorVfs.empty()) {
            oss << "  Desc:      " << DescriptorVfs << "\n";
        }
        if (Width > 0u) oss << "  Image:     " << Width << "x" << Height << " (" << Channels << "ch)\n";
        if (AudioSampleRate > 0u) oss << "  Audio:     " << AudioSampleRate << "Hz, " << AudioChannels << "ch\n";
        if (VectorFieldDim[0] > 0u) {
            oss << "  Grid:      " << VectorFieldDim[0] << "x" << VectorFieldDim[1] << "x" << VectorFieldDim[2] << "\n";
        }
        if (LintExecuted) {
            oss << "  Lint:      " << (LintPassed ? "PASS" : "FAIL")
                << " (" << LintErrorCount << " errors, " << LintWarningCount << " warnings)\n";
        }
        return oss.str();
    }

    std::string MediaImportResult::FormatJsonV1() const {
        std::ostringstream out;
        out << "{\"schemaVersion\":1"
            << ",\"importer\":\"media\""
            << ",\"status\":\"" << (Success ? "pass" : "fail") << "\""
            << ",\"dryRun\":" << (DryRun ? "true" : "false")
            << ",\"error\":\"" << EscapeJsonString(ErrorMessage) << "\""
            << ",\"projectPath\":\"" << EscapeJsonString(PathToUtf8(ProjectPath)) << "\""
            << ",\"assetDirectory\":\"" << EscapeJsonString(PathToUtf8(AssetDirectory)) << "\""
            << ",\"resolvedName\":\"" << EscapeJsonString(ResolvedName) << "\""
            << ",\"resolvedKind\":\"" << EscapeJsonString(ResolvedKind) << "\""
            << ",\"destination\":\"" << EscapeJsonString(PathToUtf8(DestinationPath)) << "\""
            << ",\"destinationVfs\":\"" << EscapeJsonString(DestinationVfs) << "\""
            << ",\"descriptorVfs\":\"" << EscapeJsonString(DescriptorVfs) << "\""
            << ",\"width\":" << Width
            << ",\"height\":" << Height
            << ",\"channels\":" << Channels
            << ",\"audioSampleRate\":" << AudioSampleRate
            << ",\"audioChannels\":" << AudioChannels
            << ",\"vectorFieldDim\":[" << VectorFieldDim[0] << "," << VectorFieldDim[1] << "," << VectorFieldDim[2] << "]"
            << ",\"lintExecuted\":" << (LintExecuted ? "true" : "false")
            << ",\"lintPassed\":" << (LintPassed ? "true" : "false")
            << ",\"lintErrorCount\":" << LintErrorCount
            << ",\"lintWarningCount\":" << LintWarningCount
            << "}";
        return out.str();
    }

} // namespace Kite
