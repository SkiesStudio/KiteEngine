#include <Kite/AnimationImporter.hpp>

#include <Kite/AssetDSL.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <Kite/SkeletalMeshImporter.hpp>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace Kite {
namespace {

    using namespace AssetImportCommon;

    bool IsSupportedAnimationSourceExt(const std::string& ext) {
        return ext == ".fbx" || ext == ".gltf" || ext == ".glb";
    }

    int ScoreAnimationCandidate(const std::filesystem::path& p, const std::string& selectorLower) {
        const std::string ext = NormalizedExt(p);
        const std::string relLower = ToLowerAscii(PathToUtf8(p));
        int score = 0;
        if (!selectorLower.empty() && relLower.find(selectorLower) != std::string::npos) score += 1000;
        if (ext == ".fbx") score += 35;
        else if (ext == ".glb") score += 30;
        else if (ext == ".gltf") score += 25;
        std::error_code ec;
        const auto fsize = std::filesystem::file_size(p, ec);
        if (!ec) score += static_cast<int>((std::min<uintmax_t>)(fsize / (1024u * 1024u), 50u));
        return score;
    }

    bool DiscoverAnimationSource(const std::filesystem::path& sourcePath,
                                 const std::string& selector,
                                 std::vector<std::filesystem::path>& outCandidates,
                                 std::filesystem::path& outSelected,
                                 std::string& outError) {
        outCandidates.clear();
        std::error_code ec;
        if (std::filesystem::is_regular_file(sourcePath, ec)) {
            const std::string ext = NormalizedExt(sourcePath);
            if (!IsSupportedAnimationSourceExt(ext)) {
                outError = "Unsupported animation source extension (expected .fbx/.gltf/.glb): " + ext;
                return false;
            }
            outSelected = std::filesystem::weakly_canonical(sourcePath, ec);
            if (ec || outSelected.empty()) outSelected = sourcePath;
            outCandidates.push_back(outSelected);
            return true;
        }

        if (!std::filesystem::is_directory(sourcePath, ec)) {
            outError = "Animation source path does not exist: " + PathToUtf8(sourcePath);
            return false;
        }

        const std::string selectorLower = ToLowerAscii(selector);
        for (std::filesystem::recursive_directory_iterator it(sourcePath, std::filesystem::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec || !it->is_regular_file(ec)) continue;
            if (IsSupportedAnimationSourceExt(NormalizedExt(it->path()))) {
                outCandidates.push_back(it->path());
            }
        }
        if (outCandidates.empty()) {
            outError = "No .fbx/.gltf/.glb animation sources found under: " + PathToUtf8(sourcePath);
            return false;
        }

        std::sort(outCandidates.begin(), outCandidates.end(), [&](const auto& a, const auto& b) {
            const int sa = ScoreAnimationCandidate(a, selectorLower);
            const int sb = ScoreAnimationCandidate(b, selectorLower);
            if (sa != sb) return sa > sb;
            return PathToUtf8(a) < PathToUtf8(b);
        });

        if (!selectorLower.empty() && ToLowerAscii(PathToUtf8(outCandidates.front())).find(selectorLower) == std::string::npos) {
            outError = "No animation source matching '" + selector + "' found under: " + PathToUtf8(sourcePath);
            return false;
        }

        outSelected = std::filesystem::weakly_canonical(outCandidates.front(), ec);
        if (ec || outSelected.empty()) outSelected = outCandidates.front();
        return true;
    }

    std::string ToVfsSafe(const std::filesystem::path& p) {
        if (p.empty()) return {};
        std::string vfs;
        FileSystem::MakeAssetReference(p, vfs);
        return vfs;
    }

} // namespace

    AnimationImportResult AnimationImporter::Import(const AnimationImportRequest& rawRequest) {
        AnimationImportResult result{};
        result.DryRun = rawRequest.DryRun;

        std::error_code ec;
        const std::filesystem::path callerCwd = std::filesystem::current_path(ec);
        AnimationImportRequest request = rawRequest;
        request.ProjectPath = AbsolutizeFromCallerCwd(request.ProjectPath, callerCwd);
        request.SourcePath = AbsolutizeFromCallerCwd(request.SourcePath, callerCwd);
        request.EnginePluginRoot = AbsolutizeFromCallerCwd(request.EnginePluginRoot, callerCwd);
        if (!request.TargetSkeletonPath.empty()) {
            if (request.TargetSkeletonPath.is_absolute()) {
                request.TargetSkeletonPath = AbsolutizeFromCallerCwd(request.TargetSkeletonPath, callerCwd);
            } else {
                const auto cwdCandidate = (callerCwd / request.TargetSkeletonPath).lexically_normal();
                if (std::filesystem::exists(cwdCandidate, ec)) request.TargetSkeletonPath = cwdCandidate;
            }
        }

        if (request.SourcePath.empty()) {
            result.ErrorMessage = "Missing required SourcePath (.fbx/.gltf/.glb or folder)";
            return result;
        }

        ResolvedProjectContext projCtx{};
        if (!ResolveProjectContext(request.ProjectPath, projCtx, result.ErrorMessage)) {
            return result;
        }
        result.ProjectPath = projCtx.ProjectPath;
        result.AssetDirectory = projCtx.AssetDirectory;

        std::optional<ScopedAssetDirectoryGuard> assetDirGuard;
        assetDirGuard.emplace(projCtx.AssetDirectory, projCtx.ProjectRoot);

        if (!DiscoverAnimationSource(request.SourcePath, request.Selector, result.CandidateSources, result.SelectedSource, result.ErrorMessage)) {
            return result;
        }

        const SkeletalSourceProbe probe = SkeletalMeshImporter::ProbeSource(result.SelectedSource);
        if (!probe.Valid) {
            result.ErrorMessage = probe.Diagnostic.empty()
                ? ("Failed probing animation source: " + PathToUtf8(result.SelectedSource))
                : probe.Diagnostic;
            return result;
        }
        result.BoneCount = probe.BoneCount;
        result.SubmeshCount = probe.SubmeshCount;
        result.ClipCount = probe.ClipCount;

        AnimationImportMode resolvedMode = request.Mode;
        if (resolvedMode == AnimationImportMode::Auto) {
            resolvedMode = probe.HasSkinnedMesh ? AnimationImportMode::Character : AnimationImportMode::Motion;
        }
        if (resolvedMode == AnimationImportMode::Character && !probe.HasSkinnedMesh) {
            result.ErrorMessage = "Source has no skinned mesh for Character mode (use --mode motion): " + PathToUtf8(result.SelectedSource);
            return result;
        }
        if (resolvedMode == AnimationImportMode::Motion && !probe.HasClips && !probe.HasSkeleton) {
            result.ErrorMessage = "Source has neither skeleton nor animation clips: " + PathToUtf8(result.SelectedSource);
            return result;
        }

        result.ResolvedMode = (resolvedMode == AnimationImportMode::Character) ? "character" : "motion";
        result.ResolvedName = SanitizeIdentifier(
            request.AssetName.empty() ? PathToUtf8(result.SelectedSource.stem()) : request.AssetName);

        std::filesystem::path resolvedSkeletonTarget;
        if (!request.TargetSkeletonPath.empty()) {
            resolvedSkeletonTarget = ResolveRelativeInsideRoot(projCtx.AssetDirectory, request.TargetSkeletonPath, result.ErrorMessage);
            if (!result.ErrorMessage.empty()) return result;
            if (!std::filesystem::is_regular_file(resolvedSkeletonTarget, ec) ||
                AssetDSL::PeekAssetKindFromFile(resolvedSkeletonTarget) != AssetKind::Skeleton) {
                result.ErrorMessage = "TargetSkeletonPath is not a valid Skeleton .kiteasset: " + PathToUtf8(resolvedSkeletonTarget);
                return result;
            }
        }

        const std::filesystem::path defaultSubdir = (resolvedMode == AnimationImportMode::Character)
            ? (std::filesystem::path("characters") / result.ResolvedName)
            : (std::filesystem::path("animations") / result.ResolvedName);
        const std::filesystem::path outRel = request.OutputRelativeDir.empty() ? defaultSubdir : request.OutputRelativeDir;
        result.OutputDirectory = ResolveRelativeInsideRoot(projCtx.AssetDirectory, outRel, result.ErrorMessage);
        if (!result.ErrorMessage.empty()) return result;

        if (request.DryRun) {
            result.AttachedToExistingSkeleton = !resolvedSkeletonTarget.empty();
            result.Success = true;
            return result;
        }

        std::filesystem::create_directories(result.OutputDirectory, ec);
        std::string importDiag;

        if (resolvedMode == AnimationImportMode::Character) {
            CharacterImportOptions opts{};
            opts.BaseName = result.ResolvedName;
            opts.ImportClips = request.ImportClips;
            opts.CreateStarterController = request.CreateStarterController;
            opts.GenerateLODs = request.GenerateLODs;

            CharacterImportResult charRes{};
            if (!SkeletalMeshImporter::ImportCharacterToAssets(result.SelectedSource, result.OutputDirectory, opts, charRes, &importDiag)) {
                result.ErrorMessage = importDiag.empty() ? "SkeletalMeshImporter::ImportCharacterToAssets failed" : importDiag;
                return result;
            }
            result.SkeletonPath = charRes.SkeletonPath;
            result.SkeletonVfs = ToVfsSafe(charRes.SkeletonPath);
            result.GeometryPath = charRes.GeometryPath;
            result.MeshPath = charRes.MeshPath;
            result.MeshVfs = ToVfsSafe(charRes.MeshPath);
            result.ControllerPath = charRes.ControllerPath;
            result.ControllerVfs = ToVfsSafe(charRes.ControllerPath);
            result.ClipPaths = std::move(charRes.ClipPaths);
            for (const auto& cp : result.ClipPaths) result.ClipVfs.push_back(ToVfsSafe(cp));
            result.BoneCount = charRes.BoneCount;
            result.SubmeshCount = charRes.SubmeshCount;
            result.ClipCount = charRes.ClipCount;
        } else {
            MotionImportOptions opts{};
            opts.BaseName = result.ResolvedName;
            opts.TargetSkeletonPath = resolvedSkeletonTarget;

            MotionImportResult motRes{};
            if (!SkeletalMeshImporter::ImportMotionToAssets(result.SelectedSource, result.OutputDirectory, opts, motRes, &importDiag)) {
                result.ErrorMessage = importDiag.empty() ? "SkeletalMeshImporter::ImportMotionToAssets failed" : importDiag;
                return result;
            }
            result.SkeletonPath = motRes.SkeletonPath;
            result.SkeletonVfs = ToVfsSafe(motRes.SkeletonPath);
            result.ClipPaths = std::move(motRes.ClipPaths);
            for (const auto& cp : result.ClipPaths) result.ClipVfs.push_back(ToVfsSafe(cp));
            result.BoneCount = motRes.BoneCount;
            result.ClipCount = motRes.ClipCount;
            result.AttachedToExistingSkeleton = motRes.AttachedToExistingSkeleton;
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

    std::string AnimationImportResult::FormatText() const {
        std::ostringstream oss;
        if (!Success) {
            oss << "KiteCooker import-animation FAIL: " << ErrorMessage << "\n";
            return oss.str();
        }
        oss << "KiteCooker import-animation " << (DryRun ? "DRY-RUN PASS" : "PASS")
            << " [" << ResolvedName << "]\n"
            << "  Project:   " << PathToUtf8(ProjectPath) << "\n"
            << "  AssetDir:  " << PathToUtf8(AssetDirectory) << "\n"
            << "  Source:    " << PathToUtf8(SelectedSource) << "\n"
            << "  Mode:      " << ResolvedMode
            << " (bones=" << BoneCount << ", submeshes=" << SubmeshCount << ", clips=" << ClipCount << ")\n"
            << "  OutputDir: " << PathToUtf8(OutputDirectory) << "\n";
        if (!SkeletonVfs.empty()) oss << "  Skeleton:  " << SkeletonVfs << "\n";
        if (!MeshVfs.empty()) oss << "  Mesh:      " << MeshVfs << "\n";
        if (!ControllerVfs.empty()) oss << "  Control:   " << ControllerVfs << "\n";
        for (const auto& c : ClipVfs) oss << "    - Clip: " << c << "\n";
        if (LintExecuted) {
            oss << "  Lint:      " << (LintPassed ? "PASS" : "FAIL")
                << " (" << LintErrorCount << " errors, " << LintWarningCount << " warnings)\n";
            for (const auto& d : LintReport.Diagnostics) {
                oss << "    [" << (d.Severity == CookGraphDiagnosticSeverity::Error ? "ERROR" : "WARN") << "] "
                    << d.Code << " " << d.TargetPath << ": " << d.Message << "\n";
            }
        }
        return oss.str();
    }

    std::string AnimationImportResult::FormatJsonV1() const {
        std::ostringstream out;
        out << "{\"schemaVersion\":1"
            << ",\"importer\":\"animation\""
            << ",\"status\":\"" << (Success ? "pass" : "fail") << "\""
            << ",\"dryRun\":" << (DryRun ? "true" : "false")
            << ",\"error\":\"" << EscapeJsonString(ErrorMessage) << "\""
            << ",\"projectPath\":\"" << EscapeJsonString(PathToUtf8(ProjectPath)) << "\""
            << ",\"assetDirectory\":\"" << EscapeJsonString(PathToUtf8(AssetDirectory)) << "\""
            << ",\"resolvedName\":\"" << EscapeJsonString(ResolvedName) << "\""
            << ",\"resolvedMode\":\"" << EscapeJsonString(ResolvedMode) << "\""
            << ",\"selectedSource\":\"" << EscapeJsonString(PathToUtf8(SelectedSource)) << "\""
            << ",\"outputDirectory\":\"" << EscapeJsonString(PathToUtf8(OutputDirectory)) << "\""
            << ",\"skeletonVfs\":\"" << EscapeJsonString(SkeletonVfs) << "\""
            << ",\"meshVfs\":\"" << EscapeJsonString(MeshVfs) << "\""
            << ",\"controllerVfs\":\"" << EscapeJsonString(ControllerVfs) << "\""
            << ",\"boneCount\":" << BoneCount
            << ",\"submeshCount\":" << SubmeshCount
            << ",\"clipCount\":" << ClipCount
            << ",\"attachedToExistingSkeleton\":" << (AttachedToExistingSkeleton ? "true" : "false")
            << ",\"clipVfs\":[";
        for (size_t i = 0; i < ClipVfs.size(); ++i) {
            if (i > 0) out << ",";
            out << "\"" << EscapeJsonString(ClipVfs[i]) << "\"";
        }
        out << "]"
            << ",\"lintExecuted\":" << (LintExecuted ? "true" : "false")
            << ",\"lintPassed\":" << (LintPassed ? "true" : "false")
            << ",\"lintErrorCount\":" << LintErrorCount
            << ",\"lintWarningCount\":" << LintWarningCount
            << "}";
        return out.str();
    }

} // namespace Kite
