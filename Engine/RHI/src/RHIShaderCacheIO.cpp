#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderCache.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <unknwn.h>
#include <combaseapi.h>
#include <wrl/client.h>
#endif

#ifdef GetProfileString
#undef GetProfileString
#endif
#ifdef FindResource
#undef FindResource
#endif
#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif

#include <dxcapi.h>
#include <d3d12shader.h>

#include <fstream>
#include <functional>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <span>

#include "RHIShaderInternal.hpp"

namespace Kite::RHI {
    namespace {
        void CollectIncludeHashesRecursive(
            std::string_view sourceText,
            const std::string& currentSourcePath,
            const std::vector<std::string>& includeDirs,
            std::unordered_set<std::string>& visited,
            SHA256Hasher& hasher)
        {
            std::istringstream stream{std::string(sourceText)};
            std::string line;
            while (std::getline(stream, line)) {
                const size_t start = line.find_first_not_of(" \t\r");
                if (start == std::string::npos || line.compare(start, 8, "#include") != 0) {
                    continue;
                }
                const size_t quoteStart = line.find_first_of("\"<", start + 8);
                if (quoteStart == std::string::npos) {
                    continue;
                }
                const char closeQuote = (line[quoteStart] == '\"') ? '\"' : '>';
                const size_t quoteEnd = line.find_first_of(closeQuote, quoteStart + 1);
                if (quoteEnd == std::string::npos) {
                    continue;
                }

                std::string req = line.substr(quoteStart + 1, quoteEnd - quoteStart - 1);
                std::replace(req.begin(), req.end(), '\\', '/');
                while (req.size() >= 2 && req[0] == '.' && req[1] == '/') {
                    req.erase(0, 2);
                }
                if (req.empty()) {
                    continue;
                }

                const std::string baseName = std::filesystem::path(req).filename().generic_string();
                std::vector<std::filesystem::path> candidates;
                if (!currentSourcePath.empty()) {
                    const auto srcParent = PathFromUtf8(currentSourcePath).parent_path();
                    if (!srcParent.empty()) {
                        candidates.push_back(srcParent / PathFromUtf8(req));
                        if (!baseName.empty()) {
                            candidates.push_back(srcParent / PathFromUtf8(baseName));
                        }
                    }
                }
                for (const auto& dir : includeDirs) {
                    const auto dirPath = PathFromUtf8(dir);
                    candidates.push_back(dirPath / PathFromUtf8(req));
                    if (!baseName.empty()) {
                        candidates.push_back(dirPath / PathFromUtf8(baseName));
                    }
                }
                if (!FileSystem::IsStrictPackageMode()) {
                    for (const auto& dir : RHIShaderLibrary::Get().GetIncludeDirectories()) {
                        const auto dirPath = PathFromUtf8(dir);
                        candidates.push_back(dirPath / PathFromUtf8(req));
                        if (!baseName.empty()) {
                            candidates.push_back(dirPath / PathFromUtf8(baseName));
                        }
                    }
                }
                candidates.push_back(PathFromUtf8(req));
                if (req.rfind("shaders/", 0) != 0) {
                    candidates.push_back(PathFromUtf8("shaders/" + req));
                }
                if (!baseName.empty()) {
                    candidates.push_back(PathFromUtf8("shaders/" + baseName));
                }

                for (const auto& candidate : candidates) {
                    if (candidate.empty()) {
                        continue;
                    }
                    std::filesystem::path resolvedTarget;
                    std::string incText;
                    if (candidate.is_absolute() && !FileSystem::IsStrictPackageMode()) {
                        const auto st = FileSystem::StatFile(candidate);
                        if (st.Exists && st.IsRegularFile) {
                            resolvedTarget = candidate.lexically_normal();
                            incText = FileSystem::ReadTextFile(candidate);
                        }
                    }
                    if (resolvedTarget.empty()) {
                        if (FileSystem::Exists(candidate)) {
                            resolvedTarget = candidate.lexically_normal();
                            incText = FileSystem::ReadTextFile(candidate);
                        } else {
                            const auto vfsResolved = FileSystem::ResolveAssetPath(candidate);
                            if (!vfsResolved.empty() && FileSystem::Exists(vfsResolved)) {
                                resolvedTarget = vfsResolved.lexically_normal();
                                incText = FileSystem::ReadTextFile(vfsResolved);
                            }
                        }
                    }
                    if (resolvedTarget.empty()) {
                        continue;
                    }

                    const std::string visitKey = req + "|" + NormalizeShaderTextLineEndings(incText);
                    if (!visited.insert(visitKey).second) {
                        break;
                    }

                    const std::string normalizedInc = NormalizeShaderTextLineEndings(incText);
                    const SHA256Digest incDigest = SHA256Hasher::ComputeString(normalizedInc);
                    hasher.UpdateLengthFramed(req);
                    hasher.Update(incDigest.Bytes.data(), incDigest.Bytes.size());

                    CollectIncludeHashesRecursive(normalizedInc,
                                                  PathToUtf8(resolvedTarget),
                                                  includeDirs,
                                                  visited,
                                                  hasher);
                    break;
                }
            }
        }
    } // namespace

    SHA256Digest RHIShaderCompiler::ComputeIncludesHash(const RHIShaderCompileDesc& desc) const {
        SHA256Hasher hasher;
        std::unordered_set<std::string> visited;
        CollectIncludeHashesRecursive(desc.Source, desc.SourcePath, desc.IncludeDirs, visited, hasher);
        return hasher.Finalize();
    }

    SHA256Digest RHIShaderCompiler::ComputeContentKey(const RHIShaderCompileDesc& desc) const {
        const std::string normalizedSource = NormalizeShaderTextLineEndings(desc.Source);
        const SHA256Digest includesHash = ComputeIncludesHash(desc);

        std::vector<RHIShaderMacro> sortedMacros = desc.Macros;
        std::sort(sortedMacros.begin(), sortedMacros.end(), [](const RHIShaderMacro& a, const RHIShaderMacro& b) {
            if (a.Name != b.Name) {
                return a.Name < b.Name;
            }
            return a.Definition < b.Definition;
        });

        SHA256Hasher hasher;
        hasher.UpdateLengthFramed("AXSHDR_V1");
        hasher.UpdateLengthFramed(normalizedSource);
        hasher.UpdateLengthFramed(desc.EntryPoint);
        hasher.UpdateU32(static_cast<uint32_t>(desc.Stage));
        hasher.UpdateU32(static_cast<uint32_t>(desc.Format));
        hasher.UpdateLengthFramed(desc.ShaderModel);
        hasher.UpdateLengthFramed(desc.HLSLVersion);
        hasher.UpdateU32(desc.Optimization ? 1u : 0u);
        hasher.UpdateU32(desc.GenerateDebugInfo ? 1u : 0u);
        hasher.UpdateU32(desc.EnableVulkanDXLayout ? 1u : 0u);
        hasher.UpdateLengthFramed(desc.VulkanTargetEnv);
        hasher.UpdateU32(static_cast<uint32_t>(sortedMacros.size()));
        for (const auto& macro : sortedMacros) {
            hasher.UpdateLengthFramed(macro.Name);
            hasher.UpdateLengthFramed(macro.Definition);
        }
        hasher.Update(includesHash.Bytes.data(), includesHash.Bytes.size());
        return hasher.Finalize();
    }

    std::string RHIShaderCompiler::GetPrewarmedVirtualPath(const RHIShaderCompileDesc& desc) const {
        std::string dir;
        {
            std::scoped_lock lock(m_Mutex);
            dir = m_PrewarmDirectory;
        }
        dir = NormalizePrewarmDirString(std::move(dir));
        const std::string hex = ComputeContentKey(desc).ToHex();
        return dir.empty() ? (hex + ".kiteshader") : (dir + "/" + hex + ".kiteshader");
    }

    bool RHIShaderCompiler::TryLoadPrewarmedWithKey(const RHIShaderCompileDesc& desc,
                                                    const SHA256Digest& contentKey,
                                                    const std::string& prewarmDir,
                                                    RHIShaderCompileResult& outResult) const {
        if (desc.Source.empty()) {
            return false;
        }

        const std::string normDir = NormalizePrewarmDirString(prewarmDir);
        const std::string hex = contentKey.ToHex();
        const std::string virtPath = normDir.empty() ? (hex + ".kiteshader") : (normDir + "/" + hex + ".kiteshader");

        std::vector<uint8_t> cookedBytes;
        if (!ReadBinaryFileAny(PathFromUtf8(virtPath), cookedBytes) || cookedBytes.empty()) {
            return false;
        }

        CookedShaderMetadata meta;
        RHIShaderBytecode bytecode;
        RHIShaderReflection reflection;
        std::string error;
        if (!CookedShaderCodec::Deserialize(cookedBytes, meta, bytecode, reflection, &error)) {
            KITE_CORE_WARN("RHIShaderCompiler: Corrupt prewarmed shader '{}': {}", virtPath, error);
            return false;
        }

        if (meta.ContentKey != contentKey ||
            meta.Format != desc.Format ||
            meta.Stage != desc.Stage ||
            meta.EntryPoint != desc.EntryPoint) {
            KITE_CORE_WARN("RHIShaderCompiler: Metadata/key mismatch in prewarmed shader '{}'", virtPath);
            return false;
        }

        outResult = RHIShaderCompileResult{};
        outResult.Success = true;
        outResult.IsCacheHit = true;
        outResult.CachedPath = PathFromUtf8(virtPath);
        if (bytecode.SourceName.empty()) {
            const std::string& srcRef = !desc.SourcePath.empty() ? desc.SourcePath : meta.SourcePath;
            bytecode.SourceName = std::filesystem::path(srcRef).filename().generic_string();
        }
        outResult.Bytecode = std::move(bytecode);
        outResult.Reflection = std::move(reflection);

        m_PrewarmHitCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    bool RHIShaderCompiler::TryLoadPrewarmed(const RHIShaderCompileDesc& desc, RHIShaderCompileResult& outResult) const {
        if (desc.Source.empty()) {
            return false;
        }
        std::string prewarmDir;
        {
            std::scoped_lock lock(m_Mutex);
            prewarmDir = m_PrewarmDirectory;
        }
        const SHA256Digest contentKey = ComputeContentKey(desc);
        return TryLoadPrewarmedWithKey(desc, contentKey, prewarmDir, outResult);
    }

    bool RHIShaderCompiler::TryLoadDiskCacheWithKey(const RHIShaderCompileDesc& desc,
                                                    const SHA256Digest& contentKey,
                                                    const std::filesystem::path& diskCacheDir,
                                                    RHIShaderCompileResult& outResult) const {
        if (desc.Source.empty() || diskCacheDir.empty()) {
            return false;
        }

        const std::filesystem::path cachePath = diskCacheDir / (contentKey.ToHex() + ".kiteshader");
        std::vector<uint8_t> cookedBytes;
        if (!ReadRawLocalDiskFile(cachePath, cookedBytes)) {
            return false;
        }

        CookedShaderMetadata meta;
        RHIShaderBytecode bytecode;
        RHIShaderReflection reflection;
        std::string error;
        if (!CookedShaderCodec::Deserialize(cookedBytes, meta, bytecode, reflection, &error)) {
            KITE_CORE_WARN("RHIShaderCompiler: Ignoring corrupt disk cache shader '{}': {}", PathToUtf8(cachePath), error);
            return false;
        }

        if (meta.ContentKey != contentKey ||
            meta.Format != desc.Format ||
            meta.Stage != desc.Stage ||
            meta.EntryPoint != desc.EntryPoint) {
            KITE_CORE_WARN("RHIShaderCompiler: Metadata/key mismatch in disk cache shader '{}'", PathToUtf8(cachePath));
            return false;
        }

        outResult = RHIShaderCompileResult{};
        outResult.Success = true;
        outResult.IsCacheHit = true;
        outResult.CachedPath = cachePath;
        if (bytecode.SourceName.empty()) {
            const std::string& srcRef = !desc.SourcePath.empty() ? desc.SourcePath : meta.SourcePath;
            bytecode.SourceName = std::filesystem::path(srcRef).filename().generic_string();
        }
        outResult.Bytecode = std::move(bytecode);
        outResult.Reflection = std::move(reflection);

        m_DiskCacheHitCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    void RHIShaderCompiler::SaveDiskCacheWithKey(const RHIShaderCompileDesc& desc,
                                                 const SHA256Digest& contentKey,
                                                 const std::filesystem::path& diskCacheDir,
                                                 const RHIShaderBytecode& bytecode,
                                                 const RHIShaderReflection& reflection) const {
        if (diskCacheDir.empty() || !bytecode.IsValid()) {
            return;
        }

        CookedShaderMetadata meta;
        meta.Format = desc.Format;
        meta.Stage = desc.Stage;
        meta.Optimization = desc.Optimization;
        meta.GenerateDebugInfo = desc.GenerateDebugInfo;
        meta.EnableVulkanDXLayout = desc.EnableVulkanDXLayout;
        meta.BytecodeSize = static_cast<uint32_t>(bytecode.Data.size());
        meta.ContentKey = contentKey;
        meta.EntryPoint = desc.EntryPoint;
        meta.ShaderModel = desc.ShaderModel;
        meta.HLSLVersion = desc.HLSLVersion;
        meta.VulkanTargetEnv = desc.VulkanTargetEnv;
        meta.SourcePath = desc.SourcePath;

        std::vector<uint8_t> cookedBytes;
        std::string serErr;
        if (!CookedShaderCodec::Serialize(meta, bytecode.Data, reflection, cookedBytes, &serErr)) {
            KITE_CORE_WARN("RHIShaderCompiler: Failed to serialize disk cache shader: {}", serErr);
            return;
        }

        const std::filesystem::path cachePath = diskCacheDir / (contentKey.ToHex() + ".kiteshader");
        WriteRawLocalDiskFileAtomically(cachePath, cookedBytes);
    }

    static uint32_t FNV1aHash(const std::string& str, uint32_t seed = 2166136261u) {
        uint32_t hash = seed;
        for (char c : str) {
            hash ^= static_cast<uint8_t>(c);
            hash *= 16777619u;
        }
        return hash;
    }

    std::filesystem::path RHIShaderCompiler::ComputeCachePath(
        const std::filesystem::path& sourcePath,
        const RHIShaderCompileDesc& desc,
        const std::filesystem::path& cacheDir) const
    {
        std::scoped_lock lock(m_Mutex);
        std::filesystem::path targetDir = cacheDir.empty() ? m_DefaultCacheDirectory : cacheDir;
        std::string ext = (desc.Format == RHIShaderFormat::SPIRV) ? ".spv" : ".dxil";
        std::string formatTag = (desc.Format == RHIShaderFormat::SPIRV) ? "spv" : "dxil";

        // Build deterministic configuration hash
        uint32_t hash = 2166136261u;
        hash = FNV1aHash(desc.EntryPoint, hash);
        hash = FNV1aHash(GetProfileTarget(desc.Stage, desc.ShaderModel), hash);
        hash = FNV1aHash(desc.ShaderModel, hash);
        hash = FNV1aHash(desc.HLSLVersion, hash);
        hash = FNV1aHash(desc.Optimization ? "O3" : "O0", hash);
        hash = FNV1aHash(desc.EnableVulkanDXLayout ? "dxlayout" : "stdlayout", hash);
        hash = FNV1aHash(desc.VulkanTargetEnv, hash);

        // Sort macros for deterministic hash
        auto sortedMacros = desc.Macros;
        std::sort(sortedMacros.begin(), sortedMacros.end(), [](const RHIShaderMacro& a, const RHIShaderMacro& b) {
            return a.Name < b.Name;
        });
        for (const auto& macro : sortedMacros) {
            hash = FNV1aHash(macro.Name + "=" + macro.Definition + ";", hash);
        }

        std::stringstream ss;
        ss << std::hex << std::setfill('0') << std::setw(8) << hash;
        std::string hashStr = ss.str();

        std::string stem = PathToUtf8(sourcePath.stem());
        std::string stageTag = StageToString(desc.Stage);
        std::string filename = stem + "_" + desc.EntryPoint + "_" + stageTag + "_" + formatTag + "_" + hashStr + ext;

        return targetDir / PathFromUtf8(filename);
    }

    static void ExtractDependenciesInternal(
        const std::filesystem::path& filepath,
        const std::vector<std::string>& includeDirs,
        std::unordered_set<std::string>& visited,
        std::vector<std::filesystem::path>& result)
    {
        std::string canonicalKey = PathToUtf8(filepath.lexically_normal());
        if (visited.count(canonicalKey)) return;
        visited.insert(canonicalKey);

        if (!FileSystem::Exists(filepath)) return;

        const std::string text = FileSystem::ReadTextFile(filepath);
        if (text.empty()) return;
        std::istringstream file(text);

        std::vector<std::filesystem::path> searchDirs;
        if (filepath.has_parent_path()) {
            searchDirs.push_back(filepath.parent_path());
        }
        for (const auto& inc : includeDirs) {
            searchDirs.push_back(PathFromUtf8(inc));
        }
        if (!FileSystem::IsStrictPackageMode()) {
            searchDirs.push_back("ThirdParty/NRI/Include");
            searchDirs.push_back("../ThirdParty/NRI/Include");
            searchDirs.push_back("../../ThirdParty/NRI/Include");
            searchDirs.push_back("../../../ThirdParty/NRI/Include");
            searchDirs.push_back("../../../../ThirdParty/NRI/Include");
        }

        std::string line;
        while (std::getline(file, line)) {
            size_t start = line.find_first_not_of(" \t");
            if (start == std::string::npos) continue;

            if (line.compare(start, 8, "#include") == 0) {
                size_t quoteStart = line.find_first_of("\"<", start + 8);
                if (quoteStart == std::string::npos) continue;
                char closeQuote = (line[quoteStart] == '\"') ? '\"' : '>';
                size_t quoteEnd = line.find_first_of(closeQuote, quoteStart + 1);
                if (quoteEnd == std::string::npos) continue;

                std::string incName = line.substr(quoteStart + 1, quoteEnd - quoteStart - 1);
                for (const auto& searchDir : searchDirs) {
                    std::filesystem::path candidate = searchDir / PathFromUtf8(incName);
                    if (FileSystem::Exists(candidate)) {
                        std::filesystem::path normCandidate = candidate.lexically_normal();
                        result.push_back(normCandidate);
                        ExtractDependenciesInternal(normCandidate, includeDirs, visited, result);
                        break;
                    }
                }
            }
        }
    }

    std::vector<std::filesystem::path> RHIShaderCompiler::ExtractIncludeDependencies(
        const std::filesystem::path& filepath,
        const std::vector<std::string>& includeDirs)
    {
        std::vector<std::filesystem::path> dependencies;
        std::unordered_set<std::string> visited;
        ExtractDependenciesInternal(filepath, includeDirs, visited, dependencies);
        return dependencies;
    }

    RHIShaderCompileResult RHIShaderCompiler::LoadOrCompileFromFile(
        const std::filesystem::path& filepath,
        const RHIShaderCompileDesc& desc,
        const std::filesystem::path& cacheDir,
        bool forceRecompile)
    {
        std::scoped_lock lock(m_Mutex);
        RHIShaderCompileResult result;

        std::string sourceText;
        const bool hasSource = ReadShaderTextAny(filepath, sourceText);
        if (!forceRecompile && hasSource) {
            RHIShaderCompileDesc fullDesc = desc;
            fullDesc.Source = sourceText;
            fullDesc.SourcePath = PathToUtf8(filepath);
            if (TryLoadPrewarmed(fullDesc, result)) {
                return result;
            }
        }

        if (!hasSource) {
            result.ErrorMessage = "Shader source file does not exist: " + PathToUtf8(filepath);
            return result;
        }

        std::filesystem::path cachePath = ComputeCachePath(filepath, desc, cacheDir);
        result.CachedPath = cachePath;

        bool needsCompile = forceRecompile;

        if (!needsCompile && !FileSystem::IsStrictPackageMode() && std::filesystem::exists(cachePath)) {
            std::error_code ec;
            auto cacheTime = std::filesystem::last_write_time(cachePath, ec);
            auto sourceTime = std::filesystem::last_write_time(filepath, ec);

            if (!ec && sourceTime <= cacheTime) {
                // Validate all include dependencies
                auto deps = ExtractIncludeDependencies(filepath, desc.IncludeDirs);
                bool depStale = false;
                for (const auto& dep : deps) {
                    if (std::filesystem::exists(dep)) {
                        auto depTime = std::filesystem::last_write_time(dep, ec);
                        if (!ec && depTime > cacheTime) {
                            depStale = true;
                            KITE_CORE_INFO("RHIShaderCompiler: Dependency '{0}' is newer than cache for '{1}'. Triggering recompile.",
                                PathToUtf8(dep.filename()), PathToUtf8(filepath.filename()));
                            break;
                        }
                    }
                }

                if (!depStale) {
                    // CACHE HIT!
                    auto cachedBytecode = RHIShaderBytecode::LoadFromFile(cachePath, desc.Format, desc.Stage, desc.EntryPoint);
                    if (cachedBytecode.IsValid()) {
                        result.Success = true;
                        result.Bytecode = std::move(cachedBytecode);
                        result.IsCacheHit = true;

                        // Populate reflection metadata
                        if (desc.Format == RHIShaderFormat::SPIRV) {
                            RHIShaderCompileDesc reflDesc = desc;
                            reflDesc.Source = sourceText;
                            reflDesc.SourcePath = PathToUtf8(filepath);
                            result.Reflection = ReflectFromSource(reflDesc);
                            ReconcileSPIRVDescriptorBindings(result.Bytecode, result.Reflection);
                        } else {
                            result.Reflection = Reflect(result.Bytecode);
                        }

                        KITE_CORE_INFO("RHIShaderCompiler: Cache hit for {0} shader '{1}' ({2} bytes) from '{3}'",
                            StageToString(desc.Stage), desc.EntryPoint, result.Bytecode.GetSize(), PathToUtf8(cachePath));
                        return result;
                    }
                }
            }
        }

        // Cache Miss, Stale, or Forced Recompile
        KITE_CORE_INFO("RHIShaderCompiler: Cache miss for {0} shader '{1}'. Compiling from source '{2}'...",
            StageToString(desc.Stage), desc.EntryPoint, PathToUtf8(filepath));

        result = CompileFromFile(filepath, desc);
        result.CachedPath = cachePath;
        result.IsCacheHit = false;

        if (result.Success) {
            if (result.Bytecode.SaveToFile(cachePath)) {
                KITE_CORE_INFO("RHIShaderCompiler: Successfully cached bytecode to '{0}'", PathToUtf8(cachePath));
            } else {
                KITE_CORE_WARN("RHIShaderCompiler: Failed to write bytecode cache to '{0}'", PathToUtf8(cachePath));
            }
        }

        return result;
    }

    RHIShaderCompileResult RHIShaderCompiler::LoadOrCompileForActiveBackend(
        const std::filesystem::path& filepath,
        const RHIShaderCompileDesc& desc,
        const std::filesystem::path& cacheDir,
        bool forceRecompile)
    {
        std::scoped_lock lock(m_Mutex);
        RHIShaderCompileDesc activeDesc = desc;
        auto backend = RHIDevice::Get().GetBackend();
        if (backend == RHIType::Vulkan) {
            activeDesc.Format = RHIShaderFormat::SPIRV;
        } else {
            activeDesc.Format = RHIShaderFormat::DXIL;
        }
        return LoadOrCompileFromFile(filepath, activeDesc, cacheDir, forceRecompile);
    }

    bool RHIShaderCompiler::InvalidateCache(
        const std::filesystem::path& sourcePath,
        const RHIShaderCompileDesc& desc,
        const std::filesystem::path& cacheDir)
    {
        std::scoped_lock lock(m_Mutex);
        std::filesystem::path cachePath = ComputeCachePath(sourcePath, desc, cacheDir);
        if (std::filesystem::exists(cachePath)) {
            std::error_code ec;
            return std::filesystem::remove(cachePath, ec);
        }
        return false;
    }

    size_t RHIShaderCompiler::ClearCache(const std::filesystem::path& cacheDir) {
        std::scoped_lock lock(m_Mutex);
        std::filesystem::path targetDir = cacheDir.empty() ? m_DefaultCacheDirectory : cacheDir;
        if (!std::filesystem::exists(targetDir)) return 0;

        size_t count = 0;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(targetDir, ec)) {
            if (entry.is_regular_file()) {
                std::string ext = PathToUtf8(entry.path().extension());
                if (ext == ".dxil" || ext == ".spv" || ext == ".bin") {
                    if (std::filesystem::remove(entry.path(), ec)) {
                        count++;
                    }
                }
            }
        }
        return count;
    }

} // namespace Kite::RHI
