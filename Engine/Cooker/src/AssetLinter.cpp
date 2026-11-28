#include <Axle/AssetLinter.hpp>
#include <Axle/AssetDSL.hpp>
#include <Axle/DecodedImage.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/Path.hpp>
#include <Axle/TextureDescriptor.hpp>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <sstream>
#include <system_error>
#include <unordered_set>

namespace Axle {

    namespace {

        std::string ToLowerAscii(std::string_view sv) {
            std::string out(sv);
            std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return out;
        }

        std::string NormalizeLookupKey(std::string_view raw) {
            std::string s(raw);
            for (char& ch : s) {
                if (ch == '\\') ch = '/';
            }
            while (s.rfind("./", 0) == 0) s.erase(0, 2);
            while (!s.empty() && s.front() == '/') s.erase(0, 1);
            s = ToLowerAscii(s);
            if (s.rfind("assets/", 0) == 0) s.erase(0, 7);
            return s;
        }

        bool IsImageExtension(const std::string& extLower) {
            return extLower == ".png" || extLower == ".jpg" || extLower == ".jpeg" ||
                   extLower == ".tga" || extLower == ".bmp" || extLower == ".hdr" ||
                   extLower == ".psd" || extLower == ".gif" || extLower == ".pic";
        }

        bool IsValidDescriptorType(const std::string& type) {
            const std::string lower = ToLowerAscii(type);
            return lower == "color" || lower == "normalmap" || lower == "data" || lower == "cubemaphdr";
        }

        bool IsValidDescriptorCompression(const std::string& comp) {
            if (comp.empty()) return true;
            const std::string lower = ToLowerAscii(comp);
            return lower == "bc1" || lower == "bc3" || lower == "bc4" || lower == "bc5" ||
                   lower == "bc7" || lower == "rgba8" || lower == "rgba16f" ||
                   lower == "none" || lower == "uncompressed" || lower == "auto";
        }

        std::string EscapeJsonString(std::string_view s) {
            std::string out;
            out.reserve(s.size() + 8);
            for (unsigned char c : s) {
                switch (c) {
                    case '"':  out += "\\\""; break;
                    case '\\': out += "\\\\"; break;
                    case '\b': out += "\\b"; break;
                    case '\f': out += "\\f"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    default:
                        if (c < 0x20) {
                            char buf[8];
                            snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                            out += buf;
                        } else {
                            out += static_cast<char>(c);
                        }
                        break;
                }
            }
            return out;
        }

        const std::vector<std::string>& FindProvenance(const CookGraph& graph,
                                                       const std::string& normKey,
                                                       const std::vector<std::string>& fallback) {
            auto it = graph.ProvenanceByAsset.find(normKey);
            if (it != graph.ProvenanceByAsset.end() && !it->second.empty()) {
                return it->second;
            }
            return fallback;
        }

    } // namespace

    bool AssetLinter::ResolveProfile(const ProjectConfig& config,
                                     std::string_view requestedName,
                                     ProjectCookProfileConfig& outProfile,
                                     std::string& outResolvedName) {
        std::string target = requestedName.empty()
            ? (config.DefaultCookProfile.empty() ? std::string("Development") : config.DefaultCookProfile)
            : std::string(requestedName);

        std::string lower = ToLowerAscii(target);
        if (lower == "dev") {
            target = "Development";
            lower = "development";
        } else if (lower == "ship") {
            target = "Shipping";
            lower = "shipping";
        }

        for (const auto& p : config.CookProfiles) {
            if (ToLowerAscii(p.Name) == lower) {
                outProfile = p;
                outResolvedName = p.Name;
                return true;
            }
        }
        return false;
    }

    std::string AssetLintReport::FormatText() const {
        std::ostringstream out;
        out << "AxleCooker lint " << (Passed() ? "PASS" : "FAIL")
            << " [" << (ProfileName.empty() ? "Default" : ProfileName) << "]: "
            << ErrorCount << " errors, " << WarningCount << " warnings ("
            << ReachableAssetCount << " reachable, "
            << ExcludedEditorOnlyAssetCount << " editor-only excluded)\n";

        for (const auto& d : Diagnostics) {
            out << "  [" << (d.Severity == CookGraphDiagnosticSeverity::Error ? "ERROR" : "WARN") << "] "
                << d.Code << " " << d.SourcePath;
            if (!d.FieldOrNode.empty()) out << " (" << d.FieldOrNode << ")";
            if (!d.TargetPath.empty()) out << " -> " << d.TargetPath;
            out << ": " << d.Message << "\n";
            if (!d.ProvenanceChain.empty()) {
                out << "    provenance: ";
                for (size_t i = 0; i < d.ProvenanceChain.size(); ++i) {
                    if (i > 0) out << " -> ";
                    out << d.ProvenanceChain[i];
                }
                out << "\n";
            }
        }
        return out.str();
    }

    std::string AssetLintReport::FormatJsonV1() const {
        std::ostringstream out;
        out << "{\"schemaVersion\":" << SchemaVersion
            << ",\"profile\":\"" << EscapeJsonString(ProfileName) << "\""
            << ",\"status\":\"" << (Passed() ? "pass" : "fail") << "\""
            << ",\"exitCode\":" << static_cast<int>(ExitCode)
            << ",\"warningsAsErrors\":" << (WarningsAsErrors ? "true" : "false")
            << ",\"errorCount\":" << ErrorCount
            << ",\"warningCount\":" << WarningCount
            << ",\"reachableAssetCount\":" << ReachableAssetCount
            << ",\"excludedEditorOnlyAssetCount\":" << ExcludedEditorOnlyAssetCount
            << ",\"prunedEditorOnlyEntityCount\":" << PrunedEditorOnlyEntityCount
            << ",\"diagnostics\":[";
        for (size_t i = 0; i < Diagnostics.size(); ++i) {
            const auto& d = Diagnostics[i];
            if (i > 0) out << ",";
            out << "{\"severity\":\"" << (d.Severity == CookGraphDiagnosticSeverity::Error ? "error" : "warning") << "\""
                << ",\"code\":\"" << EscapeJsonString(d.Code) << "\""
                << ",\"sourcePath\":\"" << EscapeJsonString(d.SourcePath) << "\""
                << ",\"fieldOrNode\":\"" << EscapeJsonString(d.FieldOrNode) << "\""
                << ",\"targetPath\":\"" << EscapeJsonString(d.TargetPath) << "\""
                << ",\"message\":\"" << EscapeJsonString(d.Message) << "\""
                << ",\"provenance\":[";
            for (size_t j = 0; j < d.ProvenanceChain.size(); ++j) {
                if (j > 0) out << ",";
                out << "\"" << EscapeJsonString(d.ProvenanceChain[j]) << "\"";
            }
            out << "]}";
        }
        out << "]}";
        return out.str();
    }

    AssetLintReport AssetLinter::LintSnapshot(const CookSnapshot& snapshot,
                                              const CookGraph& graph,
                                              const AssetLintOptions& options) {
        AssetLintReport report;
        report.SchemaVersion = 1;
        report.ProjectPath = PathToUtf8(snapshot.ProjectPath);
        report.WarningsAsErrors = options.WarningsAsErrors;
        report.ReachableAssetCount = graph.ReachableRuntimeAssets.size();
        report.ExcludedEditorOnlyAssetCount = graph.EditorOnlyExcludedAssets.size();
        report.PrunedEditorOnlyEntityCount = graph.PrunedEditorOnlyEntityCount;
        report.Diagnostics = graph.Diagnostics;

        ProjectCookProfileConfig profile{};
        std::string resolvedProfileName;
        bool profileValid = ResolveProfile(snapshot.Config, options.ProfileName, profile, resolvedProfileName);
        report.ProfileName = profileValid
            ? resolvedProfileName
            : (options.ProfileName.empty()
                   ? (snapshot.Config.DefaultCookProfile.empty() ? std::string("Development") : snapshot.Config.DefaultCookProfile)
                   : options.ProfileName);

        const std::string projRelName = snapshot.ProjectPath.filename().empty()
            ? PathToUtf8(snapshot.ProjectPath)
            : PathToUtf8(snapshot.ProjectPath.filename());

        if (!profileValid) {
            report.Diagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error,
                "LINT_INVALID_PROFILE",
                projRelName,
                "CookProfiles",
                report.ProfileName,
                "Requested cook profile '" + report.ProfileName + "' is not defined in ProjectConfig",
                { projRelName }
            });
        } else {
            if (profile.MaxTextureResolution == 0) {
                profileValid = false;
                report.Diagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "LINT_INVALID_PROFILE",
                    projRelName,
                    "CookProfiles." + resolvedProfileName + ".MaxTextureResolution",
                    resolvedProfileName,
                    "Cook profile '" + resolvedProfileName + "' has MaxTextureResolution == 0",
                    { projRelName }
                });
            }
            const std::string compPolicyLower = ToLowerAscii(profile.TextureCompressionPolicy);
            if (compPolicyLower != "bcn" && compPolicyLower != "uncompressed") {
                profileValid = false;
                report.Diagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "LINT_INVALID_PROFILE",
                    projRelName,
                    "CookProfiles." + resolvedProfileName + ".TextureCompressionPolicy",
                    profile.TextureCompressionPolicy,
                    "Unsupported TextureCompressionPolicy '" + profile.TextureCompressionPolicy + "' (expected BCn or Uncompressed)",
                    { projRelName }
                });
            }
            if (profile.CompressionLevel < 0 || profile.CompressionLevel > 12) {
                profileValid = false;
                report.Diagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "LINT_INVALID_PROFILE",
                    projRelName,
                    "CookProfiles." + resolvedProfileName + ".CompressionLevel",
                    std::to_string(profile.CompressionLevel),
                    "CompressionLevel must be in [0..12]",
                    { projRelName }
                });
            }
        }

        if (graph.EntryRoots.empty()) {
            bool hasMissingEntryErr = false;
            for (const auto& d : report.Diagnostics) {
                if (d.Severity == CookGraphDiagnosticSeverity::Error &&
                    (d.Code == "LINT_MISSING_REQUIRED" || d.Code == "LINT_INVALID_PROJECT" || d.Code == "LINT_PATH_ESCAPE")) {
                    hasMissingEntryErr = true;
                    break;
                }
            }
            if (!hasMissingEntryErr) {
                report.Diagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning,
                    "LINT_NO_ENTRY_ROOTS",
                    projRelName,
                    "StartScene",
                    "",
                    "Project defines no StartScene, IncludedScenes, or DynamicAssetRoots",
                    { projRelName }
                });
            }
        }

        for (const auto& edge : graph.Edges) {
            if (edge.Requirement != AssetEdgeRequirement::OptionalWithFallback) continue;
            if (edge.TargetPath.empty() || edge.TargetPath.rfind("rt://", 0) == 0 ||
                edge.TargetPath.rfind("builtin://", 0) == 0 || edge.TargetPath.rfind("inline:", 0) == 0) {
                continue;
            }
            const std::string targetNorm = NormalizeLookupKey(edge.TargetPath);
            if (!snapshot.FileIndexByKey.contains(targetNorm)) {
                const std::string srcNorm = NormalizeLookupKey(edge.SourcePath);
                std::vector<std::string> prov = FindProvenance(graph, srcNorm, { edge.SourcePath });
                prov.push_back(edge.TargetPath);
                report.Diagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Warning,
                    "LINT_MISSING_OPTIONAL_REF",
                    edge.SourcePath,
                    edge.SourceFieldOrNode,
                    edge.TargetPath,
                    "Optional target '" + edge.TargetPath + "' is missing; runtime fallback will be used",
                    std::move(prov)
                });
            }
        }

        if (options.ValidateTextures && profileValid) {
            for (const auto& relPath : graph.ReachableRuntimeAssets) {
                const std::string normKey = NormalizeLookupKey(relPath);
                const auto idxIt = snapshot.FileIndexByKey.find(normKey);
                if (idxIt == snapshot.FileIndexByKey.end() || idxIt->second >= snapshot.Files.size()) {
                    continue;
                }
                const CookSnapshotFile& file = snapshot.Files[idxIt->second];
                const std::string extLower = ToLowerAscii(PathToUtf8(PathFromUtf8(file.RelativePath).extension()));
                const std::vector<std::string> fallbackProv = { file.RelativePath };
                const std::vector<std::string>& prov = FindProvenance(graph, normKey, fallbackProv);

                if (extLower == ".axleasset" && AssetDSL::PeekAssetKindFromFile(file.AbsolutePath) == AssetKind::Texture) {
                    const std::string text = FileSystem::ReadTextFile(file.AbsolutePath);
                    TextureDescriptor desc;
                    if (!TextureDescriptor::Deserialize(text, desc)) {
                        report.Diagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "LINT_INVALID_PROFILE_TEXTURE",
                            file.RelativePath,
                            "TextureDescriptor",
                            file.RelativePath,
                            "Failed to deserialize TextureDescriptor '" + file.RelativePath + "'",
                            prov
                        });
                        continue;
                    }
                    if (!IsValidDescriptorType(desc.Type)) {
                        report.Diagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "LINT_INVALID_PROFILE_TEXTURE",
                            file.RelativePath,
                            "type",
                            desc.Type,
                            "Unsupported TextureDescriptor type '" + desc.Type + "'",
                            prov
                        });
                    }
                    if (!IsValidDescriptorCompression(desc.Compression)) {
                        report.Diagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "LINT_INVALID_PROFILE_TEXTURE",
                            file.RelativePath,
                            "compression",
                            desc.Compression,
                            "Unsupported TextureDescriptor compression '" + desc.Compression + "'",
                            prov
                        });
                    }
                    if (desc.MaxResolution == 0) {
                        report.Diagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "LINT_INVALID_PROFILE_TEXTURE",
                            file.RelativePath,
                            "maxResolution",
                            "0",
                            "TextureDescriptor maxResolution must be greater than 0",
                            prov
                        });
                    }
                    continue;
                }

                if (IsImageExtension(extLower)) {
                    const auto bytes = FileSystem::ReadBinaryFile(file.AbsolutePath);
                    ImageInfo info;
                    std::string probeErr;
                    if (!ProbeImageInfo(bytes, info, &probeErr)) {
                        report.Diagnostics.push_back(CookGraphDiagnostic{
                            CookGraphDiagnosticSeverity::Error,
                            "LINT_INVALID_PROFILE_TEXTURE",
                            file.RelativePath,
                            "ImageHeader",
                            file.RelativePath,
                            "Corrupt or unreadable image '" + file.RelativePath + "': " + probeErr,
                            prov
                        });
                        continue;
                    }

                    if (info.Width > profile.MaxTextureResolution || info.Height > profile.MaxTextureResolution) {
                        if (profile.RejectOversizedTextures) {
                            report.Diagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Error,
                                "LINT_INVALID_PROFILE_TEXTURE",
                                file.RelativePath,
                                "Resolution",
                                std::to_string(info.Width) + "x" + std::to_string(info.Height),
                                "Texture '" + file.RelativePath + "' (" + std::to_string(info.Width) + "x" +
                                std::to_string(info.Height) + ") exceeds profile '" + resolvedProfileName +
                                "' MaxTextureResolution (" + std::to_string(profile.MaxTextureResolution) +
                                ") with RejectOversizedTextures=true",
                                prov
                            });
                        } else {
                            report.Diagnostics.push_back(CookGraphDiagnostic{
                                CookGraphDiagnosticSeverity::Warning,
                                "LINT_OVERSIZED_TEXTURE_WILL_DOWNSCALE",
                                file.RelativePath,
                                "Resolution",
                                std::to_string(info.Width) + "x" + std::to_string(info.Height),
                                "Texture '" + file.RelativePath + "' (" + std::to_string(info.Width) + "x" +
                                std::to_string(info.Height) + ") exceeds profile '" + resolvedProfileName +
                                "' MaxTextureResolution (" + std::to_string(profile.MaxTextureResolution) +
                                "); will downscale during cook",
                                prov
                            });
                        }
                    }
                }
            }
        }

        std::sort(report.Diagnostics.begin(), report.Diagnostics.end(),
                  [](const CookGraphDiagnostic& a, const CookGraphDiagnostic& b) {
                      if (a.Severity != b.Severity) {
                          return static_cast<int>(a.Severity) > static_cast<int>(b.Severity);
                      }
                      if (a.SourcePath != b.SourcePath) return a.SourcePath < b.SourcePath;
                      if (a.FieldOrNode != b.FieldOrNode) return a.FieldOrNode < b.FieldOrNode;
                      if (a.Code != b.Code) return a.Code < b.Code;
                      if (a.TargetPath != b.TargetPath) return a.TargetPath < b.TargetPath;
                      return a.Message < b.Message;
                  });
        report.Diagnostics.erase(
            std::unique(report.Diagnostics.begin(), report.Diagnostics.end()),
            report.Diagnostics.end());

        report.ErrorCount = 0;
        report.WarningCount = 0;
        for (const auto& d : report.Diagnostics) {
            if (d.Severity == CookGraphDiagnosticSeverity::Error) {
                report.ErrorCount++;
            } else {
                report.WarningCount++;
            }
        }

        const bool failed = report.ErrorCount > 0 || (options.WarningsAsErrors && report.WarningCount > 0);
        report.ExitCode = failed ? LintExitCode::LintFailed : LintExitCode::Pass;
        return report;
    }

    AssetLintReport AssetLinter::LintProject(const std::filesystem::path& projectPath,
                                             const AssetLintOptions& options,
                                             CookSnapshot* outSnapshot,
                                             CookGraph* outGraph) {
        try {
            AssetLintReport earlyReport;
            earlyReport.SchemaVersion = 1;
            earlyReport.ProjectPath = PathToUtf8(projectPath);
            earlyReport.ProfileName = options.ProfileName;
            earlyReport.WarningsAsErrors = options.WarningsAsErrors;

            std::error_code ec;
            if (projectPath.empty() || !std::filesystem::is_regular_file(projectPath, ec)) {
                earlyReport.Diagnostics.push_back(CookGraphDiagnostic{
                    CookGraphDiagnosticSeverity::Error,
                    "LINT_MISSING_PROJECT",
                    PathToUtf8(projectPath),
                    "Project",
                    PathToUtf8(projectPath),
                    "Project file does not exist: " + PathToUtf8(projectPath),
                    {}
                });
                earlyReport.ErrorCount = 1;
                earlyReport.ExitCode = LintExitCode::CliOrProjectError;
                return earlyReport;
            }

            CookSnapshot snapshot;
            const bool captured = CookGraphBuilder::CaptureSnapshot(projectPath, snapshot, options.GraphOptions);
            if (!captured) {
                earlyReport.Diagnostics = snapshot.CaptureDiagnostics;
                earlyReport.ErrorCount = 0;
                earlyReport.WarningCount = 0;
                bool isProjectLoadFailure = false;
                for (const auto& d : earlyReport.Diagnostics) {
                    if (d.Severity == CookGraphDiagnosticSeverity::Error) {
                        earlyReport.ErrorCount++;
                        if (d.Code == "LINT_INVALID_PROJECT") {
                            isProjectLoadFailure = true;
                        }
                    } else {
                        earlyReport.WarningCount++;
                    }
                }
                earlyReport.ExitCode = isProjectLoadFailure
                    ? LintExitCode::CliOrProjectError
                    : LintExitCode::LintFailed;
                if (outSnapshot) *outSnapshot = std::move(snapshot);
                if (outGraph) {
                    outGraph->Diagnostics = earlyReport.Diagnostics;
                }
                return earlyReport;
            }

            CookGraph graph;
            CookGraphBuilder::BuildGraph(snapshot, graph, options.GraphOptions);
            AssetLintReport report = LintSnapshot(snapshot, graph, options);

            if (outSnapshot) *outSnapshot = std::move(snapshot);
            if (outGraph) *outGraph = std::move(graph);
            return report;
        } catch (const std::exception& ex) {
            AssetLintReport ioReport;
            ioReport.SchemaVersion = 1;
            ioReport.ProjectPath = PathToUtf8(projectPath);
            ioReport.ProfileName = options.ProfileName;
            ioReport.WarningsAsErrors = options.WarningsAsErrors;
            ioReport.Diagnostics.push_back(CookGraphDiagnostic{
                CookGraphDiagnosticSeverity::Error,
                "LINT_INTERNAL_IO_ERROR",
                PathToUtf8(projectPath),
                "AssetLinter",
                "",
                std::string("Internal or I/O failure during asset lint: ") + ex.what(),
                {}
            });
            ioReport.ErrorCount = 1;
            ioReport.ExitCode = LintExitCode::InternalIOError;
            return ioReport;
        }
    }

    bool AssetLinter::RunExportPreflight(const std::filesystem::path& projectPath,
                                         const AssetLintOptions& options,
                                         std::string& outError,
                                         AssetLintReport* outReport) {
        AssetLintReport report = LintProject(projectPath, options);
        if (outReport) {
            *outReport = report;
        }
        if (report.Passed()) {
            outError.clear();
            return true;
        }

        std::ostringstream err;
        err << "Asset lint preflight failed [" << (report.ProfileName.empty() ? "Default" : report.ProfileName)
            << "] (" << report.ErrorCount << " errors, " << report.WarningCount << " warnings)";
        const size_t limit = (std::min)(report.Diagnostics.size(), size_t{ 3 });
        for (size_t i = 0; i < limit; ++i) {
            const auto& d = report.Diagnostics[i];
            err << "\n - [" << d.Code << "] " << d.SourcePath << ": " << d.Message;
            if (!d.ProvenanceChain.empty()) {
                err << " (via ";
                for (size_t j = 0; j < d.ProvenanceChain.size(); ++j) {
                    if (j > 0) err << " -> ";
                    err << d.ProvenanceChain[j];
                }
                err << ")";
            }
        }
        if (report.Diagnostics.size() > limit) {
            err << "\n - ... (" << (report.Diagnostics.size() - limit) << " more diagnostics)";
        }
        outError = err.str();
        return false;
    }

} // namespace Axle
