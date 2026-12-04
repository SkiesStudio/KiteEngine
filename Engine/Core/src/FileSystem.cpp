#include <Kite/Path.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/UUID.hpp>
#include <algorithm>
#include <string_view>
#include <Kite/Package.hpp>
#include <Kite/Log.hpp>
#include <fstream>
#include <sstream>
#include <atomic>
#include <chrono>
#include <mutex>
#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Kite {

    static std::filesystem::path s_AssetDirectory;
    static std::unique_ptr<Package> s_MountedPackage = nullptr;
    static std::atomic<bool> s_StrictPackageMode{false};
    static uint64_t s_SourceGeneration = 1;
    static std::atomic<uint64_t> s_ContentRevision{1};
    static std::mutex s_PathRevisionMutex;
    static std::unordered_map<std::string, uint64_t> s_PathRevisions;

    static std::string NormalizeTrackedPathKey(const std::filesystem::path& filepath) {
        std::error_code ec;
        auto abs = std::filesystem::absolute(filepath, ec);
        if (ec) return PathToUtf8(filepath.lexically_normal());
        return PathToUtf8(abs.lexically_normal());
    }

    uint64_t FileSystem::GetSourceGeneration() { return s_SourceGeneration; }
    uint64_t FileSystem::GetContentRevision() { return s_ContentRevision.load(std::memory_order_acquire); }
    uint64_t FileSystem::GetPathWriteRevision(const std::filesystem::path& filepath) {
        if (filepath.empty()) return 0;
        const std::string key = NormalizeTrackedPathKey(filepath);
        std::lock_guard<std::mutex> lock(s_PathRevisionMutex);
        const auto it = s_PathRevisions.find(key);
        return it != s_PathRevisions.end() ? it->second : 0;
    }

    static std::string PackageKey(const std::filesystem::path& path) {
        auto relative = path;
        if (path.is_absolute()) {
            std::error_code error;
            auto root = std::filesystem::weakly_canonical(FileSystem::GetAssetDirectory(), error);
            if (error) return {};
            // Resolve the same existing ancestors on both sides. Windows short
            // names and junction aliases must also work for virtual descendants
            // that have no loose file on disk in a packaged game.
            const auto normalized = std::filesystem::weakly_canonical(path, error);
            if (error) return {};
            relative = normalized.lexically_relative(root);
            if (relative.empty() || relative.is_absolute() || *relative.begin() == "..") return {};
        }
        return Package::NormalizePath(PathToUtf8(relative));
    }

    bool FileSystem::MountPackage(const std::filesystem::path& packagePath) {
        auto pkg = std::make_unique<Package>();
        if (pkg->Open(packagePath)) {
            s_MountedPackage = std::move(pkg);
            ++s_SourceGeneration;
            s_ContentRevision.fetch_add(1, std::memory_order_release);
            return true;
        }
        return false;
    }

    void FileSystem::UnmountPackage() {
        if (s_MountedPackage) {
            s_MountedPackage->Close();
            s_MountedPackage.reset();
            ++s_SourceGeneration;
            s_ContentRevision.fetch_add(1, std::memory_order_release);
        }
        s_StrictPackageMode.store(false, std::memory_order_release);
    }

    bool FileSystem::HasMountedPackage() {
        return s_MountedPackage != nullptr && s_MountedPackage->IsOpen();
    }

    const Package* FileSystem::GetMountedPackage() {
        return s_MountedPackage.get();
    }

    void FileSystem::SetStrictPackageMode(bool strict) {
        const bool prev = s_StrictPackageMode.exchange(strict, std::memory_order_acq_rel);
        if (prev != strict) {
            ++s_SourceGeneration;
            s_ContentRevision.fetch_add(1, std::memory_order_release);
        }
    }

    bool FileSystem::IsStrictPackageMode() {
        return s_StrictPackageMode.load(std::memory_order_acquire);
    }

    void FileSystem::SetAssetDirectory(const std::filesystem::path& path) {
        if (s_AssetDirectory != path) {
            ++s_SourceGeneration;
            s_ContentRevision.fetch_add(1, std::memory_order_release);
        }
        s_AssetDirectory = path;
    }

    const std::filesystem::path& FileSystem::GetAssetDirectory() {
        // An explicit project root remains authoritative even before its directory exists.
        // Never discover another project's sample assets by walking the engine checkout.
        if (s_AssetDirectory.empty()) s_AssetDirectory = std::filesystem::absolute("assets");
        return s_AssetDirectory;
    }

    std::filesystem::path FileSystem::ResolveAssetPath(const std::filesystem::path& relativePath) {
        // 0. If package is mounted and contains this virtual path, return it directly
        if (s_MountedPackage && s_MountedPackage->IsOpen()) {
            std::string norm = PackageKey(relativePath);
            if (!norm.empty() && s_MountedPackage->HasEntry(norm)) {
                return relativePath;
            }
        }
        if (IsStrictPackageMode()) {
            return {};
        }

        // If already an absolute path and exists, return directly
        if (relativePath.is_absolute() && std::filesystem::exists(relativePath)) {
            return relativePath;
        }

        // 1. Try against active asset directory
        auto resolved = GetAssetDirectory() / relativePath;
        if (std::filesystem::exists(resolved)) {
            return resolved;
        }

        std::string relStr = PathToUtf8(relativePath);
        if (relStr.rfind("assets/", 0) == 0) {
            auto subCandidate = GetAssetDirectory() / PathFromUtf8(relStr.substr(7));
            if (std::filesystem::exists(subCandidate)) {
                return subCandidate;
            }
        }

        // 2. Try against Engine Resources (Engine/Resources or Resources in binary dir)
        static const std::vector<std::filesystem::path> s_ResourceRoots = {
            "Engine/Resources",
            "../../Engine/Resources",
            "../../../Engine/Resources",
            "../../../../Engine/Resources",
            "../Engine/Resources",
            "Resources",
            "../../Resources"
        };

        for (const auto& root : s_ResourceRoots) {
            auto candidate = root / relativePath;
            if (std::filesystem::exists(candidate)) {
                return std::filesystem::canonical(candidate);
            }

            // Also check Shaders/ subfolder if relativePath begins with shaders/
            std::string relStr = PathToUtf8(relativePath);
            if (relStr.rfind("shaders/", 0) == 0) {
                auto candidateShaders = root / "Shaders" / relStr.substr(8);
                if (std::filesystem::exists(candidateShaders)) {
                    return std::filesystem::canonical(candidateShaders);
                }
            }
        }

        // Fallback checks
        if (std::filesystem::exists(relativePath)) {
            return relativePath;
        }

        return resolved;
    }

    std::string FileSystem::ReadTextFile(const std::filesystem::path& filepath) {
        // 1. Check mounted VFS package first
        if (s_MountedPackage && s_MountedPackage->IsOpen()) {
            std::string norm = PackageKey(filepath);
            if (!norm.empty() && s_MountedPackage->HasEntry(norm)) {
                return s_MountedPackage->ReadEntryAsText(norm);
            }
        }
        if (IsStrictPackageMode()) {
            KITE_CORE_WARN("FileSystem (strict package mode): Asset missing from package: {0}", PathToUtf8(filepath));
            return "";
        }

        // 2. Physical disk read
        std::ifstream file(filepath);
        if (!file.is_open()) {
            auto resolved = ResolveAssetPath(filepath);
            if (resolved != filepath && std::filesystem::exists(resolved)) {
                std::ifstream resFile(resolved);
                if (resFile.is_open()) {
                    std::stringstream buffer;
                    buffer << resFile.rdbuf();
                    return buffer.str();
                }
            }
            KITE_CORE_WARN("FileSystem: Unable to open file for reading: {0}", PathToUtf8(filepath));
            return "";
        }

        std::stringstream buffer;
        buffer << file.rdbuf();
        return buffer.str();
    }

    std::vector<uint8_t> FileSystem::ReadBinaryFile(const std::filesystem::path& filepath) {
        // 1. Check mounted VFS package first
        if (s_MountedPackage && s_MountedPackage->IsOpen()) {
            std::string norm = PackageKey(filepath);
            if (!norm.empty() && s_MountedPackage->HasEntry(norm)) {
                return s_MountedPackage->ReadEntry(norm);
            }
        }
        if (IsStrictPackageMode()) {
            KITE_CORE_WARN("FileSystem (strict package mode): Binary asset missing from package: {0}", PathToUtf8(filepath));
            return {};
        }

        // 2. Physical disk read
        std::ifstream file(filepath, std::ios::binary | std::ios::ate);
        if (!file.is_open()) {
            auto resolved = ResolveAssetPath(filepath);
            if (resolved != filepath && std::filesystem::exists(resolved)) {
                std::ifstream resFile(resolved, std::ios::binary | std::ios::ate);
                if (resFile.is_open()) {
                    std::streamsize size = resFile.tellg();
                    resFile.seekg(0, std::ios::beg);
                    std::vector<uint8_t> buffer(static_cast<size_t>(size));
                    if (resFile.read(reinterpret_cast<char*>(buffer.data()), size)) {
                        return buffer;
                    }
                }
            }
            KITE_CORE_WARN("FileSystem: Unable to open binary file for reading: {0}", PathToUtf8(filepath));
            return {};
        }

        std::streamsize size = file.tellg();
        file.seekg(0, std::ios::beg);

        std::vector<uint8_t> buffer(static_cast<size_t>(size));
        if (!file.read(reinterpret_cast<char*>(buffer.data()), size)) {
            KITE_CORE_WARN("FileSystem: Failed reading binary content from: {0}", PathToUtf8(filepath));
            return {};
        }

        return buffer;
    }

    bool FileSystem::ReadFileRange(const std::filesystem::path& filepath,
                                   uint64_t offset,
                                   uint64_t byteCount,
                                   std::vector<uint8_t>& outBytes,
                                   std::string* outError) {
        outBytes.clear();
        if (outError) outError->clear();

        if (filepath.empty()) {
            if (outError) *outError = "Filepath cannot be empty";
            return false;
        }

        // 1. Check mounted VFS package first (store-only O(1) range read)
        if (s_MountedPackage && s_MountedPackage->IsOpen()) {
            const std::string norm = PackageKey(filepath);
            if (!norm.empty()) {
                if (const PackageEntry* entry = s_MountedPackage->GetEntry(norm)) {
                    return s_MountedPackage->TryReadEntryRange(*entry, offset, byteCount, outBytes, outError);
                }
            }
        }
        if (IsStrictPackageMode()) {
            if (outError) {
                *outError = "Binary asset missing from mounted package (strict package mode): " + PathToUtf8(filepath);
            }
            return false;
        }

        // 2. Physical disk O(1) random-access read (thread-safe per-call OS handle + OVERLAPPED / pread)
        std::filesystem::path diskPath = filepath;
        std::error_code existEc;
        if (!std::filesystem::exists(diskPath, existEc) || existEc) {
            const std::filesystem::path resolved = ResolveAssetPath(filepath);
            if (!resolved.empty() && std::filesystem::exists(resolved, existEc) && !existEc) {
                diskPath = resolved;
            }
        }

#ifdef _WIN32
        HANDLE handle = CreateFileW(
            diskPath.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS | FILE_FLAG_OVERLAPPED,
            nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            if (outError) {
                *outError = "Failed opening file for range read '" + PathToUtf8(diskPath) +
                            "' (Win32 error " + std::to_string(GetLastError()) + ")";
            }
            return false;
        }

        auto closeGuard = [&]() {
            if (handle != INVALID_HANDLE_VALUE) {
                CloseHandle(handle);
                handle = INVALID_HANDLE_VALUE;
            }
        };

        LARGE_INTEGER fileSizeLi{};
        if (!GetFileSizeEx(handle, &fileSizeLi) || fileSizeLi.QuadPart < 0) {
            closeGuard();
            if (outError) *outError = "Failed querying file size for '" + PathToUtf8(diskPath) + "'";
            return false;
        }
        const uint64_t fileSize = static_cast<uint64_t>(fileSizeLi.QuadPart);
        if (offset > fileSize || byteCount > fileSize - offset) {
            closeGuard();
            if (outError) {
                *outError = "Requested range [" + std::to_string(offset) + ", +" + std::to_string(byteCount) +
                            ") exceeds file size " + std::to_string(fileSize) + " for '" + PathToUtf8(diskPath) + "'";
            }
            return false;
        }

        if (byteCount == 0ull) {
            closeGuard();
            return true;
        }

        struct ThreadRangeReadEvent {
            HANDLE Event = nullptr;
            ThreadRangeReadEvent() : Event(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
            ~ThreadRangeReadEvent() {
                if (Event) CloseHandle(Event);
            }
        };
        thread_local ThreadRangeReadEvent t_Event;
        if (!t_Event.Event) {
            closeGuard();
            if (outError) *outError = "Failed creating thread-local OVERLAPPED event";
            return false;
        }

        outBytes.resize(static_cast<size_t>(byteCount));
        uint8_t* dstPtr = outBytes.data();
        uint64_t remaining = byteCount;
        uint64_t pos = offset;
        constexpr uint64_t kMaxChunkBytes = 32ULL * 1024ULL * 1024ULL;
        while (remaining > 0ull) {
            const DWORD chunk = static_cast<DWORD>((std::min)(remaining, kMaxChunkBytes));
            OVERLAPPED ov{};
            ov.Offset = static_cast<DWORD>(pos & 0xFFFFFFFFULL);
            ov.OffsetHigh = static_cast<DWORD>((pos >> 32) & 0xFFFFFFFFULL);
            ov.hEvent = t_Event.Event;
            ResetEvent(ov.hEvent);

            DWORD bytesRead = 0;
            const BOOL ok = ReadFile(handle, dstPtr, chunk, &bytesRead, &ov);
            if (!ok) {
                const DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    if (!GetOverlappedResult(handle, &ov, &bytesRead, TRUE)) {
                        closeGuard();
                        outBytes.clear();
                        if (outError) *outError = "Overlapped ReadFile failed for '" + PathToUtf8(diskPath) + "'";
                        return false;
                    }
                } else {
                    closeGuard();
                    outBytes.clear();
                    if (outError) *outError = "ReadFile failed for '" + PathToUtf8(diskPath) + "'";
                    return false;
                }
            }
            if (bytesRead == 0) {
                closeGuard();
                outBytes.clear();
                if (outError) *outError = "Unexpected EOF reading range from '" + PathToUtf8(diskPath) + "'";
                return false;
            }
            dstPtr += bytesRead;
            pos += bytesRead;
            remaining -= bytesRead;
        }
        closeGuard();
        return true;
#else
        const int fd = open(diskPath.c_str(), O_RDONLY);
        if (fd < 0) {
            if (outError) *outError = "Failed opening file for range read '" + PathToUtf8(diskPath) + "'";
            return false;
        }
        struct stat st{};
        if (fstat(fd, &st) != 0 || st.st_size < 0) {
            close(fd);
            if (outError) *outError = "Failed stating file '" + PathToUtf8(diskPath) + "'";
            return false;
        }
        const uint64_t fileSize = static_cast<uint64_t>(st.st_size);
        if (offset > fileSize || byteCount > fileSize - offset) {
            close(fd);
            if (outError) {
                *outError = "Requested range exceeds file size for '" + PathToUtf8(diskPath) + "'";
            }
            return false;
        }
        if (byteCount == 0ull) {
            close(fd);
            return true;
        }
        outBytes.resize(static_cast<size_t>(byteCount));
        uint8_t* dstPtr = outBytes.data();
        uint64_t remaining = byteCount;
        uint64_t pos = offset;
        while (remaining > 0ull) {
            const size_t chunk = static_cast<size_t>((std::min<uint64_t>)(remaining, 32ULL * 1024ULL * 1024ULL));
            const ssize_t n = pread(fd, dstPtr, chunk, static_cast<off_t>(pos));
            if (n < 0) {
                if (errno == EINTR) continue;
                close(fd);
                outBytes.clear();
                if (outError) *outError = "pread failed on '" + PathToUtf8(diskPath) + "'";
                return false;
            }
            if (n == 0) {
                close(fd);
                outBytes.clear();
                if (outError) *outError = "Unexpected EOF in pread on '" + PathToUtf8(diskPath) + "'";
                return false;
            }
            dstPtr += n;
            pos += static_cast<uint64_t>(n);
            remaining -= static_cast<uint64_t>(n);
        }
        close(fd);
        return true;
#endif
    }

    bool FileSystem::WriteTextFile(const std::filesystem::path& filepath, const std::string& content) {
        return WriteTextFileAtomically(filepath, content);
    }

    bool FileSystem::WriteTextFileAtomically(const std::filesystem::path& filepath, const std::string& text, std::string* outError) {
        return WriteBinaryFileAtomically(filepath, text.data(), text.size(), outError);
    }

    bool FileSystem::WriteBinaryFileAtomically(const std::filesystem::path& filepath, const void* data, size_t size, std::string* outError) {
        if (outError) outError->clear();
        if (size != 0 && data == nullptr) {
            if (outError) *outError = "Nonempty write requires a non-null data buffer";
            return false;
        }
        if (filepath.empty()) {
            if (outError) *outError = "Filepath cannot be empty";
            return false;
        }

        std::filesystem::path target = filepath;
        if (target.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(target.parent_path(), ec);
            if (ec) {
                if (outError) *outError = "Cannot create directory: " + ec.message();
                return false;
            }
        }

        static std::atomic<uint64_t> s_Counter{0};
        auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        std::filesystem::path tempPath = target;
        tempPath += ".tmp." + std::to_string(now) + "." + std::to_string(s_Counter++);

        {
            std::ofstream out(tempPath, std::ios::binary);
            if (!out.is_open()) {
                if (outError) *outError = "Failed to open temporary file for write: " + PathToUtf8(tempPath);
                return false;
            }
            if (size > 0 && data != nullptr) {
                out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
            }
            out.flush();
            if (!out.good()) {
                out.close();
                std::error_code ec;
                std::filesystem::remove(tempPath, ec);
                if (outError) *outError = "Failed to write complete data to temporary file";
                return false;
            }
            out.close();
            if (out.fail()) {
                std::error_code cleanup;
                std::filesystem::remove(tempPath, cleanup);
                if (outError) *outError = "Failed to close temporary file after writing";
                return false;
            }
        }

#ifdef _WIN32
        if (!MoveFileExW(tempPath.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const auto failure = GetLastError();
            std::error_code ec;
            std::filesystem::remove(tempPath, ec);
            if (outError) *outError = "Failed to atomically replace target file: Windows error " + std::to_string(failure);
            return false;
        }
#else
        std::error_code ec;
        std::filesystem::rename(tempPath, target, ec);
        if (ec) {
            const auto failure = ec.message();
            std::filesystem::remove(tempPath, ec);
            if (outError) *outError = "Failed to atomically replace target file: " + failure;
            return false;
        }
#endif

        s_ContentRevision.fetch_add(1, std::memory_order_release);
        {
            const std::string trackedKey = NormalizeTrackedPathKey(target);
            std::lock_guard<std::mutex> lock(s_PathRevisionMutex);
            auto& rev = s_PathRevisions[trackedKey];
            ++rev;
        }
        return true;
    }

    bool FileSystem::MakeAssetReference(const std::filesystem::path& path, std::string& reference) {
        reference.clear();
        if (path.empty()) return true;
        std::error_code error;
        auto relative = path;
        if (path.is_absolute()) {
            if (s_AssetDirectory.empty()) return false;
            relative = std::filesystem::relative(path, s_AssetDirectory, error);
        }
        relative = relative.lexically_normal();
        if (error || relative.empty() || relative.is_absolute() || *relative.begin() == "..") return false;
        reference = PathToUtf8(relative);
        return true;
    }

    bool FileSystem::ReadFileIdentity(const std::filesystem::path& path, uint64_t& id, std::string* error) {
        id = 0;
        std::string first;
        const std::string pkgKey = PackageKey(path);
        if (HasMountedPackage() && !pkgKey.empty() && s_MountedPackage->HasEntry(pkgKey)) {
            std::istringstream input(ReadTextFile(path));
            std::getline(input, first);
        } else if (IsStrictPackageMode()) {
            if (error) *error = "Asset not found in mounted package (strict package mode): " + PathToUtf8(path);
            return false;
        } else {
            std::ifstream input(path, std::ios::binary);
            std::getline(input, first);
        }
        if (ParseFileIdentity(first, id, error)) return true;
        if (error) *error += ": " + PathToUtf8(path);
        return false;
    }

    bool FileSystem::ParseFileIdentity(std::string_view text, uint64_t& id, std::string* error) {
        id = 0;
        if (error) error->clear();
        std::string first(text.substr(0, text.find('\n')));
        if (!first.empty() && first.back() == '\r') first.pop_back();
        constexpr std::string_view prefix = "# KiteFileIdentity: ";
        if (first.rfind(prefix, 0) != 0) {
            if (error) *error = "Asset has no embedded identity";
            return false;
        }
        std::istringstream values(first.substr(prefix.size()));
        std::string version, value, extra;
        if (!(values >> version >> value) || version != "1" || (values >> extra) || value.empty() ||
            !std::all_of(value.begin(), value.end(), [](unsigned char c) { return c >= '0' && c <= '9'; })) {
            if (error) *error = "Malformed or unsupported asset identity";
            return false;
        }
        try { id = std::stoull(value); } catch (...) { id = 0; }
        if (id == 0) {
            if (error) *error = "Invalid asset UUID";
            return false;
        }
        return true;
    }

    bool FileSystem::WriteIdentifiedTextFile(const std::filesystem::path& path, const std::string& text,
                                              std::string* error, uint64_t requestedID) {
        if (error) error->clear();
        constexpr std::string_view prefix = "# KiteFileIdentity:";
        auto decode = [&](const std::string& line, uint64_t& id) {
            return ParseFileIdentity(line, id, nullptr);
        };
        std::string body = text;
        uint64_t incoming = 0, existing = 0;
        if (body.rfind(prefix, 0) == 0) {
            auto end = body.find('\n');
            if (end == std::string::npos || !decode(body.substr(0,end), incoming)) {
                if(error)*error="Invalid or unsupported incoming document identity";
                return false;
            }
            body.erase(0,end+1);
        }
        if (body.empty()) { if(error)*error="Identified document body is empty"; return false; }
        if (std::filesystem::is_regular_file(path)) {
            std::ifstream old(path,std::ios::binary);
            std::string first;
            if (!old || !std::getline(old,first)) { if(error)*error="Cannot read existing document before saving"; return false; }
            if (first.rfind(prefix,0) == 0 && !decode(first,existing)) {
                if(error)*error="Existing document identity is malformed; recovery is required"; return false;
            }
        }
        if (existing && ((requestedID && requestedID != existing) ||
                         (!requestedID && incoming && incoming != existing))) {
            if(error)*error="Save cannot replace an existing document's identity";
            return false;
        }
        uint64_t id = requestedID ? requestedID : existing ? existing : incoming;
        if (!id) id = static_cast<uint64_t>(UUID());
        if (!id) { if(error)*error="Cannot allocate document UUID"; return false; }
        return WriteTextFileAtomically(path, "# KiteFileIdentity: 1 " + std::to_string(id) + "\n" + body, error);
    }


    bool FileSystem::Exists(const std::filesystem::path& filepath) {
        if (s_MountedPackage && s_MountedPackage->IsOpen()) {
            std::string norm = PackageKey(filepath);
            if (!norm.empty() && s_MountedPackage->HasEntry(norm)) {
                return true;
            }
        }
        if (IsStrictPackageMode()) {
            return false;
        }
        return std::filesystem::exists(filepath);
    }

    FileSystem::FileStatResult FileSystem::StatFile(const std::filesystem::path& filepath) {
        FileStatResult result{};
        if (filepath.empty()) return result;

        if (s_MountedPackage && s_MountedPackage->IsOpen()) {
            const std::string norm = PackageKey(filepath);
            if (!norm.empty()) {
                if (const auto* entry = s_MountedPackage->GetEntry(norm)) {
                    result.Exists = true;
                    result.IsRegularFile = true;
                    result.Size = entry->Size;
                    result.LastWriteTicks = static_cast<int64_t>(entry->Checksum);
                    return result;
                }
            }
        }
        if (IsStrictPackageMode()) {
            return result;
        }

#ifdef _WIN32
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (GetFileAttributesExW(filepath.c_str(), GetFileExInfoStandard, &data)) {
            result.Exists = true;
            result.IsRegularFile = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
            result.Size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | static_cast<uint64_t>(data.nFileSizeLow);
            result.LastWriteTicks = (static_cast<int64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
                                    static_cast<int64_t>(data.ftLastWriteTime.dwLowDateTime);
        }
#else
        std::error_code ec;
        const auto status = std::filesystem::status(filepath, ec);
        if (!ec && std::filesystem::exists(status)) {
            result.Exists = true;
            result.IsRegularFile = std::filesystem::is_regular_file(status);
            if (result.IsRegularFile) {
                const auto sz = std::filesystem::file_size(filepath, ec);
                if (!ec) result.Size = static_cast<uint64_t>(sz);
                const auto mtime = std::filesystem::last_write_time(filepath, ec);
                if (!ec) result.LastWriteTicks = static_cast<int64_t>(mtime.time_since_epoch().count());
            }
        }
#endif
        if (result.Exists) {
            result.WriteRevision = GetPathWriteRevision(filepath);
        }
        return result;
    }

}
