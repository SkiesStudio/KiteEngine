#pragma once
#include <Kite/Export.hpp>

#include <Kite/CryptoHash.hpp>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    struct KTDCHeader {
        char Magic[4] = { 'K', 'T', 'D', 'C' };
        uint32_t ContainerVersion = 1;
        char DomainFourCC[4] = { 0, 0, 0, 0 };
        uint32_t Flags = 0;
        uint32_t SectionCount = 0;
        uint32_t Reserved0 = 0;
        uint64_t PayloadOffset64 = 0;
        uint64_t TotalSize64 = 0;
        uint8_t ProductKey[32]{};
        uint32_t HeaderCRC32 = 0;
        uint32_t Reserved1 = 0;
    };
    static_assert(sizeof(KTDCHeader) == 80, "KTDCHeader must be 80 bytes");

    enum KTDCSectionFlags : uint32_t {
        KTDC_SECTION_MANDATORY = 1u << 0,
        KTDC_SECTION_OPTIONAL_FALLBACK = 1u << 1
    };

    struct KTDCSectionEntry {
        char SectionFourCC[4] = { 0, 0, 0, 0 };
        uint32_t SectionSchemaVersion = 1;
        uint32_t SectionFlags = KTDC_SECTION_MANDATORY;
        uint32_t Reserved = 0;
        uint64_t Offset64 = 0;
        uint64_t Size64 = 0;
        uint32_t SectionCRC32 = 0;
        uint32_t UncompressedSizeOrFlags = 0;
    };
    static_assert(sizeof(KTDCSectionEntry) == 40, "KTDCSectionEntry must be 40 bytes");

    class SectionedBinaryWriter {
    public:
        struct SectionInput {
            char FourCC[4] = { 0, 0, 0, 0 };
            uint32_t SchemaVersion = 1;
            uint32_t Flags = KTDC_SECTION_MANDATORY;
            std::vector<uint8_t> Data;
            uint32_t UncompressedSizeOrFlags = 0;
        };

        KITE_API static bool Serialize(const char domainFourCC[4],
                                       const SHA256Digest& productKey,
                                       const std::vector<SectionInput>& sections,
                                       std::vector<uint8_t>& outBytes,
                                       uint32_t flags = 0,
                                       std::string* outError = nullptr);

        KITE_API static bool WriteToFile(const std::filesystem::path& path,
                                         const char domainFourCC[4],
                                         const SHA256Digest& productKey,
                                         const std::vector<SectionInput>& sections,
                                         uint32_t flags = 0,
                                         std::string* outError = nullptr);
    };

    class SectionedBinaryReader {
    public:
        enum class SectionReadStatus : uint8_t {
            Ok = 0,
            NotFound = 1,
            VersionMismatch = 2,
            CorruptChecksum = 3,
            OutOfBounds = 4
        };

        KITE_API bool Parse(std::span<const uint8_t> bytes,
                   const char* expectedDomainFourCC = nullptr,
                   std::string* outError = nullptr);

        /// Parses and validates only KTDCHeader + KTDCSectionEntry table from a byte prefix without requiring the full file payload.
        KITE_API bool ParseHeaderAndTable(std::span<const uint8_t> headerPrefixBytes,
                                          const char* expectedDomainFourCC = nullptr,
                                          std::string* outError = nullptr);

        /// Probes a prefix or full buffer for an expected KTDC domain and section FourCC without decoding payloads.
        KITE_API static bool HasSectionInBuffer(std::span<const uint8_t> bytes,
                                                const char fourCC[4],
                                                const char* expectedDomainFourCC = nullptr);

        KITE_API bool ValidateMandatorySections(std::string* outError = nullptr) const;
        KITE_API bool ValidateAllSections(std::string* outError = nullptr) const;

        const KTDCHeader& Header() const { return m_Header; }
        const std::vector<KTDCSectionEntry>& Sections() const { return m_Sections; }
        KITE_API SHA256Digest ProductKey() const;
        KITE_API const KTDCSectionEntry* FindSection(const char fourCC[4]) const;

        KITE_API SectionReadStatus ReadSection(const char fourCC[4],
                                      uint32_t expectedSchemaVersion,
                                      std::span<const uint8_t>& outPayload,
                                      std::string* outDiagnostic = nullptr) const;

    private:
        KTDCHeader m_Header{};
        std::vector<KTDCSectionEntry> m_Sections;
        std::span<const uint8_t> m_Buffer;
        bool m_Parsed = false;
        bool m_HeaderOnly = false;
    };

} // namespace Kite
