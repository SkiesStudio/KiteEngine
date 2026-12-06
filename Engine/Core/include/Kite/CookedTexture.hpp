#pragma once
#include <Kite/Export.hpp>

#include <Kite/CryptoHash.hpp>
#include <Kite/DecodedImage.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    struct KiteTextureMetaHeaderV1 {
        uint32_t Version = 1;
        uint32_t Format = 0;         // CookedPixelFormat
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t MipCount = 0;
        uint32_t SourceChannels = 0;
        uint32_t Flags = 0;
        uint32_t MaxResolution = 0;
        uint32_t Reserved[2]{};

        uint32_t GetDepth() const { return Reserved[0] > 1u ? Reserved[0] : 1u; }
        void SetDepth(uint32_t depth) { Reserved[0] = (depth > 1u) ? depth : 0u; }
    };
    static_assert(sizeof(KiteTextureMetaHeaderV1) == 40, "KiteTextureMetaHeaderV1 must be 40 bytes");

    struct KiteTextureMipEntryV1 {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t RowPitchBytes = 0;
        uint32_t Reserved = 0;
        uint64_t OffsetInMipsSection = 0;
        uint64_t SizeBytes = 0;

        uint32_t GetDepth() const { return Reserved > 1u ? Reserved : 1u; }
    };
    static_assert(sizeof(KiteTextureMipEntryV1) == 32, "KiteTextureMipEntryV1 must be 32 bytes");

    enum KiteTextureFlags : uint32_t {
        KITETEX_FLAG_HDR = 1u << 0,
        KITETEX_FLAG_SRGB = 1u << 1,
        KITETEX_FLAG_FLIP_VERTICALLY = 1u << 2,
        KITETEX_FLAG_RENORMALIZE_NORMALS = 1u << 3,
        KITETEX_FLAG_ALPHA_WEIGHTED = 1u << 4,
        KITETEX_FLAG_GENERATE_MIPS = 1u << 5,
        KITETEX_FLAG_VOLUME_3D = 1u << 6,
        KITETEX_FLAG_IES_LUT = 1u << 7
    };

    struct CookedTextureStreamHeader {
        KiteTextureMetaHeaderV1 Meta{};
        std::vector<KiteTextureMipEntryV1> Mips;
        uint64_t MipsSectionFileOffset = 0;
        uint64_t MipsSectionSize = 0;
        uint32_t ResidentTailMip = 0;
        bool Valid = false;
    };

    // Binary .kitetex serializer/deserializer backed by 64-bit KTDC ("TEX2": META + MIPS).
    class CookedTextureCodec {
    public:
        static constexpr uint32_t SchemaVersion = 1;

        KITE_API static bool Serialize(const DecodedImage& image,
                              const SHA256Digest& productKey,
                              std::vector<uint8_t>& outBytes,
                              std::string* outError = nullptr);

        KITE_API static bool Deserialize(std::span<const uint8_t> bytes,
                                std::shared_ptr<DecodedImage>& outImage,
                                std::string* outError = nullptr);

        // Reads only KTDCHeader + META section via FileSystem::ReadFileRange (zero full-file read).
        KITE_API static bool ReadStreamHeaderFromFile(const std::filesystem::path& virtualOrDiskPath,
                                                      CookedTextureStreamHeader& outHeader,
                                                      std::string* outError = nullptr);

        // Reads a single mip payload slice via FileSystem::ReadFileRange into outBytes.
        KITE_API static bool ReadMipSliceFromFile(const std::filesystem::path& virtualOrDiskPath,
                                                  const CookedTextureStreamHeader& header,
                                                  uint32_t mipLevel,
                                                  std::vector<uint8_t>& outBytes,
                                                  std::string* outError = nullptr);
    };

    // Resolves an authored asset or raw path through the mounted CookManifest (if present).
    // Returns true only when a valid .kitetex entry exists in the mounted package for that usage.
    KITE_API bool TryLoadCookedTexture(const std::filesystem::path& authoredPath,
                                       const ImageDecodeOptions& options,
                                       ImageSourceData& outData,
                                       std::string* outDerivedPath = nullptr);

} // namespace Kite
