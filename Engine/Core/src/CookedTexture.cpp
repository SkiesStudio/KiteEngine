#include <Kite/CookedTexture.hpp>
#include <Kite/CookManifest.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Package.hpp>
#include <Kite/SectionedBinaryContainer.hpp>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace Kite {

    namespace {

        bool IsValidCookedPixelFormatValue(uint32_t raw) {
            return raw <= static_cast<uint32_t>(CookedPixelFormat::BC7_SRGB);
        }

        uint64_t AlignUp16(uint64_t value) {
            return (value + 15ull) & ~15ull;
        }

    } // namespace

    bool CookedTextureCodec::Serialize(const DecodedImage& image,
                                         const SHA256Digest& productKey,
                                         std::vector<uint8_t>& outBytes,
                                         std::string* outError) {
        if (image.Mips.empty()) {
            if (outError) *outError = "Cannot serialize DecodedImage with 0 mip levels";
            return false;
        }
        if (image.Mips.size() > 32) {
            if (outError) *outError = "Mip count exceeds maximum supported (32)";
            return false;
        }
        const CookedPixelFormat fmt = image.EffectiveFormat();
        if (fmt == CookedPixelFormat::BC6H_UFLOAT) {
            if (outError) *outError = "BC6H_UFLOAT encoding is reserved and unsupported in M21";
            return false;
        }

        const uint32_t depth0 = (std::max)(1u, image.Mips[0].Depth);
        if (depth0 > 256u) {
            if (outError) *outError = "Volume depth exceeds maximum supported (256)";
            return false;
        }

        KiteTextureMetaHeaderV1 hdr{};
        hdr.Version = SchemaVersion;
        hdr.Format = static_cast<uint32_t>(fmt);
        hdr.Width = image.Mips[0].Width;
        hdr.Height = image.Mips[0].Height;
        hdr.MipCount = static_cast<uint32_t>(image.Mips.size());
        hdr.SourceChannels = image.SourceChannels;
        hdr.MaxResolution = image.Options.MaxResolution;
        hdr.SetDepth(depth0);
        if (image.HDR || IsHDRFormat(fmt)) hdr.Flags |= KITETEX_FLAG_HDR;
        if (image.Options.SRGB || IsSRGBFormat(fmt)) hdr.Flags |= KITETEX_FLAG_SRGB;
        if (image.Options.FlipVertically) hdr.Flags |= KITETEX_FLAG_FLIP_VERTICALLY;
        if (image.Options.RenormalizeNormals) hdr.Flags |= KITETEX_FLAG_RENORMALIZE_NORMALS;
        if (image.Options.AlphaWeighted) hdr.Flags |= KITETEX_FLAG_ALPHA_WEIGHTED;
        if (image.Options.GenerateMips) hdr.Flags |= KITETEX_FLAG_GENERATE_MIPS;
        if (image.IsVolume3D || depth0 > 1u) hdr.Flags |= KITETEX_FLAG_VOLUME_3D;
        if (image.IsIESPhotometricLUT) hdr.Flags |= KITETEX_FLAG_IES_LUT;

        std::vector<KiteTextureMipEntryV1> mipEntries(image.Mips.size());
        uint64_t totalMipsBytes = 0;
        uint32_t expectedW = hdr.Width;
        uint32_t expectedH = hdr.Height;
        uint32_t expectedD = depth0;
        for (size_t i = 0; i < image.Mips.size(); ++i) {
            const auto& mip = image.Mips[i];
            const uint32_t mipDepth = (std::max)(1u, mip.Depth);
            if (mip.Width == 0 || mip.Height == 0 || mip.Width != expectedW || mip.Height != expectedH || mipDepth != expectedD) {
                if (outError) *outError = "Invalid or non-monotonic mip chain dimensions";
                return false;
            }
            const uint32_t rowPitch = ComputeRowPitchBytes(fmt, mip.Width);
            const uint64_t sliceBytes = ComputeSliceSizeBytes(fmt, mip.Width, mip.Height);
            const uint64_t volumeBytes = sliceBytes * static_cast<uint64_t>(expectedD);
            if (volumeBytes == 0 || mip.Pixels.size() != volumeBytes) {
                if (outError) *outError = "Mip pixel buffer size does not match format pitch/slice layout";
                return false;
            }
            const uint64_t alignedOffset = AlignUp16(totalMipsBytes);
            mipEntries[i].Width = mip.Width;
            mipEntries[i].Height = mip.Height;
            mipEntries[i].RowPitchBytes = rowPitch;
            mipEntries[i].Reserved = (expectedD > 1u) ? expectedD : 0u;
            mipEntries[i].OffsetInMipsSection = alignedOffset;
            mipEntries[i].SizeBytes = volumeBytes;
            totalMipsBytes = alignedOffset + volumeBytes;

            expectedW = (std::max)(1u, expectedW / 2u);
            expectedH = (std::max)(1u, expectedH / 2u);
            expectedD = (std::max)(1u, expectedD / 2u);
        }

        std::vector<uint8_t> metaData(sizeof(KiteTextureMetaHeaderV1) + mipEntries.size() * sizeof(KiteTextureMipEntryV1), 0);
        std::memcpy(metaData.data(), &hdr, sizeof(KiteTextureMetaHeaderV1));
        std::memcpy(metaData.data() + sizeof(KiteTextureMetaHeaderV1),
                    mipEntries.data(), mipEntries.size() * sizeof(KiteTextureMipEntryV1));

        std::vector<uint8_t> mipsData(static_cast<size_t>(totalMipsBytes), 0);
        for (size_t i = 0; i < image.Mips.size(); ++i) {
            std::memcpy(mipsData.data() + mipEntries[i].OffsetInMipsSection,
                        image.Mips[i].Pixels.data(),
                        static_cast<size_t>(mipEntries[i].SizeBytes));
        }

        const char domain[4] = { 'T', 'E', 'X', '2' };
        std::vector<SectionedBinaryWriter::SectionInput> sections;
        SectionedBinaryWriter::SectionInput metaSec;
        std::memcpy(metaSec.FourCC, "META", 4);
        metaSec.SchemaVersion = SchemaVersion;
        metaSec.Flags = KTDC_SECTION_MANDATORY;
        metaSec.Data = std::move(metaData);

        SectionedBinaryWriter::SectionInput mipsSec;
        std::memcpy(mipsSec.FourCC, "MIPS", 4);
        mipsSec.SchemaVersion = SchemaVersion;
        mipsSec.Flags = KTDC_SECTION_MANDATORY;
        mipsSec.Data = std::move(mipsData);

        sections.push_back(std::move(metaSec));
        sections.push_back(std::move(mipsSec));

        return SectionedBinaryWriter::Serialize(domain, productKey, sections, outBytes, 0, outError);
    }

    bool CookedTextureCodec::Deserialize(std::span<const uint8_t> bytes,
                                           std::shared_ptr<DecodedImage>& outImage,
                                           std::string* outError) {
        SectionedBinaryReader reader;
        if (!reader.Parse(bytes, "TEX2", outError)) {
            return false;
        }
        if (!reader.ValidateMandatorySections(outError)) {
            return false;
        }

        std::span<const uint8_t> metaPayload, mipsPayload;
        if (reader.ReadSection("META", SchemaVersion, metaPayload, outError) != SectionedBinaryReader::SectionReadStatus::Ok ||
            reader.ReadSection("MIPS", SchemaVersion, mipsPayload, outError) != SectionedBinaryReader::SectionReadStatus::Ok) {
            return false;
        }
        if (metaPayload.size() < sizeof(KiteTextureMetaHeaderV1)) {
            if (outError) *outError = "Truncated TEX2 META section";
            return false;
        }

        KiteTextureMetaHeaderV1 hdr{};
        std::memcpy(&hdr, metaPayload.data(), sizeof(KiteTextureMetaHeaderV1));
        const uint32_t depth0 = hdr.GetDepth();
        if (hdr.Version != SchemaVersion || hdr.Width == 0 || hdr.Height == 0 || depth0 > 256u || hdr.MipCount == 0 || hdr.MipCount > 32) {
            if (outError) *outError = "Invalid TEX2 META header values";
            return false;
        }
        if (!IsValidCookedPixelFormatValue(hdr.Format)) {
            if (outError) *outError = "Unsupported TEX2 CookedPixelFormat";
            return false;
        }
        const auto fmt = static_cast<CookedPixelFormat>(hdr.Format);
        if (fmt == CookedPixelFormat::BC6H_UFLOAT) {
            if (outError) *outError = "BC6H_UFLOAT is reserved and cannot be uploaded in M21";
            return false;
        }

        const size_t expectedMetaSize = sizeof(KiteTextureMetaHeaderV1) + static_cast<size_t>(hdr.MipCount) * sizeof(KiteTextureMipEntryV1);
        if (metaPayload.size() != expectedMetaSize) {
            if (outError) *outError = "TEX2 META section size mismatch for MipCount";
            return false;
        }

        auto image = std::make_shared<DecodedImage>();
        image->Format = fmt;
        image->HDR = (hdr.Flags & KITETEX_FLAG_HDR) != 0 || IsHDRFormat(fmt);
        image->IsVolume3D = ((hdr.Flags & KITETEX_FLAG_VOLUME_3D) != 0) || (depth0 > 1u);
        image->IsIESPhotometricLUT = (hdr.Flags & KITETEX_FLAG_IES_LUT) != 0;
        image->SourceChannels = hdr.SourceChannels;
        image->Options.SRGB = (hdr.Flags & KITETEX_FLAG_SRGB) != 0 || IsSRGBFormat(fmt);
        image->Options.FlipVertically = (hdr.Flags & KITETEX_FLAG_FLIP_VERTICALLY) != 0;
        image->Options.RenormalizeNormals = (hdr.Flags & KITETEX_FLAG_RENORMALIZE_NORMALS) != 0;
        image->Options.AlphaWeighted = (hdr.Flags & KITETEX_FLAG_ALPHA_WEIGHTED) != 0;
        image->Options.GenerateMips = (hdr.Flags & KITETEX_FLAG_GENERATE_MIPS) != 0 || hdr.MipCount > 1;
        image->Options.ForceFloat = image->HDR;
        image->Options.MaxResolution = hdr.MaxResolution;
        image->Mips.resize(hdr.MipCount);

        uint32_t expectedW = hdr.Width;
        uint32_t expectedH = hdr.Height;
        uint32_t expectedD = depth0;
        for (uint32_t i = 0; i < hdr.MipCount; ++i) {
            KiteTextureMipEntryV1 entry{};
            std::memcpy(&entry, metaPayload.data() + sizeof(KiteTextureMetaHeaderV1) + static_cast<size_t>(i) * sizeof(KiteTextureMipEntryV1),
                        sizeof(KiteTextureMipEntryV1));
            const uint32_t entryDepth = entry.GetDepth();
            if (entry.Width != expectedW || entry.Height != expectedH || entryDepth != expectedD) {
                if (outError) *outError = "Invalid mip dimensions inside TEX2 META";
                return false;
            }
            const uint32_t expectedRowPitch = ComputeRowPitchBytes(fmt, entry.Width);
            const uint64_t expectedSlice = ComputeSliceSizeBytes(fmt, entry.Width, entry.Height);
            const uint64_t expectedVolume = expectedSlice * static_cast<uint64_t>(expectedD);
            if (entry.RowPitchBytes != expectedRowPitch || entry.SizeBytes != expectedVolume) {
                if (outError) *outError = "TEX2 mip pitch/slice mismatch";
                return false;
            }
            if (entry.OffsetInMipsSection > mipsPayload.size() ||
                entry.SizeBytes > mipsPayload.size() - entry.OffsetInMipsSection) {
                if (outError) *outError = "TEX2 mip slice out of MIPS section bounds";
                return false;
            }

            ImageMipData mip;
            mip.Width = entry.Width;
            mip.Height = entry.Height;
            mip.Depth = entryDepth;
            mip.Pixels.resize(static_cast<size_t>(entry.SizeBytes));
            std::memcpy(mip.Pixels.data(), mipsPayload.data() + entry.OffsetInMipsSection, static_cast<size_t>(entry.SizeBytes));
            image->Mips[i] = std::move(mip);

            expectedW = (std::max)(1u, expectedW / 2u);
            expectedH = (std::max)(1u, expectedH / 2u);
            expectedD = (std::max)(1u, expectedD / 2u);
        }

        outImage = std::move(image);
        return true;
    }

    bool CookedTextureCodec::ReadStreamHeaderFromFile(const std::filesystem::path& virtualOrDiskPath,
                                                      CookedTextureStreamHeader& outHeader,
                                                      std::string* outError) {
        outHeader = {};
        if (outError) outError->clear();

        constexpr uint64_t kInitialPrefixBytes = sizeof(KTDCHeader) + 8ull * sizeof(KTDCSectionEntry);
        std::vector<uint8_t> prefix;
        if (!FileSystem::ReadFileRange(virtualOrDiskPath, 0ull, kInitialPrefixBytes, prefix, outError)) {
            return false;
        }
        if (prefix.size() < sizeof(KTDCHeader)) {
            if (outError) *outError = "CookedTexture prefix smaller than KTDCHeader";
            return false;
        }

        KTDCHeader initialHdr{};
        std::memcpy(&initialHdr, prefix.data(), sizeof(KTDCHeader));
        if (initialHdr.PayloadOffset64 > prefix.size() && initialHdr.SectionCount <= 1024u) {
            if (!FileSystem::ReadFileRange(virtualOrDiskPath, 0ull, initialHdr.PayloadOffset64, prefix, outError)) {
                return false;
            }
        }

        SectionedBinaryReader reader;
        if (!reader.ParseHeaderAndTable(prefix, "TEX2", outError)) {
            return false;
        }
        const KTDCSectionEntry* metaSec = reader.FindSection("META");
        const KTDCSectionEntry* mipsSec = reader.FindSection("MIPS");
        if (!metaSec || !mipsSec) {
            if (outError) *outError = "TEX2 container missing META or MIPS section";
            return false;
        }
        if (metaSec->SectionSchemaVersion != SchemaVersion || mipsSec->SectionSchemaVersion != SchemaVersion) {
            if (outError) *outError = "TEX2 section schema version mismatch";
            return false;
        }
        if (metaSec->Size64 < sizeof(KiteTextureMetaHeaderV1) || metaSec->Size64 > 65536ull) {
            if (outError) *outError = "TEX2 META section size out of bounds";
            return false;
        }

        std::vector<uint8_t> metaPayload;
        if (!FileSystem::ReadFileRange(virtualOrDiskPath, metaSec->Offset64, metaSec->Size64, metaPayload, outError)) {
            return false;
        }
        if (metaPayload.size() != metaSec->Size64) {
            if (outError) *outError = "Short read while reading TEX2 META section";
            return false;
        }
        if (PackageWriter::CalculateCRC32(metaPayload.data(), metaPayload.size()) != metaSec->SectionCRC32) {
            if (outError) *outError = "TEX2 META section CRC32 mismatch";
            return false;
        }

        KiteTextureMetaHeaderV1 hdr{};
        std::memcpy(&hdr, metaPayload.data(), sizeof(KiteTextureMetaHeaderV1));
        const uint32_t depth0 = hdr.GetDepth();
        if (hdr.Version != SchemaVersion || hdr.Width == 0u || hdr.Height == 0u || depth0 > 256u || hdr.MipCount == 0u || hdr.MipCount > 32u) {
            if (outError) *outError = "Invalid TEX2 META header values";
            return false;
        }
        if (!IsValidCookedPixelFormatValue(hdr.Format)) {
            if (outError) *outError = "Unsupported TEX2 CookedPixelFormat";
            return false;
        }
        const auto fmt = static_cast<CookedPixelFormat>(hdr.Format);
        if (fmt == CookedPixelFormat::BC6H_UFLOAT) {
            if (outError) *outError = "BC6H_UFLOAT is reserved and cannot be streamed in M36";
            return false;
        }
        const size_t expectedMetaSize = sizeof(KiteTextureMetaHeaderV1) + static_cast<size_t>(hdr.MipCount) * sizeof(KiteTextureMipEntryV1);
        if (metaPayload.size() != expectedMetaSize) {
            if (outError) *outError = "TEX2 META section size mismatch for MipCount";
            return false;
        }

        outHeader.Meta = hdr;
        outHeader.Mips.resize(hdr.MipCount);
        outHeader.MipsSectionFileOffset = mipsSec->Offset64;
        outHeader.MipsSectionSize = mipsSec->Size64;
        outHeader.ResidentTailMip = hdr.MipCount - 1u;

        bool foundTail = false;
        uint32_t expectedW = hdr.Width;
        uint32_t expectedH = hdr.Height;
        uint32_t expectedD = depth0;
        for (uint32_t i = 0; i < hdr.MipCount; ++i) {
            KiteTextureMipEntryV1 entry{};
            std::memcpy(&entry,
                        metaPayload.data() + sizeof(KiteTextureMetaHeaderV1) + static_cast<size_t>(i) * sizeof(KiteTextureMipEntryV1),
                        sizeof(KiteTextureMipEntryV1));
            if (entry.Width != expectedW || entry.Height != expectedH || entry.GetDepth() != expectedD) {
                if (outError) *outError = "Invalid mip dimensions inside TEX2 META";
                outHeader = {};
                return false;
            }
            const uint32_t expectedRowPitch = ComputeRowPitchBytes(fmt, entry.Width);
            const uint64_t expectedSlice = ComputeSliceSizeBytes(fmt, entry.Width, entry.Height);
            const uint64_t expectedVolume = expectedSlice * static_cast<uint64_t>(expectedD);
            if (entry.RowPitchBytes != expectedRowPitch || entry.SizeBytes != expectedVolume) {
                if (outError) *outError = "TEX2 mip pitch/slice mismatch";
                outHeader = {};
                return false;
            }
            if (entry.OffsetInMipsSection > mipsSec->Size64 ||
                entry.SizeBytes > mipsSec->Size64 - entry.OffsetInMipsSection) {
                if (outError) *outError = "TEX2 mip slice out of MIPS section bounds";
                outHeader = {};
                return false;
            }
            outHeader.Mips[i] = entry;
            if (!foundTail && (std::max)(entry.Width, entry.Height) <= 64u) {
                outHeader.ResidentTailMip = i;
                foundTail = true;
            }
            expectedW = (std::max)(1u, expectedW / 2u);
            expectedH = (std::max)(1u, expectedH / 2u);
            expectedD = (std::max)(1u, expectedD / 2u);
        }

        outHeader.Valid = true;
        return true;
    }

    bool CookedTextureCodec::ReadMipSliceFromFile(const std::filesystem::path& virtualOrDiskPath,
                                                  const CookedTextureStreamHeader& header,
                                                  uint32_t mipLevel,
                                                  std::vector<uint8_t>& outBytes,
                                                  std::string* outError) {
        outBytes.clear();
        if (outError) outError->clear();
        if (!header.Valid || mipLevel >= header.Mips.size()) {
            if (outError) *outError = "Invalid stream header or mip index out of range";
            return false;
        }
        const auto& entry = header.Mips[mipLevel];
        if (entry.SizeBytes == 0ull ||
            entry.OffsetInMipsSection > header.MipsSectionSize ||
            entry.SizeBytes > header.MipsSectionSize - entry.OffsetInMipsSection) {
            if (outError) *outError = "Requested mip slice exceeds MIPS section bounds";
            return false;
        }
        const uint64_t fileOffset = header.MipsSectionFileOffset + entry.OffsetInMipsSection;
        if (!FileSystem::ReadFileRange(virtualOrDiskPath, fileOffset, entry.SizeBytes, outBytes, outError)) {
            return false;
        }
        if (outBytes.size() != entry.SizeBytes) {
            outBytes.clear();
            if (outError) *outError = "Short read while reading cooked texture mip slice";
            return false;
        }
        return true;
    }

    bool TryLoadCookedTexture(const std::filesystem::path& authoredPath,
                              const ImageDecodeOptions& options,
                              ImageSourceData& outData,
                              std::string* outDerivedPath) {
        const auto manifest = CookManifest::GetMounted();
        if (!manifest) {
            return false;
        }
        const Package* pkg = FileSystem::GetMountedPackage();
        if (!pkg || !pkg->IsOpen()) {
            return false;
        }

        const std::string normRef = CookManifest::NormalizePathRelativeToAssets(authoredPath);
        if (normRef.empty()) {
            return false;
        }

        const CookManifestEntry* foundEntry = nullptr;
        if (options.UsageHint != ImageUsageHint::Auto) {
            const char* explicitTag = ImageUsageHintToString(options.UsageHint);
            if (explicitTag && explicitTag[0] != '\0') {
                foundEntry = manifest->FindTexture(normRef, explicitTag);
            }
        } else {
            const char* candidates[3]{ nullptr, nullptr, nullptr };
            size_t count = 0;
            if (options.ForceFloat) {
                candidates[count++] = "HDR";
            } else if (options.RenormalizeNormals) {
                candidates[count++] = "NormalMap";
                candidates[count++] = "Data_Linear";
            } else if (options.SRGB) {
                candidates[count++] = "Color_sRGB";
                candidates[count++] = "UI";
            } else {
                candidates[count++] = "Data_Linear";
                candidates[count++] = "NormalMap";
            }
            for (size_t i = 0; i < count && !foundEntry; ++i) {
                foundEntry = manifest->FindTexture(normRef, candidates[i]);
            }
        }

        if (!foundEntry) {
            return false;
        }

        const PackageEntry* pkgEntry = pkg->GetEntry(foundEntry->DerivedPath);
        if (!pkgEntry) {
            return false;
        }

        const uint64_t sourceGen = FileSystem::GetSourceGeneration();
        const std::string cacheKey = std::to_string(sourceGen) + ":" + foundEntry->DerivedPath + "|" +
            normRef + "|" + foundEntry->UsageTag + "|" + ImageInterpretationKey(options);

        static std::mutex mutex;
        struct CachedTex {
            ImageSourceData Data;
            uint64_t Used = 0;
        };
        static std::unordered_map<std::string, CachedTex> cache;
        static uint64_t clock = 0;

        {
            std::lock_guard<std::mutex> lock(mutex);
            if (auto it = cache.find(cacheKey); it != cache.end() && it->second.Data.Image) {
                it->second.Used = ++clock;
                outData = it->second.Data;
                if (outDerivedPath) *outDerivedPath = foundEntry->DerivedPath;
                return true;
            }
        }

        const std::vector<uint8_t> bytes = pkg->ReadEntry(*pkgEntry);
        if (bytes.empty()) {
            return false;
        }
        std::shared_ptr<DecodedImage> decoded;
        std::string err;
        if (!CookedTextureCodec::Deserialize(bytes, decoded, &err) || !decoded) {
            return false;
        }

        ImageSourceData data;
        data.SourceKey = "kitetex:" + foundEntry->DerivedPath;
        data.ImportKey = foundEntry->UsageTag + "|" + foundEntry->PixelFormat;
        data.Revision = ImageContentRevision(bytes);
        data.Image = decoded;
        data.UsedLastGood = false;
        data.RequestKey = cacheKey;
        data.SourcePath = foundEntry->DerivedPath;

        {
            std::lock_guard<std::mutex> lock(mutex);
            auto& slot = cache[cacheKey];
            slot.Data = data;
            slot.Used = ++clock;
            if (cache.size() > 256) {
                auto oldest = cache.end();
                for (auto it = cache.begin(); it != cache.end(); ++it) {
                    if (it->first != cacheKey && (oldest == cache.end() || it->second.Used < oldest->second.Used)) {
                        oldest = it;
                    }
                }
                if (oldest != cache.end()) cache.erase(oldest);
            }
        }

        outData = std::move(data);
        if (outDerivedPath) *outDerivedPath = foundEntry->DerivedPath;
        return true;
    }

} // namespace Kite
