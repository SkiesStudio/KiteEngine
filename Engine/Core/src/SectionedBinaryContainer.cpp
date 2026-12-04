#include <Kite/SectionedBinaryContainer.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <system_error>
#include <utility>

namespace Kite {

    namespace {

        uint64_t Align8(uint64_t value) {
            return (value + 7ull) & ~7ull;
        }

        std::string FourCCString(const char fourCC[4]) {
            return std::string(fourCC, 4);
        }

        uint32_t ComputeHeaderAndTableCRC(const KTDCHeader& hdr, const std::vector<KTDCSectionEntry>& entries) {
            KTDCHeader zeroed = hdr;
            zeroed.HeaderCRC32 = 0;
            zeroed.Reserved1 = 0;
            uint32_t crc = ComputeCRC32(&zeroed, sizeof(KTDCHeader), 0);
            if (!entries.empty()) {
                crc = ComputeCRC32(entries.data(), entries.size() * sizeof(KTDCSectionEntry), crc);
            }
            return crc;
        }

    } // namespace

    bool SectionedBinaryWriter::Serialize(const char domainFourCC[4],
                                          const SHA256Digest& productKey,
                                          const std::vector<SectionInput>& sections,
                                          std::vector<uint8_t>& outBytes,
                                          uint32_t flags,
                                          std::string* outError) {
        outBytes.clear();
        if (outError) outError->clear();

        if (!domainFourCC) {
            if (outError) *outError = "KTDC domain FourCC is null";
            return false;
        }

        for (size_t i = 0; i < sections.size(); ++i) {
            for (size_t j = i + 1; j < sections.size(); ++j) {
                if (std::memcmp(sections[i].FourCC, sections[j].FourCC, 4) == 0) {
                    if (outError) *outError = "Duplicate KTDC section FourCC '" + FourCCString(sections[i].FourCC) + "'";
                    return false;
                }
            }
        }

        KTDCHeader header{};
        header.ContainerVersion = 1;
        std::memcpy(header.DomainFourCC, domainFourCC, 4);
        header.Flags = flags;
        header.SectionCount = static_cast<uint32_t>(sections.size());
        header.Reserved0 = 0;
        header.PayloadOffset64 = sizeof(KTDCHeader) + static_cast<uint64_t>(sections.size()) * sizeof(KTDCSectionEntry);
        std::memcpy(header.ProductKey, productKey.Bytes.data(), 32);

        std::vector<KTDCSectionEntry> entries(sections.size());
        uint64_t cursor = Align8(header.PayloadOffset64);
        for (size_t i = 0; i < sections.size(); ++i) {
            const auto& src = sections[i];
            auto& dst = entries[i];
            std::memcpy(dst.SectionFourCC, src.FourCC, 4);
            dst.SectionSchemaVersion = src.SchemaVersion;
            dst.SectionFlags = src.Flags;
            dst.Reserved = 0;
            dst.Offset64 = cursor;
            dst.Size64 = static_cast<uint64_t>(src.Data.size());
            dst.SectionCRC32 = src.Data.empty() ? 0u : ComputeCRC32(src.Data.data(), src.Data.size());
            dst.UncompressedSizeOrFlags = src.UncompressedSizeOrFlags;
            cursor = Align8(cursor + dst.Size64);
        }

        header.TotalSize64 = cursor;
        header.Reserved1 = 0;
        header.HeaderCRC32 = ComputeHeaderAndTableCRC(header, entries);

        outBytes.resize(static_cast<size_t>(header.TotalSize64), 0);
        std::memcpy(outBytes.data(), &header, sizeof(KTDCHeader));
        if (!entries.empty()) {
            std::memcpy(outBytes.data() + sizeof(KTDCHeader), entries.data(), entries.size() * sizeof(KTDCSectionEntry));
        }
        for (size_t i = 0; i < sections.size(); ++i) {
            if (!sections[i].Data.empty()) {
                std::memcpy(outBytes.data() + entries[i].Offset64, sections[i].Data.data(), sections[i].Data.size());
            }
        }
        return true;
    }

    bool SectionedBinaryWriter::WriteToFile(const std::filesystem::path& path,
                                            const char domainFourCC[4],
                                            const SHA256Digest& productKey,
                                            const std::vector<SectionInput>& sections,
                                            uint32_t flags,
                                            std::string* outError) {
        std::vector<uint8_t> bytes;
        if (!Serialize(domainFourCC, productKey, sections, bytes, flags, outError)) {
            return false;
        }
        if (!path.parent_path().empty()) {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
        }
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            if (outError) *outError = "Failed to open KTDC output file";
            return false;
        }
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out.good()) {
            if (outError) *outError = "Failed writing KTDC output file";
            return false;
        }
        return true;
    }

    bool SectionedBinaryReader::ParseHeaderAndTable(std::span<const uint8_t> headerPrefixBytes,
                                                    const char* expectedDomainFourCC,
                                                    std::string* outError) {
        m_Parsed = false;
        m_HeaderOnly = false;
        m_Header = {};
        m_Sections.clear();
        m_Buffer = {};
        if (outError) outError->clear();

        if (headerPrefixBytes.size() < sizeof(KTDCHeader)) {
            if (outError) *outError = "Buffer smaller than 80-byte KTDCHeader";
            return false;
        }

        KTDCHeader hdr{};
        std::memcpy(&hdr, headerPrefixBytes.data(), sizeof(KTDCHeader));
        if (std::memcmp(hdr.Magic, "KTDC", 4) != 0) {
            if (outError) *outError = "Invalid KTDC magic";
            return false;
        }
        if (hdr.ContainerVersion != 1) {
            if (outError) *outError = "Unsupported KTDC container version " + std::to_string(hdr.ContainerVersion);
            return false;
        }
        if (expectedDomainFourCC && std::memcmp(hdr.DomainFourCC, expectedDomainFourCC, 4) != 0) {
            if (outError) {
                *outError = "Unexpected KTDC domain '" + FourCCString(hdr.DomainFourCC) +
                            "' (expected '" + FourCCString(expectedDomainFourCC) + "')";
            }
            return false;
        }
        if (hdr.TotalSize64 < sizeof(KTDCHeader)) {
            if (outError) *outError = "KTDC TotalSize64 smaller than KTDCHeader";
            return false;
        }
        if (hdr.SectionCount > 1024u) {
            if (outError) *outError = "KTDC SectionCount exceeds safety limit";
            return false;
        }

        const uint64_t expectedPayloadOffset =
            sizeof(KTDCHeader) + static_cast<uint64_t>(hdr.SectionCount) * sizeof(KTDCSectionEntry);
        if (expectedPayloadOffset > hdr.TotalSize64) {
            if (outError) *outError = "KTDC SectionCount exceeds container bounds";
            return false;
        }
        if (hdr.PayloadOffset64 != expectedPayloadOffset) {
            if (outError) *outError = "KTDC PayloadOffset64 mismatch";
            return false;
        }
        if (static_cast<uint64_t>(headerPrefixBytes.size()) < expectedPayloadOffset) {
            if (outError) *outError = "KTDC header prefix smaller than declared section table";
            return false;
        }

        std::vector<KTDCSectionEntry> entries(hdr.SectionCount);
        if (hdr.SectionCount > 0) {
            std::memcpy(entries.data(),
                        headerPrefixBytes.data() + sizeof(KTDCHeader),
                        hdr.SectionCount * sizeof(KTDCSectionEntry));
        }

        const uint32_t computedHdrCRC = ComputeHeaderAndTableCRC(hdr, entries);
        if (computedHdrCRC != hdr.HeaderCRC32) {
            if (outError) *outError = "KTDC HeaderCRC32 mismatch";
            return false;
        }

        std::vector<std::pair<uint64_t, uint64_t>> ranges;
        ranges.reserve(entries.size());
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            if (e.Offset64 < expectedPayloadOffset || e.Offset64 > hdr.TotalSize64 ||
                e.Size64 > hdr.TotalSize64 - e.Offset64) {
                if (outError) *outError = "KTDC section '" + FourCCString(e.SectionFourCC) + "' out of bounds";
                return false;
            }
            for (size_t j = i + 1; j < entries.size(); ++j) {
                if (std::memcmp(e.SectionFourCC, entries[j].SectionFourCC, 4) == 0) {
                    if (outError) *outError = "Duplicate KTDC section '" + FourCCString(e.SectionFourCC) + "'";
                    return false;
                }
            }
            ranges.emplace_back(e.Offset64, e.Offset64 + e.Size64);
        }
        std::sort(ranges.begin(), ranges.end());
        for (size_t i = 1; i < ranges.size(); ++i) {
            if (ranges[i].first < ranges[i - 1].second) {
                if (outError) *outError = "Overlapping KTDC section ranges";
                return false;
            }
        }

        m_Header = hdr;
        m_Sections = std::move(entries);
        m_Buffer = {};
        m_Parsed = true;
        m_HeaderOnly = true;
        return true;
    }

    bool SectionedBinaryReader::HasSectionInBuffer(std::span<const uint8_t> bytes,
                                                   const char fourCC[4],
                                                   const char* expectedDomainFourCC) {
        if (!fourCC) {
            return false;
        }
        SectionedBinaryReader reader;
        if (!reader.ParseHeaderAndTable(bytes, expectedDomainFourCC, nullptr)) {
            return false;
        }
        return reader.FindSection(fourCC) != nullptr;
    }

    bool SectionedBinaryReader::Parse(std::span<const uint8_t> bytes,
                                      const char* expectedDomainFourCC,
                                      std::string* outError) {
        m_Parsed = false;
        m_HeaderOnly = false;
        m_Header = {};
        m_Sections.clear();
        m_Buffer = {};
        if (outError) outError->clear();

        if (bytes.size() < sizeof(KTDCHeader)) {
            if (outError) *outError = "Buffer smaller than 80-byte KTDCHeader";
            return false;
        }

        KTDCHeader hdr{};
        std::memcpy(&hdr, bytes.data(), sizeof(KTDCHeader));
        if (std::memcmp(hdr.Magic, "KTDC", 4) != 0) {
            if (outError) *outError = "Invalid KTDC magic";
            return false;
        }
        if (hdr.ContainerVersion != 1) {
            if (outError) *outError = "Unsupported KTDC container version " + std::to_string(hdr.ContainerVersion);
            return false;
        }
        if (expectedDomainFourCC && std::memcmp(hdr.DomainFourCC, expectedDomainFourCC, 4) != 0) {
            if (outError) {
                *outError = "Unexpected KTDC domain '" + FourCCString(hdr.DomainFourCC) +
                            "' (expected '" + FourCCString(expectedDomainFourCC) + "')";
            }
            return false;
        }
        if (hdr.TotalSize64 != static_cast<uint64_t>(bytes.size())) {
            if (outError) *outError = "KTDC TotalSize64 mismatch against buffer size";
            return false;
        }

        const uint64_t maxSectionsFit = (static_cast<uint64_t>(bytes.size()) - sizeof(KTDCHeader)) / sizeof(KTDCSectionEntry);
        if (static_cast<uint64_t>(hdr.SectionCount) > maxSectionsFit) {
            if (outError) *outError = "KTDC SectionCount exceeds container bounds";
            return false;
        }

        const uint64_t expectedPayloadOffset = sizeof(KTDCHeader) + static_cast<uint64_t>(hdr.SectionCount) * sizeof(KTDCSectionEntry);
        if (hdr.PayloadOffset64 != expectedPayloadOffset) {
            if (outError) *outError = "KTDC PayloadOffset64 mismatch";
            return false;
        }

        std::vector<KTDCSectionEntry> entries(hdr.SectionCount);
        if (hdr.SectionCount > 0) {
            std::memcpy(entries.data(), bytes.data() + sizeof(KTDCHeader), hdr.SectionCount * sizeof(KTDCSectionEntry));
        }

        const uint32_t computedHdrCRC = ComputeHeaderAndTableCRC(hdr, entries);
        if (computedHdrCRC != hdr.HeaderCRC32) {
            if (outError) *outError = "KTDC HeaderCRC32 mismatch";
            return false;
        }

        // Verify section bounds & non-overlap
        std::vector<std::pair<uint64_t, uint64_t>> ranges;
        ranges.reserve(entries.size());
        for (size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            if (e.Offset64 < expectedPayloadOffset || e.Offset64 > hdr.TotalSize64 ||
                e.Size64 > hdr.TotalSize64 - e.Offset64) {
                if (outError) *outError = "KTDC section '" + FourCCString(e.SectionFourCC) + "' out of bounds";
                return false;
            }
            for (size_t j = i + 1; j < entries.size(); ++j) {
                if (std::memcmp(e.SectionFourCC, entries[j].SectionFourCC, 4) == 0) {
                    if (outError) *outError = "Duplicate KTDC section '" + FourCCString(e.SectionFourCC) + "'";
                    return false;
                }
            }
            ranges.emplace_back(e.Offset64, e.Offset64 + e.Size64);
        }
        std::sort(ranges.begin(), ranges.end());
        for (size_t i = 1; i < ranges.size(); ++i) {
            if (ranges[i].first < ranges[i - 1].second) {
                if (outError) *outError = "Overlapping KTDC section ranges";
                return false;
            }
        }

        m_Header = hdr;
        m_Sections = std::move(entries);
        m_Buffer = bytes;
        m_Parsed = true;
        return true;
    }

    bool SectionedBinaryReader::ValidateMandatorySections(std::string* outError) const {
        if (!m_Parsed) {
            if (outError) *outError = "KTDC container not parsed";
            return false;
        }
        if (m_HeaderOnly) {
            if (outError) *outError = "KTDC payload bytes not loaded (header-only parse)";
            return false;
        }
        for (const auto& sec : m_Sections) {
            if ((sec.SectionFlags & KTDC_SECTION_MANDATORY) == 0) continue;
            const uint32_t calc = sec.Size64 == 0
                ? 0u
                : ComputeCRC32(m_Buffer.data() + sec.Offset64, static_cast<size_t>(sec.Size64));
            if (calc != sec.SectionCRC32) {
                if (outError) {
                    *outError = "Mandatory KTDC section '" + FourCCString(sec.SectionFourCC) + "' CRC32 mismatch";
                }
                return false;
            }
        }
        return true;
    }

    bool SectionedBinaryReader::ValidateAllSections(std::string* outError) const {
        if (!m_Parsed) {
            if (outError) *outError = "KTDC container not parsed";
            return false;
        }
        if (m_HeaderOnly) {
            if (outError) *outError = "KTDC payload bytes not loaded (header-only parse)";
            return false;
        }
        for (const auto& sec : m_Sections) {
            const uint32_t calc = sec.Size64 == 0
                ? 0u
                : ComputeCRC32(m_Buffer.data() + sec.Offset64, static_cast<size_t>(sec.Size64));
            if (calc != sec.SectionCRC32) {
                if (outError) {
                    *outError = "KTDC section '" + FourCCString(sec.SectionFourCC) + "' CRC32 mismatch";
                }
                return false;
            }
        }
        return true;
    }

    SHA256Digest SectionedBinaryReader::ProductKey() const {
        SHA256Digest key{};
        std::memcpy(key.Bytes.data(), m_Header.ProductKey, 32);
        return key;
    }

    const KTDCSectionEntry* SectionedBinaryReader::FindSection(const char fourCC[4]) const {
        if (!m_Parsed || !fourCC) return nullptr;
        for (const auto& sec : m_Sections) {
            if (std::memcmp(sec.SectionFourCC, fourCC, 4) == 0) {
                return &sec;
            }
        }
        return nullptr;
    }

    SectionedBinaryReader::SectionReadStatus SectionedBinaryReader::ReadSection(
        const char fourCC[4],
        uint32_t expectedSchemaVersion,
        std::span<const uint8_t>& outPayload,
        std::string* outDiagnostic) const {
        outPayload = {};
        if (outDiagnostic) outDiagnostic->clear();

        if (!m_Parsed) {
            if (outDiagnostic) *outDiagnostic = "KTDC container not parsed";
            return SectionReadStatus::OutOfBounds;
        }
        if (m_HeaderOnly) {
            if (outDiagnostic) *outDiagnostic = "KTDC payload bytes not loaded (header-only parse)";
            return SectionReadStatus::OutOfBounds;
        }

        const KTDCSectionEntry* sec = FindSection(fourCC);
        if (!sec) {
            if (outDiagnostic) *outDiagnostic = "Section '" + FourCCString(fourCC) + "' not found";
            return SectionReadStatus::NotFound;
        }
        if (sec->Offset64 + sec->Size64 > static_cast<uint64_t>(m_Buffer.size())) {
            if (outDiagnostic) *outDiagnostic = "Section '" + FourCCString(fourCC) + "' out of bounds";
            return SectionReadStatus::OutOfBounds;
        }
        if (sec->SectionSchemaVersion != expectedSchemaVersion) {
            if (outDiagnostic) {
                *outDiagnostic = "Section '" + FourCCString(fourCC) + "' schema version mismatch (got " +
                                 std::to_string(sec->SectionSchemaVersion) + ", expected " +
                                 std::to_string(expectedSchemaVersion) + ")";
            }
            return SectionReadStatus::VersionMismatch;
        }
        const uint32_t calc = sec->Size64 == 0
            ? 0u
            : ComputeCRC32(m_Buffer.data() + sec->Offset64, static_cast<size_t>(sec->Size64));
        if (calc != sec->SectionCRC32) {
            if (outDiagnostic) {
                *outDiagnostic = "Section '" + FourCCString(fourCC) + "' CRC32 mismatch";
            }
            return SectionReadStatus::CorruptChecksum;
        }

        outPayload = m_Buffer.subspan(static_cast<size_t>(sec->Offset64), static_cast<size_t>(sec->Size64));
        return SectionReadStatus::Ok;
    }

} // namespace Kite
