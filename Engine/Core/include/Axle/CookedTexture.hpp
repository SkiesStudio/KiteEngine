#pragma once

#include <Axle/CryptoHash.hpp>
#include <Axle/DecodedImage.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Axle {

    struct AxleTextureMetaHeaderV1 {
        uint32_t Version = 1;
        uint32_t Format = 0;         // CookedPixelFormat
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t MipCount = 0;
        uint32_t SourceChannels = 0;
        uint32_t Flags = 0;
        uint32_t MaxResolution = 0;
        uint32_t Reserved[2]{};
    };
    static_assert(sizeof(AxleTextureMetaHeaderV1) == 40, "AxleTextureMetaHeaderV1 must be 40 bytes");

    struct AxleTextureMipEntryV1 {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t RowPitchBytes = 0;
        uint32_t Reserved = 0;
        uint64_t OffsetInMipsSection = 0;
        uint64_t SizeBytes = 0;
    };
    static_assert(sizeof(AxleTextureMipEntryV1) == 32, "AxleTextureMipEntryV1 must be 32 bytes");

    enum AxleTextureFlags : uint32_t {
        AXLETEX_FLAG_HDR = 1u << 0,
        AXLETEX_FLAG_SRGB = 1u << 1,
        AXLETEX_FLAG_FLIP_VERTICALLY = 1u << 2,
        AXLETEX_FLAG_RENORMALIZE_NORMALS = 1u << 3,
        AXLETEX_FLAG_ALPHA_WEIGHTED = 1u << 4,
        AXLETEX_FLAG_GENERATE_MIPS = 1u << 5
    };

    // Binary .axletex serializer/deserializer backed by 64-bit AXDC ("TEX2": META + MIPS).
    class CookedTextureCodec {
    public:
        static constexpr uint32_t SchemaVersion = 1;

        static bool Serialize(const DecodedImage& image,
                              const SHA256Digest& productKey,
                              std::vector<uint8_t>& outBytes,
                              std::string* outError = nullptr);

        static bool Deserialize(std::span<const uint8_t> bytes,
                                std::shared_ptr<DecodedImage>& outImage,
                                std::string* outError = nullptr);
    };

    // Resolves an authored asset or raw path through the mounted CookManifest (if present).
    // Returns true only when a valid .axletex entry exists in the mounted package for that usage.
    bool TryLoadCookedTexture(const std::filesystem::path& authoredPath,
                              const ImageDecodeOptions& options,
                              ImageSourceData& outData,
                              std::string* outDerivedPath = nullptr);

} // namespace Axle
