#pragma once
#include <Kite/Export.hpp>
#include <string>
#include <string_view>
#include <filesystem>
#include <vector>
#include <cstdint>

namespace Kite {

    class Package;

    class FileSystem {
    public:
        // VFS Package Management
        KITE_API static bool MountPackage(const std::filesystem::path& packagePath);
        KITE_API static void UnmountPackage();
        KITE_API static bool HasMountedPackage();
        KITE_API static const Package* GetMountedPackage();
        KITE_API static void SetStrictPackageMode(bool strict);
        KITE_API static bool IsStrictPackageMode();

        // Configure or query asset directory root
        KITE_API static void SetAssetDirectory(const std::filesystem::path& path);
        KITE_API static const std::filesystem::path& GetAssetDirectory();
        KITE_API static uint64_t GetSourceGeneration();
        KITE_API static uint64_t GetContentRevision();
        KITE_API static uint64_t GetPathWriteRevision(const std::filesystem::path& filepath);

        struct FileStatResult {
            bool Exists = false;
            bool IsRegularFile = false;
            uint64_t Size = 0;
            int64_t LastWriteTicks = 0;
            uint64_t WriteRevision = 0;
        };
        KITE_API static FileStatResult StatFile(const std::filesystem::path& filepath);

        // Resolve a relative asset path (e.g. "shaders/Checkerboard.vert") to an existing filesystem path
        KITE_API static std::filesystem::path ResolveAssetPath(const std::filesystem::path& relativePath);

        // Read entire text file to string
        KITE_API static std::string ReadTextFile(const std::filesystem::path& filepath);

        // Read entire binary file into byte buffer
        KITE_API static std::vector<uint8_t> ReadBinaryFile(const std::filesystem::path& filepath);

        // O(1) random-access byte-range read from mounted store-only KTPK v2 entry or loose disk file (thread-safe).
        KITE_API static bool ReadFileRange(const std::filesystem::path& filepath,
                                           uint64_t offset,
                                           uint64_t byteCount,
                                           std::vector<uint8_t>& outBytes,
                                           std::string* outError = nullptr);

        // Write string content to text file (atomically replaces target, preserving prior file on failure)
        KITE_API static bool WriteTextFile(const std::filesystem::path& filepath, const std::string& content);

        // Atomic write operations (guarantees target preservation on failure)
        KITE_API static bool WriteTextFileAtomically(const std::filesystem::path& filepath, const std::string& text, std::string* outError = nullptr);
        KITE_API static bool WriteBinaryFileAtomically(const std::filesystem::path& filepath, const void* data, size_t size, std::string* outError = nullptr);

        KITE_API static bool MakeAssetReference(const std::filesystem::path& path, std::string& reference);

        // Optional versioned identity envelope for native text documents; no sidecars or registry.
        KITE_API static bool ReadFileIdentity(const std::filesystem::path& path, uint64_t& id, std::string* error = nullptr);
        KITE_API static bool ParseFileIdentity(std::string_view text, uint64_t& id, std::string* error = nullptr);
        KITE_API static bool WriteIdentifiedTextFile(const std::filesystem::path& path, const std::string& text,
                                           std::string* error = nullptr, uint64_t requestedID = 0);

        // Checks whether a path exists
        KITE_API static bool Exists(const std::filesystem::path& filepath);
    };

}
