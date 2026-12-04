#pragma once
#include <Kite/Export.hpp>

#include <Kite/CryptoHash.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticClusterDAG.hpp>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    class Package;

    inline constexpr uint32_t kVirtualGeometryPageMagic             = 0x47415056u; // 'VPAG'
    inline constexpr uint32_t kVirtualGeometryPageSchemaVersion     = 1u;
    inline constexpr uint32_t kVirtualGeometryPhysicalSlotBytes     = 128u * 1024u; // 128 KB fixed physical VRAM slot
    inline constexpr uint32_t kVirtualGeometryMinTargetPageBytes    = 64u * 1024u;  // 64 KB minimum target streaming page
    inline constexpr uint32_t kVirtualGeometryDefaultTargetPageBytes = 96u * 1024u; // 96 KB nominal target streaming page
    inline constexpr uint32_t kVirtualGeometryMaxPageBytes          = kVirtualGeometryPhysicalSlotBytes;
    inline constexpr uint16_t kVirtualGeometryRootPageIndex         = 0u;
    inline constexpr uint16_t kVirtualGeometryInvalidPageIndex      = 0xFFFFu;

    inline constexpr uint16_t kVirtualGeometryPageFlagRoot             = 1u << 0;
    inline constexpr uint16_t kVirtualGeometryPageFlagCompressedLZ4    = 1u << 1;
    inline constexpr uint16_t kVirtualGeometryPageFlagHasStreamingDeps = 1u << 2;

    /// Byte-locked 48-byte uncompressed header at byte 0 of every decoded/resident VPAG page payload.
    struct alignas(16) VirtualGeometryPagePayloadHeader {
        uint32_t Magic = kVirtualGeometryPageMagic;
        uint32_t PageIndex = 0u;
        uint32_t ClusterCount = 0u;
        uint32_t GroupCount = 0u;

        uint32_t QuantizedHeadersByteOffset = 0u;
        uint32_t VerticesByteOffset = 0u;
        uint32_t TrianglesByteOffset = 0u;
        uint32_t DAGNodeIndicesByteOffset = 0u;

        uint32_t TotalUncompressedBytes = 0u;
        int32_t QuantizeStepShift = kStaticClusterDAGDefaultQuantizeStepShift;
        uint32_t PayloadCRC32 = 0u; // IEEE 802.3 CRC32 over bytes [sizeof(Header) .. TotalUncompressedBytes)
        uint32_t Flags = 0u;

        bool operator==(const VirtualGeometryPagePayloadHeader&) const = default;
    };
    static_assert(sizeof(VirtualGeometryPagePayloadHeader) == 48,
                  "VirtualGeometryPagePayloadHeader must be 48 bytes");

    /// Byte-locked 16-byte topological parent-to-child page fixup record stored in the VPAG directory.
    struct VirtualGeometryFixupEntry {
        uint32_t GroupIndex = 0u;
        uint32_t ParentNodeIndex = 0u;
        uint16_t ParentPageIndex = 0u;
        uint16_t ChildPageIndex = 0u;
        uint16_t ChildClusterOffset = 0u; // Local cluster index inside ChildPage
        uint16_t ChildClusterCount = 0u;

        bool operator==(const VirtualGeometryFixupEntry&) const = default;
    };
    static_assert(sizeof(VirtualGeometryFixupEntry) == 16,
                  "VirtualGeometryFixupEntry must be 16 bytes");

    /// Compact 4-byte cluster-to-(Page, LocalCluster) mapping entry.
    struct VirtualGeometryClusterPageRef {
        uint16_t PageIndex = 0u;
        uint16_t LocalClusterIndex = 0u;

        bool operator==(const VirtualGeometryClusterPageRef&) const = default;
    };
    static_assert(sizeof(VirtualGeometryClusterPageRef) == 4,
                  "VirtualGeometryClusterPageRef must be 4 bytes");

    /// Compact 4-byte group-to-(ChildPage, ChildClusterCount) mapping entry.
    struct VirtualGeometryGroupPageRef {
        uint16_t ChildPageIndex = 0u;
        uint16_t ChildClusterCount = 0u;

        bool operator==(const VirtualGeometryGroupPageRef&) const = default;
    };
    static_assert(sizeof(VirtualGeometryGroupPageRef) == 4,
                  "VirtualGeometryGroupPageRef must be 4 bytes");

    /// Byte-locked 56-byte descriptor for one resident root or LZ4-compressed streaming page inside a KTDC VPAG section.
    struct VirtualGeometryPageDesc {
        uint64_t FileByteOffset = 0ull; // Offset relative to the start of the KTDC VPAG section
        uint32_t CompressedSize = 0u;
        uint32_t UncompressedSize = 0u;
        uint32_t CompressedCRC32 = 0u;
        uint32_t UncompressedCRC32 = 0u;

        uint32_t ClusterCount = 0u;
        uint32_t GroupCount = 0u;
        uint32_t FirstDependencyIndex = 0u;
        uint32_t DependencyCount = 0u;
        uint32_t FirstFixupIndex = 0u;
        uint32_t FixupCount = 0u;

        uint16_t PageIndex = 0u;
        uint16_t Flags = 0u;
        uint16_t MinLevel = 0u;
        uint16_t MaxLevel = 0u;

        bool operator==(const VirtualGeometryPageDesc&) const = default;
    };
    static_assert(sizeof(VirtualGeometryPageDesc) == 56,
                  "VirtualGeometryPageDesc must be 56 bytes");

    /// Byte-locked 112-byte header at byte 0 of the KTDC VPAG section.
    struct VirtualGeometrySectionHeader {
        char Magic[4] = { 'V', 'P', 'A', 'G' };
        uint32_t SchemaVersion = kVirtualGeometryPageSchemaVersion;
        uint32_t Flags = 0u;
        uint32_t PageCount = 0u;

        uint32_t RootPageCount = 0u;
        uint32_t StreamingPageCount = 0u;
        uint32_t TotalClusterCount = 0u;
        uint32_t TotalGroupCount = 0u;

        uint32_t TotalFixupCount = 0u;
        uint32_t TotalDependencyCount = 0u;
        uint32_t MaxPageUncompressedBytes = kVirtualGeometryPhysicalSlotBytes;
        int32_t QuantizeStepShift = kStaticClusterDAGDefaultQuantizeStepShift;

        uint64_t DirectoryBytes = 0ull;      // Total bytes covered by header + directory arrays (aligned to 8 bytes)
        uint64_t RootPagesTotalBytes = 0ull; // Contiguous byte span of Root Pages immediately following DirectoryBytes
        uint64_t TotalVPAGSectionBytes = 0ull;

        uint8_t SourceGeometryHash[32]{};
        uint32_t DirectoryCRC32 = 0u; // CRC32 over zeroed-CRC header + all directory arrays
        uint32_t Reserved = 0u;
    };
    static_assert(sizeof(VirtualGeometrySectionHeader) == 112,
                  "VirtualGeometrySectionHeader must be 112 bytes");

    struct VirtualGeometryPageProfile {
        uint32_t TargetPageBytes = kVirtualGeometryDefaultTargetPageBytes;
        uint32_t MaxPageBytes = kVirtualGeometryMaxPageBytes;
        bool CompressStreamingPages = true;
        bool UseHighCompression = false;
        int CompressionLevel = 9;
        bool AllowSmallTestPageBudget = false;
    };

    struct VirtualGeometryPageDirectory {
        uint32_t SchemaVersion = kVirtualGeometryPageSchemaVersion;
        uint32_t RootPageCount = 0u;
        uint32_t StreamingPageCount = 0u;
        uint32_t TotalClusterCount = 0u;
        uint32_t TotalGroupCount = 0u;
        uint32_t MaxPageUncompressedBytes = kVirtualGeometryPhysicalSlotBytes;
        int32_t QuantizeStepShift = kStaticClusterDAGDefaultQuantizeStepShift;

        uint64_t DirectoryBytes = 0ull;
        uint64_t RootPagesTotalBytes = 0ull;
        uint64_t TotalVPAGSectionBytes = 0ull;
        SHA256Digest SourceGeometryHash{};

        std::vector<VirtualGeometryPageDesc> PageDescs;
        std::vector<uint16_t> DependencyPageIndices;
        std::vector<VirtualGeometryFixupEntry> FixupEntries;
        std::vector<VirtualGeometryClusterPageRef> ClusterPageMap;
        std::vector<VirtualGeometryGroupPageRef> GroupPageMap;

        bool Empty() const { return PageDescs.empty(); }
        uint32_t PageCount() const { return static_cast<uint32_t>(PageDescs.size()); }
        bool operator==(const VirtualGeometryPageDirectory&) const = default;
    };

    struct VirtualGeometryPageData {
        VirtualGeometryPageDirectory Directory;
        std::vector<std::vector<uint8_t>> PagePayloads; // Stored bytes (uncompressed for Root Pages, LZ4/raw for Streaming Pages)

        bool Empty() const { return Directory.Empty(); }
        bool operator==(const VirtualGeometryPageData&) const = default;
    };

    struct VirtualGeometryPageBuildResult {
        bool Success = false;
        VirtualGeometryPageData Data;
        std::string ErrorMessage;
        std::vector<std::string> Diagnostics;
    };

    struct VirtualGeometryOpenedStream {
        uint64_t VPAGSectionFileOffset = 0ull; // Offset relative to the start of the `.kitebin` entry
        uint64_t VPAGSectionSizeBytes = 0ull;
        VirtualGeometryPageDirectory Directory;
        std::vector<std::vector<uint8_t>> RootPagePayloads; // Already decoded/resident Root Page uncompressed payloads
        uint64_t BytesReadFromStorage = 0ull;
    };

    class VirtualGeometryPageBuilder {
    public:
        KITE_API static SHA256Digest ComputeProfileHash(const VirtualGeometryPageProfile& profile);

        /// Partitions a Schema v2 StaticClusterDAGData deterministically into always-resident Root Page(s) + 64-128 KB Streaming Pages.
        KITE_API static VirtualGeometryPageBuildResult Build(const StaticClusterDAGData& dag,
                                                             const VirtualGeometryPageProfile& profile = {});

        KITE_API static bool Validate(const VirtualGeometryPageData& data,
                                      const StaticClusterDAGData* optionalDAG = nullptr,
                                      std::string* outError = nullptr);

        KITE_API static bool SerializeVPAGSection(const VirtualGeometryPageData& data,
                                                  std::vector<uint8_t>& outBytes,
                                                  std::string* outError = nullptr);

        KITE_API static bool MakeVPAGSectionInput(const VirtualGeometryPageData& data,
                                                  SectionedBinaryWriter::SectionInput& outSection,
                                                  std::string* outError = nullptr);

        KITE_API static bool DeserializeVPAGSection(std::span<const uint8_t> bytes,
                                                    VirtualGeometryPageData& outData,
                                                    std::string* outError = nullptr);

        /// Parses the VPAG directory header and tables from a buffer containing at least `DirectoryBytes` bytes.
        KITE_API static bool ParseVPAGDirectory(std::span<const uint8_t> bytes,
                                                VirtualGeometryPageDirectory& outDirectory,
                                                std::string* outError = nullptr);

        KITE_API static bool DecodePagePayloadInto(const VirtualGeometryPageDirectory& directory,
                                                 uint32_t pageIndex,
                                                 std::span<const uint8_t> storedBytes,
                                                 std::span<uint8_t> dstUncompressed,
                                                 std::string* outError = nullptr);

        KITE_API static bool DecodePagePayload(const VirtualGeometryPageDirectory& directory,
                                             uint32_t pageIndex,
                                             std::span<const uint8_t> storedBytes,
                                             std::vector<uint8_t>& outUncompressed,
                                             std::string* outError = nullptr);

        KITE_API static bool ValidateDecodedPagePayload(const VirtualGeometryPageDirectory& directory,
                                                        uint32_t pageIndex,
                                                        std::span<const uint8_t> uncompressedPayload,
                                                        std::string* outError = nullptr);

        /// Extracts one cluster's quantized header, vertices, local triangle indices, and original DAG node index from a decoded page.
        KITE_API static bool InspectPageCluster(std::span<const uint8_t> uncompressedPayload,
                                                uint16_t localClusterIndex,
                                                GPUQuantizedClusterHeader& outHeader,
                                                std::vector<QuantizedClusterVertex>& outVertices,
                                                std::vector<uint8_t>& outTriangles,
                                                uint32_t& outDAGNodeIndex,
                                                std::string* outError = nullptr);

        /// Opens a `.kitebin` file (loose disk or mounted KTPK v2) reading only KTDC header + VPAG directory + Root Page(s) via O(1) range I/O.
        KITE_API static bool OpenStreamFromFile(const std::filesystem::path& kitebinPath,
                                                VirtualGeometryOpenedStream& outStream,
                                                std::string* outError = nullptr);

        /// Reads and LZ4-decodes a single VPAG page from a `.kitebin` file via FileSystem::ReadFileRange in O(1) I/O.
        KITE_API static bool ReadAndDecodePageFromFile(const std::filesystem::path& kitebinPath,
                                                       const VirtualGeometryOpenedStream& stream,
                                                       uint32_t pageIndex,
                                                       std::vector<uint8_t>& outUncompressed,
                                                       std::string* outError = nullptr);

        /// Reads and LZ4-decodes a single VPAG page from an uncompressed KTPK v2 entry via Package::TryReadEntryRange in O(1) I/O.
        KITE_API static bool ReadAndDecodePageFromPackage(const Package& pkg,
                                                          const std::string& virtualPath,
                                                          const VirtualGeometryOpenedStream& stream,
                                                          uint32_t pageIndex,
                                                          std::vector<uint8_t>& outUncompressed,
                                                          std::string* outError = nullptr);
    };

} // namespace Kite
