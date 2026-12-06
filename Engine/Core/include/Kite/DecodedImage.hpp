#pragma once
#include <Kite/Export.hpp>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>
#include <filesystem>

namespace Kite {
    enum class CookedPixelFormat : uint8_t {
        RGBA8_UNORM = 0,
        RGBA8_SRGB = 1,
        RGBA16_FLOAT = 2,
        RGBA32_FLOAT = 3,
        BC1_UNORM = 4,
        BC1_SRGB = 5,
        BC3_UNORM = 6,
        BC3_SRGB = 7,
        BC4_UNORM = 8,
        BC5_UNORM = 9,
        BC6H_UFLOAT = 10,
        BC7_UNORM = 11,
        BC7_SRGB = 12
    };

    enum class ImageUsageHint : uint8_t {
        Auto = 0,
        Color_sRGB = 1,
        NormalMap = 2,
        Data_Linear = 3,
        HDR = 4,
        UI = 5,
        IES_LUT = 6,
        ColorLUT_3D = 7
    };

    const char* ImageUsageHintToString(ImageUsageHint hint);
    KITE_API const char* CookedPixelFormatToString(CookedPixelFormat fmt);
    bool TryParseCookedPixelFormat(std::string_view name, CookedPixelFormat& outFormat);
    KITE_API bool IsBlockCompressedFormat(CookedPixelFormat fmt);
    KITE_API bool IsSRGBFormat(CookedPixelFormat fmt);
    bool IsHDRFormat(CookedPixelFormat fmt);
    uint32_t GetFormatBlockDimension(CookedPixelFormat fmt);
    KITE_API uint32_t GetFormatBlockBytes(CookedPixelFormat fmt);
    uint32_t ComputeRowPitchBytes(CookedPixelFormat fmt, uint32_t width);
    uint64_t ComputeSliceSizeBytes(CookedPixelFormat fmt, uint32_t width, uint32_t height);
    KITE_API uint16_t EncodeHalfFloat(float value) noexcept;
    float DecodeHalfFloat(uint16_t half) noexcept;

    struct ImageDecodeOptions {
        bool FlipVertically = false, SRGB = false, GenerateMips = false, AlphaWeighted = false;
        bool ForceFloat = false;
        bool RenormalizeNormals = false;
        uint32_t MaxResolution = 0;
        ImageUsageHint UsageHint = ImageUsageHint::Auto;
        bool operator==(const ImageDecodeOptions&) const = default;
    };
    struct ImageMipData {
        uint32_t Width = 0, Height = 0;
        std::vector<uint8_t> Pixels; // Uncompressed or BCn block-compressed payload; no GPU/context state.
        uint32_t Depth = 1;
    };
    struct DecodedImage {
        bool HDR = false;
        bool IsVolume3D = false;
        bool IsIESPhotometricLUT = false;
        CookedPixelFormat Format = CookedPixelFormat::RGBA8_UNORM;
        uint32_t SourceChannels = 0;
        ImageDecodeOptions Options;
        std::vector<ImageMipData> Mips;
        CookedPixelFormat EffectiveFormat() const {
            if (Format != CookedPixelFormat::RGBA8_UNORM) return Format;
            if (HDR) return CookedPixelFormat::RGBA32_FLOAT;
            return Options.SRGB ? CookedPixelFormat::RGBA8_SRGB : CookedPixelFormat::RGBA8_UNORM;
        }
        uint32_t BytesPerPixel() const {
            switch (EffectiveFormat()) {
                case CookedPixelFormat::RGBA16_FLOAT: return 8;
                case CookedPixelFormat::RGBA32_FLOAT: return 16;
                case CookedPixelFormat::RGBA8_UNORM:
                case CookedPixelFormat::RGBA8_SRGB:   return 4;
                default: return 0; // Block-compressed
            }
        }
    };
    KITE_API uint64_t ImageContentRevision(std::span<const uint8_t> bytes);
    std::string ImageInterpretationKey(const ImageDecodeOptions& options);
    struct ImageSourceData {
        std::string SourceKey, ImportKey, Error;
        uint64_t Revision = 0;
        std::shared_ptr<const DecodedImage> Image;
        bool UsedLastGood = false;
        std::string RequestKey;
        std::filesystem::path SourcePath;
    };
    struct ImageInfo {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t Channels = 0;
        bool HDR = false;
    };
    KITE_API bool ProbeImageInfo(std::span<const uint8_t> bytes, ImageInfo& outInfo, std::string* error = nullptr);
    struct DecodedImage16 {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint32_t Channels = 0;
        std::vector<uint16_t> Pixels;
    };
    KITE_API bool DecodeImage16(std::span<const uint8_t> bytes,
                                uint32_t desiredChannels,
                                DecodedImage16& outImage,
                                std::string* error = nullptr);
    ImageSourceData LoadRawImageSource(const std::filesystem::path& path, const ImageDecodeOptions& options = {});
    KITE_API std::shared_ptr<const DecodedImage> DecodeImage(std::span<const uint8_t> bytes,
        const ImageDecodeOptions& options = {}, std::string* error = nullptr);
}
