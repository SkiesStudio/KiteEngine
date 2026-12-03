#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/Path.hpp>

#include <algorithm>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
    #ifndef NOMINMAX
    #define NOMINMAX
    #endif
    #include <windows.h>
#endif

namespace Kite::RHI {

    namespace {

        struct FileStamp {
            std::filesystem::path Path;
            std::filesystem::file_time_type WriteTime{};
            uintmax_t Size = 0;
        };

        struct TrackedShaderEntry {
            std::string NormalizedName;
            std::filesystem::path ResolvedPath;
            std::vector<FileStamp> DependencyStamps;
        };

        struct LibraryState {
            std::mutex Mutex;
            std::filesystem::path ExplicitRoot;
            std::unordered_map<std::string, TrackedShaderEntry> Tracked;
            std::unordered_map<uint64_t, RHIShaderLibrary::ReloadCallback> Callbacks;
            uint64_t NextCallbackHandle = 1;
        };

        LibraryState& GetLibraryState() {
            static LibraryState s_State;
            return s_State;
        }

        std::string NormalizeShaderName(std::string_view raw) {
            std::string name(raw);
            std::replace(name.begin(), name.end(), '\\', '/');
            while (name.size() >= 2 && name[0] == '.' && name[1] == '/') {
                name.erase(0, 2);
            }
            if (name.rfind("shaders/", 0) == 0) {
                name.erase(0, 8);
            } else if (name.rfind("Shaders/", 0) == 0) {
                name.erase(0, 8);
            }
            return name;
        }

        bool ReadRawDiskFile(const std::filesystem::path& path, std::string& outText) {
            outText.clear();
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec)) {
                return false;
            }
            std::ifstream in(path, std::ios::binary);
            if (!in.is_open()) {
                return false;
            }
            std::ostringstream ss;
            ss << in.rdbuf();
            outText = ss.str();
            return in.good() || in.eof();
        }

        std::filesystem::path GetExecutableDirectory() {
#ifdef _WIN32
            wchar_t buffer[MAX_PATH] = {};
            const DWORD len = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
            if (len > 0 && len < MAX_PATH) {
                return std::filesystem::path(buffer).parent_path();
            }
#endif
            return {};
        }

        std::vector<std::filesystem::path> DiscoverShaderDirectories(const std::filesystem::path& explicitRoot) {
            std::vector<std::filesystem::path> dirs;
            auto appendIfValidDir = [&dirs](const std::filesystem::path& candidate) {
                if (candidate.empty()) return;
                std::error_code ec;
                const std::filesystem::path abs = std::filesystem::weakly_canonical(candidate, ec);
                const std::filesystem::path chosen = ec ? candidate.lexically_normal() : abs;
                if (!std::filesystem::is_directory(chosen, ec)) return;
                if (std::find(dirs.begin(), dirs.end(), chosen) == dirs.end()) {
                    dirs.push_back(chosen);
                }
            };

            if (!explicitRoot.empty()) {
                appendIfValidDir(explicitRoot);
                return dirs;
            }

            if (FileSystem::IsStrictPackageMode()) {
                return dirs;
            }

            const std::filesystem::path exeDir = GetExecutableDirectory();
            if (!exeDir.empty()) {
                appendIfValidDir(exeDir / "Resources" / "Shaders");
                appendIfValidDir(exeDir / "Resources" / "shaders");
            }

            const std::filesystem::path cwdCandidates[] = {
                std::filesystem::path("Engine/Resources/Shaders"),
                std::filesystem::path("../Engine/Resources/Shaders"),
                std::filesystem::path("../../Engine/Resources/Shaders"),
                std::filesystem::path("../../../Engine/Resources/Shaders"),
                std::filesystem::path("Resources/Shaders"),
                std::filesystem::path("Resources/shaders")
            };
            for (const auto& candidate : cwdCandidates) {
                appendIfValidDir(candidate);
            }

            if (const auto& assetDir = FileSystem::GetAssetDirectory(); !assetDir.empty()) {
                appendIfValidDir(assetDir / "Shaders");
                appendIfValidDir(assetDir / "shaders");
            }

            return dirs;
        }

        bool TryCaptureStamp(const std::filesystem::path& path, FileStamp& outStamp) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec)) {
                return false;
            }
            const auto wt = std::filesystem::last_write_time(path, ec);
            if (ec) {
                return false;
            }
            const auto sz = std::filesystem::file_size(path, ec);
            if (ec) {
                return false;
            }
            outStamp.Path = path;
            outStamp.WriteTime = wt;
            outStamp.Size = sz;
            return true;
        }

        void CollectDiskIncludesRecursive(std::string_view sourceText,
                                          const std::filesystem::path& currentFile,
                                          const std::vector<std::filesystem::path>& searchDirs,
                                          std::unordered_set<std::string>& visitedPaths,
                                          std::vector<FileStamp>& outStamps) {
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
                const char closeQuote = (line[quoteStart] == '"') ? '"' : '>';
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
                if (!currentFile.empty()) {
                    const auto parent = currentFile.parent_path();
                    if (!parent.empty()) {
                        candidates.push_back(parent / PathFromUtf8(req));
                        if (!baseName.empty()) {
                            candidates.push_back(parent / PathFromUtf8(baseName));
                        }
                    }
                }
                for (const auto& dir : searchDirs) {
                    candidates.push_back(dir / PathFromUtf8(req));
                    if (!baseName.empty()) {
                        candidates.push_back(dir / PathFromUtf8(baseName));
                    }
                }

                for (const auto& candidate : candidates) {
                    std::error_code ec;
                    if (!std::filesystem::is_regular_file(candidate, ec)) {
                        continue;
                    }
                    const std::filesystem::path canonical = std::filesystem::weakly_canonical(candidate, ec);
                    const std::filesystem::path resolved = ec ? candidate.lexically_normal() : canonical;
                    const std::string key = PathToUtf8(resolved);
                    if (!visitedPaths.insert(key).second) {
                        break;
                    }
                    FileStamp stamp;
                    if (TryCaptureStamp(resolved, stamp)) {
                        outStamps.push_back(stamp);
                    }
                    std::string incText;
                    if (ReadRawDiskFile(resolved, incText)) {
                        CollectDiskIncludesRecursive(incText, resolved, searchDirs, visitedPaths, outStamps);
                    }
                    break;
                }
            }
        }

        TrackedShaderEntry BuildTrackedEntry(const std::string& normName,
                                               const std::filesystem::path& resolvedPath,
                                               std::string_view sourceText,
                                               const std::vector<std::filesystem::path>& searchDirs) {
            TrackedShaderEntry entry;
            entry.NormalizedName = normName;
            entry.ResolvedPath = resolvedPath;

            FileStamp rootStamp;
            if (TryCaptureStamp(resolvedPath, rootStamp)) {
                entry.DependencyStamps.push_back(rootStamp);
            }
            std::unordered_set<std::string> visitedPaths;
            visitedPaths.insert(PathToUtf8(resolvedPath));
            CollectDiskIncludesRecursive(sourceText, resolvedPath, searchDirs, visitedPaths, entry.DependencyStamps);
            return entry;
        }

    } // namespace

    RHIShaderLibrary& RHIShaderLibrary::Get() {
        static RHIShaderLibrary s_Instance;
        return s_Instance;
    }

    void RHIShaderLibrary::SetShaderRootDirectory(const std::filesystem::path& dir) {
        auto& state = GetLibraryState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        state.ExplicitRoot = dir;
    }

    std::filesystem::path RHIShaderLibrary::GetShaderRootDirectory() const {
        auto& state = GetLibraryState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        const auto dirs = DiscoverShaderDirectories(state.ExplicitRoot);
        return dirs.empty() ? std::filesystem::path{} : dirs.front();
    }

    std::filesystem::path RHIShaderLibrary::ResolveShaderPath(std::string_view shaderName) const {
        const std::string normName = NormalizeShaderName(shaderName);
        if (normName.empty()) {
            return {};
        }

        if (!FileSystem::IsStrictPackageMode()) {
            std::filesystem::path explicitRoot;
            {
                auto& state = GetLibraryState();
                std::lock_guard<std::mutex> lock(state.Mutex);
                explicitRoot = state.ExplicitRoot;
            }
            const auto dirs = DiscoverShaderDirectories(explicitRoot);
            for (const auto& dir : dirs) {
                const std::filesystem::path candidate = dir / PathFromUtf8(normName);
                std::error_code ec;
                if (std::filesystem::is_regular_file(candidate, ec)) {
                    const std::filesystem::path canonical = std::filesystem::weakly_canonical(candidate, ec);
                    return ec ? candidate.lexically_normal() : canonical;
                }
            }
        }

        const std::filesystem::path vfsPath = PathFromUtf8("shaders/" + normName);
        if (FileSystem::Exists(vfsPath)) {
            return vfsPath;
        }
        return {};
    }

    std::vector<std::string> RHIShaderLibrary::GetIncludeDirectories() const {
        if (FileSystem::IsStrictPackageMode()) {
            return { "shaders" };
        }
        auto& state = GetLibraryState();
        std::filesystem::path explicitRoot;
        {
            std::lock_guard<std::mutex> lock(state.Mutex);
            explicitRoot = state.ExplicitRoot;
        }
        const auto dirs = DiscoverShaderDirectories(explicitRoot);
        std::vector<std::string> result;
        result.reserve(dirs.size());
        for (const auto& dir : dirs) {
            result.push_back(PathToUtf8(dir));
        }
        return result;
    }

    bool RHIShaderLibrary::LoadShader(std::string_view shaderName,
                                      LoadedShaderSource& outSource,
                                      std::string* outError) {
        outSource = LoadedShaderSource{};
        const std::string normName = NormalizeShaderName(shaderName);
        if (normName.empty()) {
            if (outError) *outError = "RHIShaderLibrary: empty shader name";
            return false;
        }

        const std::string virtPath = "shaders/" + normName;

        auto& state = GetLibraryState();
        std::filesystem::path explicitRoot;
        {
            std::lock_guard<std::mutex> lock(state.Mutex);
            explicitRoot = state.ExplicitRoot;
        }

        if (!FileSystem::IsStrictPackageMode()) {
            const auto searchDirs = DiscoverShaderDirectories(explicitRoot);
            for (const auto& dir : searchDirs) {
                const std::filesystem::path candidate = dir / PathFromUtf8(normName);
                std::string text;
                if (!ReadRawDiskFile(candidate, text)) {
                    continue;
                }

                std::error_code ec;
                const std::filesystem::path canonical = std::filesystem::weakly_canonical(candidate, ec);
                const std::filesystem::path resolved = ec ? candidate.lexically_normal() : canonical;

                TrackedShaderEntry tracked = BuildTrackedEntry(normName, resolved, text, searchDirs);

                outSource.Source = std::move(text);
                outSource.VirtualPath = normName;
                outSource.ResolvedPath = resolved;
                outSource.FromPackage = false;
                for (const auto& d : searchDirs) {
                    outSource.IncludeDirs.push_back(PathToUtf8(d));
                }
                for (const auto& stamp : tracked.DependencyStamps) {
                    if (stamp.Path != resolved) {
                        outSource.TransitiveDependencies.push_back(stamp.Path);
                    }
                }

                {
                    std::lock_guard<std::mutex> lock(state.Mutex);
                    state.Tracked[normName] = std::move(tracked);
                }
                return true;
            }
        }

        const std::filesystem::path vfsPath = PathFromUtf8(virtPath);
        if (FileSystem::Exists(vfsPath)) {
            std::string text = FileSystem::ReadTextFile(vfsPath);
            if (!text.empty() || FileSystem::StatFile(vfsPath).Exists) {
                outSource.Source = std::move(text);
                outSource.VirtualPath = virtPath;
                outSource.ResolvedPath = vfsPath;
                outSource.IncludeDirs = { "shaders" };
                outSource.FromPackage = true;
                return true;
            }
        }

        if (outError) {
            *outError = "RHIShaderLibrary: failed to locate shader '" + normName + "'";
        }
        return false;
    }

    std::string RHIShaderLibrary::LoadShaderSource(std::string_view shaderName, std::string* outResolvedPath) {
        LoadedShaderSource loaded;
        std::string error;
        if (!LoadShader(shaderName, loaded, &error)) {
            KITE_CORE_ERROR("{}", error);
            if (outResolvedPath) outResolvedPath->clear();
            return {};
        }
        if (outResolvedPath) {
            *outResolvedPath = loaded.FromPackage ? loaded.VirtualPath : PathToUtf8(loaded.ResolvedPath);
        }
        return std::move(loaded.Source);
    }

    uint64_t RHIShaderLibrary::RegisterReloadCallback(ReloadCallback callback) {
        auto& state = GetLibraryState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        const uint64_t handle = state.NextCallbackHandle++;
        state.Callbacks.emplace(handle, std::move(callback));
        return handle;
    }

    void RHIShaderLibrary::UnregisterReloadCallback(uint64_t handle) {
        if (handle == 0) return;
        auto& state = GetLibraryState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        state.Callbacks.erase(handle);
    }

    std::vector<std::string> RHIShaderLibrary::ReloadModifiedShaders() {
        std::vector<std::string> modified;
        if (FileSystem::IsStrictPackageMode()) {
            return modified;
        }

        auto& state = GetLibraryState();
        std::vector<ReloadCallback> callbacks;
        {
            std::lock_guard<std::mutex> lock(state.Mutex);
            const auto searchDirs = DiscoverShaderDirectories(state.ExplicitRoot);
            for (auto& [name, entry] : state.Tracked) {
                bool changed = false;
                for (const auto& stamp : entry.DependencyStamps) {
                    FileStamp current;
                    if (!TryCaptureStamp(stamp.Path, current) ||
                        current.WriteTime != stamp.WriteTime ||
                        current.Size != stamp.Size) {
                        changed = true;
                        break;
                    }
                }
                if (changed) {
                    std::string reloadedText;
                    if (ReadRawDiskFile(entry.ResolvedPath, reloadedText)) {
                        entry = BuildTrackedEntry(name, entry.ResolvedPath, reloadedText, searchDirs);
                    }
                    modified.push_back(name);
                }
            }
            if (!modified.empty()) {
                callbacks.reserve(state.Callbacks.size());
                for (const auto& [_, cb] : state.Callbacks) {
                    if (cb) callbacks.push_back(cb);
                }
            }
        }

        if (!modified.empty()) {
            if (RHIDevice::Get().IsNativeReady()) {
                RHIDevice::Get().WaitIdle();
            }
            RHIPipelineCache::Get().InvalidateByShaders(modified);
            for (const auto& cb : callbacks) {
                cb(modified);
            }
        }
        return modified;
    }

    void RHIShaderLibrary::Clear() {
        auto& state = GetLibraryState();
        std::lock_guard<std::mutex> lock(state.Mutex);
        state.Tracked.clear();
    }

} // namespace Kite::RHI
