#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <filesystem>
#include <memory>
#include <cstdint>

namespace Kite {

    enum class PackageCompressionCodec : uint32_t {
        None = 0,
        LZ4_HC = 1
    };

    struct PackageLimits {
        static constexpr uint32_t kFormatVersion = 2;
        static constexpr uint32_t kMaxEntryCount = 1'000'000u;
        static constexpr uint64_t kMaxTOCBytes = 256ULL * 1024ULL * 1024ULL;
        static constexpr uint64_t kMaxEntryUncompressedBytes = 512ULL * 1024ULL * 1024ULL;
        static constexpr uint64_t kMaxCompressedEntryBytes = 512ULL * 1024ULL * 1024ULL;
        static constexpr uint32_t kMaxVirtualPathBytes = 4096u;
        static constexpr uint64_t kMinCompressionInputBytes = 64ULL;
    };

    #pragma pack(push, 1)
    struct PackageHeader {
        char Magic[4] = { 'K', 'T', 'P', 'K' }; // "KTPK"
        uint32_t Version = PackageLimits::kFormatVersion; // Format version 2
        uint32_t Flags = 0;                     // Bit flags (must be 0 in v2)
        uint32_t EntryCount = 0;                // Number of asset entries in TOC
        uint64_t TableOfContentsOffset = 0;     // 64-bit file offset where TOC starts
        uint64_t TableOfContentsSize = 0;       // 64-bit byte size of serialized TOC
        uint64_t DataOffset = 0;                // 64-bit file offset where data blocks start
        uint64_t TotalDataSize = 0;             // 64-bit total byte size of all stored data blocks
        uint32_t TOCCRC32 = 0;                  // CRC-32 of raw TOC byte block
        uint32_t Reserved = 0;                  // Must be 0
    };
    #pragma pack(pop)
    static_assert(sizeof(PackageHeader) == 56, "PackageHeader v2 must stay 56 bytes");

    struct PackageEntry {
        UUID AssetUUID = 0;                     // Persistent UUID (Kite::UUID)
        uint16_t Type = 0;                      // AssetType numeric id
        std::string VirtualPath;                // Canonical normalized relative virtual path
        uint64_t Offset = 0;                    // 64-bit absolute byte offset in package file
        uint64_t Size = 0;                      // 64-bit uncompressed byte size
        uint64_t CompressedSize = 0;            // 64-bit stored byte size in package
        uint32_t Compression = static_cast<uint32_t>(PackageCompressionCodec::None);
        uint32_t Checksum = 0;                  // Uncompressed IEEE 802.3 CRC-32 checksum
    };

    class Package {
    public:
        Package() = default;
        KITE_API ~Package();

        Package(const Package&) = delete;
        Package& operator=(const Package&) = delete;

        KITE_API bool Open(const std::filesystem::path& filepath, std::string* outError = nullptr);
        KITE_API void Close();
        bool IsOpen() const { return m_IsOpen; }

        KITE_API bool HasEntry(const std::string& virtualPath) const;
        KITE_API bool HasEntry(UUID uuid) const;

        KITE_API const PackageEntry* GetEntry(const std::string& virtualPath) const;
        KITE_API const PackageEntry* GetEntry(UUID uuid) const;

        KITE_API bool TryReadEntry(const PackageEntry& entry, std::vector<uint8_t>& outBytes, std::string* outError = nullptr) const;
        KITE_API bool TryReadEntry(const std::string& virtualPath, std::vector<uint8_t>& outBytes, std::string* outError = nullptr) const;
        KITE_API bool TryReadEntry(UUID uuid, std::vector<uint8_t>& outBytes, std::string* outError = nullptr) const;

        /// O(1) thread-safe random-access byte-range read for uncompressed (PackageCompressionCodec::None) KTPK v2 entries.
        KITE_API bool TryReadEntryRangeInto(const PackageEntry& entry,
                                            uint64_t relativeOffset,
                                            void* dst,
                                            uint64_t byteCount,
                                            std::string* outError = nullptr) const;
        KITE_API bool TryReadEntryRange(const PackageEntry& entry,
                                        uint64_t relativeOffset,
                                        uint64_t byteCount,
                                        std::vector<uint8_t>& outBytes,
                                        std::string* outError = nullptr) const;
        KITE_API bool TryReadEntryRange(const std::string& virtualPath,
                                        uint64_t relativeOffset,
                                        uint64_t byteCount,
                                        std::vector<uint8_t>& outBytes,
                                        std::string* outError = nullptr) const;
        KITE_API bool TryReadEntryRange(UUID uuid,
                                        uint64_t relativeOffset,
                                        uint64_t byteCount,
                                        std::vector<uint8_t>& outBytes,
                                        std::string* outError = nullptr) const;

        KITE_API std::vector<uint8_t> ReadEntry(const PackageEntry& entry) const;
        KITE_API std::vector<uint8_t> ReadEntry(const std::string& virtualPath) const;
        KITE_API std::vector<uint8_t> ReadEntry(UUID uuid) const;

        KITE_API std::string ReadEntryAsText(const std::string& virtualPath) const;
        KITE_API std::string ReadEntryAsText(UUID uuid) const;

        KITE_API bool VerifyIntegrity(std::string* outError = nullptr) const;

        const PackageHeader& GetHeader() const { return m_Header; }
        uint64_t GetFileSize() const { return m_FileSize; }
        const std::unordered_map<std::string, PackageEntry>& GetEntries() const { return m_EntriesByPath; }
        const std::vector<std::string>& GetSortedPaths() const { return m_SortedPaths; }
        const std::filesystem::path& GetFilePath() const { return m_FilePath; }
        size_t GetEntryCount() const { return m_EntriesByPath.size(); }

        KITE_API static std::string NormalizePath(const std::string& path);
        KITE_API static bool ValidateHeaderBounds(const PackageHeader& header, uint64_t fileSizeBytes, std::string* outError = nullptr);
        KITE_API static bool ValidateEntryBounds(const PackageHeader& header, const PackageEntry& entry, uint64_t fileSizeBytes, std::string* outError = nullptr);

    private:
        KITE_API bool ReadAtOffset(uint64_t offset, void* dst, uint64_t size, std::string* outError = nullptr) const;

        std::filesystem::path m_FilePath;
        PackageHeader m_Header{};
        uint64_t m_FileSize = 0;
        std::unordered_map<std::string, PackageEntry> m_EntriesByPath;
        std::unordered_map<UUID, PackageEntry> m_EntriesByUUID;
        std::vector<std::string> m_SortedPaths;
        bool m_IsOpen = false;
#ifdef _WIN32
        mutable void* m_OsFileHandle = nullptr;
#else
        mutable int m_OsFd = -1;
#endif
    };

    class PackageWriter {
    public:
        PackageWriter() = default;
        KITE_API ~PackageWriter();

        KITE_API bool Begin(const std::filesystem::path& outputPath);
        KITE_API bool AddFile(const std::string& virtualPath,
                              const std::filesystem::path& sourceDiskPath,
                              UUID uuid = 0,
                              uint16_t type = 0,
                              bool allowCompression = true);
        KITE_API bool AddData(const std::string& virtualPath,
                              const void* data,
                              size_t size,
                              UUID uuid = 0,
                              uint16_t type = 0,
                              bool allowCompression = true);
        KITE_API bool Finish();

        void SetCompressionEnabled(bool enabled) { m_CompressionEnabled = enabled; }
        bool IsCompressionEnabled() const { return m_CompressionEnabled; }
        const std::string& GetLastError() const { return m_LastError; }

        KITE_API static uint32_t CalculateCRC32(const void* data, size_t size);

    private:
        struct PendingEntry {
            PackageEntry Entry;
            std::vector<uint8_t> Data;
            std::filesystem::path SourceFilePath;
            bool IsFromDisk = false;
            bool AllowCompression = true;
        };

        std::filesystem::path m_OutputPath;
        std::vector<PendingEntry> m_PendingEntries;
        std::unordered_set<std::string> m_SeenPaths;
        bool m_IsWriting = false;
        bool m_CompressionEnabled = true;
        bool m_HasError = false;
        std::string m_LastError;
    };

}
