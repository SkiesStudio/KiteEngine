#pragma once

#include <Axle/CryptoHash.hpp>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace Axle {

    struct AXDCHeader {
        char Magic[4] = { 'A', 'X', 'D', 'C' };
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
    static_assert(sizeof(AXDCHeader) == 80, "AXDCHeader must be 80 bytes");

    enum AXDCSectionFlags : uint32_t {
        AXDC_SECTION_MANDATORY = 1u << 0,
        AXDC_SECTION_OPTIONAL_FALLBACK = 1u << 1
    };

    struct AXDCSectionEntry {
        char SectionFourCC[4] = { 0, 0, 0, 0 };
        uint32_t SectionSchemaVersion = 1;
        uint32_t SectionFlags = AXDC_SECTION_MANDATORY;
        uint32_t Reserved = 0;
        uint64_t Offset64 = 0;
        uint64_t Size64 = 0;
        uint32_t SectionCRC32 = 0;
        uint32_t UncompressedSizeOrFlags = 0;
    };
    static_assert(sizeof(AXDCSectionEntry) == 40, "AXDCSectionEntry must be 40 bytes");

    class SectionedBinaryWriter {
    public:
        struct SectionInput {
            char FourCC[4] = { 0, 0, 0, 0 };
            uint32_t SchemaVersion = 1;
            uint32_t Flags = AXDC_SECTION_MANDATORY;
            std::vector<uint8_t> Data;
            uint32_t UncompressedSizeOrFlags = 0;
        };

        static bool Serialize(const char domainFourCC[4],
                              const SHA256Digest& productKey,
                              const std::vector<SectionInput>& sections,
                              std::vector<uint8_t>& outBytes,
                              uint32_t flags = 0,
                              std::string* outError = nullptr);

        static bool WriteToFile(const std::filesystem::path& path,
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

        bool Parse(std::span<const uint8_t> bytes,
                   const char* expectedDomainFourCC = nullptr,
                   std::string* outError = nullptr);

        bool ValidateMandatorySections(std::string* outError = nullptr) const;
        bool ValidateAllSections(std::string* outError = nullptr) const;

        const AXDCHeader& Header() const { return m_Header; }
        const std::vector<AXDCSectionEntry>& Sections() const { return m_Sections; }
        SHA256Digest ProductKey() const;
        const AXDCSectionEntry* FindSection(const char fourCC[4]) const;

        SectionReadStatus ReadSection(const char fourCC[4],
                                      uint32_t expectedSchemaVersion,
                                      std::span<const uint8_t>& outPayload,
                                      std::string* outDiagnostic = nullptr) const;

    private:
        AXDCHeader m_Header{};
        std::vector<AXDCSectionEntry> m_Sections;
        std::span<const uint8_t> m_Buffer;
        bool m_Parsed = false;
    };

} // namespace Axle
