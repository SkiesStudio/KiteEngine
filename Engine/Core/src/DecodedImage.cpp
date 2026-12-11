#include <Kite/DecodedImage.hpp>
#include <Kite/FileSystem.hpp>
#include <stb_image.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <unordered_map>

namespace Kite {
    const char* ImageUsageHintToString(ImageUsageHint hint) {
        switch (hint) {
            case ImageUsageHint::Color_sRGB:  return "Color_sRGB";
            case ImageUsageHint::NormalMap:   return "NormalMap";
            case ImageUsageHint::Data_Linear: return "Data_Linear";
            case ImageUsageHint::HDR:         return "HDR";
            case ImageUsageHint::UI:          return "UI";
            case ImageUsageHint::IES_LUT:     return "IES_LUT";
            case ImageUsageHint::ColorLUT_3D: return "ColorLUT_3D";
            default:                          return "";
        }
    }
    const char* CookedPixelFormatToString(CookedPixelFormat fmt) {
        switch (fmt) {
            case CookedPixelFormat::RGBA8_UNORM:  return "RGBA8_UNORM";
            case CookedPixelFormat::RGBA8_SRGB:   return "RGBA8_SRGB";
            case CookedPixelFormat::RGBA16_FLOAT: return "RGBA16_FLOAT";
            case CookedPixelFormat::RGBA32_FLOAT: return "RGBA32_FLOAT";
            case CookedPixelFormat::BC1_UNORM:    return "BC1_UNORM";
            case CookedPixelFormat::BC1_SRGB:     return "BC1_SRGB";
            case CookedPixelFormat::BC3_UNORM:    return "BC3_UNORM";
            case CookedPixelFormat::BC3_SRGB:     return "BC3_SRGB";
            case CookedPixelFormat::BC4_UNORM:    return "BC4_UNORM";
            case CookedPixelFormat::BC5_UNORM:    return "BC5_UNORM";
            case CookedPixelFormat::BC6H_UFLOAT:  return "BC6H_UFLOAT";
            case CookedPixelFormat::BC7_UNORM:    return "BC7_UNORM";
            case CookedPixelFormat::BC7_SRGB:     return "BC7_SRGB";
            default:                              return "Unknown";
        }
    }
    bool TryParseCookedPixelFormat(std::string_view name, CookedPixelFormat& outFormat) {
        for (uint8_t i = 0; i <= static_cast<uint8_t>(CookedPixelFormat::BC7_SRGB); ++i) {
            const auto fmt = static_cast<CookedPixelFormat>(i);
            if (name == CookedPixelFormatToString(fmt)) {
                outFormat = fmt;
                return true;
            }
        }
        return false;
    }
    bool IsBlockCompressedFormat(CookedPixelFormat fmt) {
        switch (fmt) {
            case CookedPixelFormat::BC1_UNORM:
            case CookedPixelFormat::BC1_SRGB:
            case CookedPixelFormat::BC3_UNORM:
            case CookedPixelFormat::BC3_SRGB:
            case CookedPixelFormat::BC4_UNORM:
            case CookedPixelFormat::BC5_UNORM:
            case CookedPixelFormat::BC6H_UFLOAT:
            case CookedPixelFormat::BC7_UNORM:
            case CookedPixelFormat::BC7_SRGB:
                return true;
            default:
                return false;
        }
    }
    bool IsSRGBFormat(CookedPixelFormat fmt) {
        switch (fmt) {
            case CookedPixelFormat::RGBA8_SRGB:
            case CookedPixelFormat::BC1_SRGB:
            case CookedPixelFormat::BC3_SRGB:
            case CookedPixelFormat::BC7_SRGB:
                return true;
            default:
                return false;
        }
    }
    bool IsHDRFormat(CookedPixelFormat fmt) {
        return fmt == CookedPixelFormat::RGBA16_FLOAT ||
               fmt == CookedPixelFormat::RGBA32_FLOAT ||
               fmt == CookedPixelFormat::BC6H_UFLOAT;
    }
    uint32_t GetFormatBlockDimension(CookedPixelFormat fmt) {
        return IsBlockCompressedFormat(fmt) ? 4u : 1u;
    }
    uint32_t GetFormatBlockBytes(CookedPixelFormat fmt) {
        switch (fmt) {
            case CookedPixelFormat::RGBA8_UNORM:
            case CookedPixelFormat::RGBA8_SRGB:   return 4u;
            case CookedPixelFormat::RGBA16_FLOAT: return 8u;
            case CookedPixelFormat::RGBA32_FLOAT: return 16u;
            case CookedPixelFormat::BC1_UNORM:
            case CookedPixelFormat::BC1_SRGB:
            case CookedPixelFormat::BC4_UNORM:    return 8u;
            case CookedPixelFormat::BC3_UNORM:
            case CookedPixelFormat::BC3_SRGB:
            case CookedPixelFormat::BC5_UNORM:
            case CookedPixelFormat::BC6H_UFLOAT:
            case CookedPixelFormat::BC7_UNORM:
            case CookedPixelFormat::BC7_SRGB:     return 16u;
            default:                              return 4u;
        }
    }
    uint32_t ComputeRowPitchBytes(CookedPixelFormat fmt, uint32_t width) {
        if (width == 0) return 0u;
        const uint32_t dim = GetFormatBlockDimension(fmt);
        const uint64_t blocksX = (static_cast<uint64_t>(width) + dim - 1u) / dim;
        return static_cast<uint32_t>(blocksX * GetFormatBlockBytes(fmt));
    }
    uint64_t ComputeSliceSizeBytes(CookedPixelFormat fmt, uint32_t width, uint32_t height) {
        if (width == 0 || height == 0) return 0ull;
        const uint32_t dim = GetFormatBlockDimension(fmt);
        const uint64_t blocksX = (static_cast<uint64_t>(width) + dim - 1u) / dim;
        const uint64_t blocksY = (static_cast<uint64_t>(height) + dim - 1u) / dim;
        return blocksX * blocksY * GetFormatBlockBytes(fmt);
    }
    uint16_t EncodeHalfFloat(float value) noexcept {
        uint32_t fBits = 0;
        std::memcpy(&fBits, &value, sizeof(fBits));
        const uint32_t sign = (fBits >> 16) & 0x8000u;
        const uint32_t absBits = fBits & 0x7FFFFFFFu;
        if (absBits > 0x7F800000u) {
            return static_cast<uint16_t>(sign | 0x7E00u | ((fBits & 0x007FFFFFu) >> 13)); // NaN
        }
        if (absBits >= 0x47800000u) {
            return static_cast<uint16_t>(sign | 0x7C00u); // Inf / clamp overflow
        }
        if (absBits < 0x38800000u) {
            if (absBits < 0x33000000u) return static_cast<uint16_t>(sign);
            const uint32_t exp = (absBits >> 23);
            const uint32_t mant = 0x00800000u | (absBits & 0x007FFFFFu);
            const uint32_t shift = 126u - exp;
            const uint32_t halfMant = (mant + (1u << (shift - 1u))) >> shift;
            return static_cast<uint16_t>(sign | halfMant);
        }
        const uint32_t rounded = absBits + 0xC8000FFFu;
        return static_cast<uint16_t>(sign | ((rounded + ((absBits >> 13) & 1u)) >> 13));
    }
    float DecodeHalfFloat(uint16_t half) noexcept {
        const uint32_t sign = static_cast<uint32_t>(half & 0x8000u) << 16;
        const uint32_t exp = (half >> 10) & 0x1Fu;
        const uint32_t mant = half & 0x03FFu;
        uint32_t outBits = 0;
        if (exp == 0u) {
            if (mant == 0u) {
                outBits = sign;
            } else {
                uint32_t m = mant;
                uint32_t e = 127u - 14u;
                while ((m & 0x0400u) == 0u) {
                    m <<= 1;
                    --e;
                }
                m &= 0x03FFu;
                outBits = sign | (e << 23) | (m << 13);
            }
        } else if (exp == 31u) {
            outBits = sign | 0x7F800000u | (mant << 13);
        } else {
            outBits = sign | ((exp + (127u - 15u)) << 23) | (mant << 13);
        }
        float f = 0.0f;
        std::memcpy(&f, &outBits, sizeof(f));
        return f;
    }

    uint64_t ImageContentRevision(std::span<const uint8_t> bytes) {
        uint64_t value = 14695981039346656037ull;
        for (auto byte : bytes) { value ^= byte; value *= 1099511628211ull; }
        return value;
    }
    bool ProbeImageInfo(std::span<const uint8_t> bytes, ImageInfo& outInfo, std::string* error) {
        outInfo = {};
        if (error) error->clear();
        if (bytes.empty() || bytes.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
            if (error) *error = "Empty or oversized image source";
            return false;
        }
        int width = 0, height = 0, channels = 0;
        const int size = static_cast<int>(bytes.size());
        if (stbi_info_from_memory(bytes.data(), size, &width, &height, &channels) == 0 ||
            width <= 0 || height <= 0) {
            if (error) {
                *error = stbi_failure_reason() ? stbi_failure_reason() : "Unsupported or corrupt image header";
            }
            return false;
        }
        outInfo.Width = static_cast<uint32_t>(width);
        outInfo.Height = static_cast<uint32_t>(height);
        outInfo.Channels = static_cast<uint32_t>(channels > 0 ? channels : 4);
        outInfo.HDR = stbi_is_hdr_from_memory(bytes.data(), size) != 0;
        return true;
    }
    namespace {
        const std::array<float, 256>& GetSRGBToLinearLUT() {
            static const std::array<float, 256> kTable = [] {
                std::array<float, 256> table{};
                for (size_t i = 0; i < table.size(); ++i) {
                    const double v = static_cast<double>(i) / 255.0;
                    table[i] = static_cast<float>(v <= 0.04045 ? (v / 12.92) : std::pow((v + 0.055) / 1.055, 2.4));
                }
                return table;
            }();
            return kTable;
        }

        inline uint8_t EncodeSRGBByte(float linearValue) noexcept {
            const float srgb = (linearValue <= 0.0031308f)
                ? (linearValue * 12.92f)
                : (1.055f * std::pow(linearValue, 1.0f / 2.4f) - 0.055f);
            return static_cast<uint8_t>((std::clamp)(std::lround(static_cast<double>(srgb) * 255.0), 0l, 255l));
        }

        inline uint8_t EncodeUnormByte(float value) noexcept {
            return static_cast<uint8_t>((std::clamp)(std::lround(static_cast<double>(value) * 255.0), 0l, 255l));
        }

        inline bool IsPowerOfTwo(uint32_t v) noexcept {
            return v > 0u && (v & (v - 1u)) == 0u;
        }

        void WriteNormalizedNormal(const float sum[3], uint8_t* dstBytes, float* dstLinear) noexcept {
            const float len = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
            const float invLen = (len > 1e-6f) ? (1.0f / len) : 0.0f;
            const float ux = (len > 1e-6f) ? (sum[0] * invLen) : 0.0f;
            const float uy = (len > 1e-6f) ? (sum[1] * invLen) : 0.0f;
            const float uz = (len > 1e-6f) ? (sum[2] * invLen) : 1.0f;
            dstBytes[0] = EncodeUnormByte(ux * 0.5f + 0.5f);
            dstBytes[1] = EncodeUnormByte(uy * 0.5f + 0.5f);
            dstBytes[2] = EncodeUnormByte(uz * 0.5f + 0.5f);
            dstBytes[3] = 255u;
            if (dstLinear) {
                dstLinear[0] = ux;
                dstLinear[1] = uy;
                dstLinear[2] = uz;
                dstLinear[3] = 1.0f;
            }
        }

        void WriteLinearColor(const float rgba[4], bool srgb, uint8_t* dstBytes, float* dstLinear) noexcept {
            if (dstLinear) {
                for (unsigned c = 0; c < 4u; ++c) dstLinear[c] = rgba[c];
            }
            if (srgb) {
                dstBytes[0] = EncodeSRGBByte(rgba[0]);
                dstBytes[1] = EncodeSRGBByte(rgba[1]);
                dstBytes[2] = EncodeSRGBByte(rgba[2]);
                dstBytes[3] = EncodeUnormByte(rgba[3]);
            } else {
                for (unsigned c = 0; c < 4u; ++c) dstBytes[c] = EncodeUnormByte(rgba[c]);
            }
        }
    } // namespace

    std::shared_ptr<const DecodedImage> DecodeImage(std::span<const uint8_t> bytes,
        const ImageDecodeOptions& options, std::string* error) {
        auto fail = [&](const char* reason) -> std::shared_ptr<const DecodedImage> { if (error) *error = reason; return {}; };
        if (error) error->clear();
        if (bytes.empty() || bytes.size() > static_cast<size_t>((std::numeric_limits<int>::max)())) return fail("Empty or oversized image source");
        stbi_set_flip_vertically_on_load_thread(options.FlipVertically);
        int width = 0, height = 0, channels = 0;
        const auto size = static_cast<int>(bytes.size());
        const bool hdr = options.ForceFloat || stbi_is_hdr_from_memory(bytes.data(), size) != 0;
        void* pixels = hdr ? static_cast<void*>(stbi_loadf_from_memory(bytes.data(), size, &width, &height, &channels, 4)) :
            static_cast<void*>(stbi_load_from_memory(bytes.data(), size, &width, &height, &channels, 4));
        if (!pixels) return fail(stbi_failure_reason() ? stbi_failure_reason() : "Image decoding failed");
        const auto release = std::unique_ptr<void, decltype(&stbi_image_free)>(pixels, stbi_image_free);
        if (width <= 0 || height <= 0 || static_cast<uint64_t>(width) * height > SIZE_MAX / (hdr ? 16u : 4u)) return fail("Invalid image dimensions");
        auto image = std::make_shared<DecodedImage>(); image->HDR = hdr; image->SourceChannels = channels; image->Options = options;
        image->Format = hdr ? CookedPixelFormat::RGBA32_FLOAT : (options.SRGB ? CookedPixelFormat::RGBA8_SRGB : CookedPixelFormat::RGBA8_UNORM);
        ImageMipData base{static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
        base.Pixels.resize(static_cast<size_t>(width) * height * image->BytesPerPixel());
        std::memcpy(base.Pixels.data(), pixels, base.Pixels.size());
        image->Mips.push_back(std::move(base));
        const bool resize = options.MaxResolution && (static_cast<uint32_t>(width) > options.MaxResolution || static_cast<uint32_t>(height) > options.MaxResolution);
        if (!options.GenerateMips && !options.AlphaWeighted && !resize) return image;
        // Fast 2x2 hierarchical mip chain + sRGB LUT for 8-bit power-of-two images without alpha-weighted bleed.
        if (!hdr && !options.ForceFloat && !options.AlphaWeighted &&
            (IsPowerOfTwo(static_cast<uint32_t>(width)) && IsPowerOfTwo(static_cast<uint32_t>(height)))) {
            const auto& srgbLut = GetSRGBToLinearLUT();
            const auto& srcBytes = image->Mips.front().Pixels;
            const uint32_t srcW = static_cast<uint32_t>(width);
            const uint32_t srcH = static_cast<uint32_t>(height);

            uint32_t firstW = srcW;
            uint32_t firstH = srcH;
            while (options.MaxResolution && (firstW > options.MaxResolution || firstH > options.MaxResolution) &&
                   (firstW > 1u || firstH > 1u)) {
                firstW = (std::max)(1u, firstW / 2u);
                firstH = (std::max)(1u, firstH / 2u);
            }

            std::vector<ImageMipData> levels;
            std::vector<float> curLinear;
            const size_t firstPixelCount = static_cast<size_t>(firstW) * firstH;
            const bool needLinearBuffer = options.GenerateMips && (firstW > 1u || firstH > 1u);

            if (firstW == srcW && firstH == srcH && !options.RenormalizeNormals) {
                if (needLinearBuffer) {
                    curLinear.resize(firstPixelCount * 4u);
                    if (options.SRGB) {
                        for (size_t i = 0; i < firstPixelCount; ++i) {
                            const size_t idx = i * 4u;
                            curLinear[idx + 0u] = srgbLut[srcBytes[idx + 0u]];
                            curLinear[idx + 1u] = srgbLut[srcBytes[idx + 1u]];
                            curLinear[idx + 2u] = srgbLut[srcBytes[idx + 2u]];
                            curLinear[idx + 3u] = static_cast<float>(srcBytes[idx + 3u]) * (1.0f / 255.0f);
                        }
                    } else {
                        for (size_t i = 0; i < firstPixelCount * 4u; ++i) {
                            curLinear[i] = static_cast<float>(srcBytes[i]) * (1.0f / 255.0f);
                        }
                    }
                }
                levels.push_back(std::move(image->Mips.front()));
            } else {
                ImageMipData firstMip{firstW, firstH};
                firstMip.Pixels.resize(firstPixelCount * 4u);
                if (needLinearBuffer) curLinear.resize(firstPixelCount * 4u);
                const uint32_t blockW = srcW / firstW;
                const uint32_t blockH = srcH / firstH;
                const float invCount = 1.0f / static_cast<float>(blockW * blockH);

                for (uint32_t y = 0; y < firstH; ++y) {
                    const uint32_t sy0 = y * blockH;
                    for (uint32_t x = 0; x < firstW; ++x) {
                        const uint32_t sx0 = x * blockW;
                        const size_t dstIdx = (static_cast<size_t>(y) * firstW + x) * 4u;
                        float* dstLin = needLinearBuffer ? (curLinear.data() + dstIdx) : nullptr;
                        if (options.RenormalizeNormals) {
                            float nsum[3]{};
                            for (uint32_t dy = 0; dy < blockH; ++dy) {
                                const size_t rowBase = (static_cast<size_t>(sy0 + dy) * srcW + sx0) * 4u;
                                for (uint32_t dx = 0; dx < blockW; ++dx) {
                                    const size_t sIdx = rowBase + dx * 4u;
                                    const float nx = static_cast<float>(srcBytes[sIdx + 0u]) * (2.0f / 255.0f) - 1.0f;
                                    const float ny = static_cast<float>(srcBytes[sIdx + 1u]) * (2.0f / 255.0f) - 1.0f;
                                    const float nz = std::sqrt((std::max)(0.0f, 1.0f - nx * nx - ny * ny));
                                    nsum[0] += nx;
                                    nsum[1] += ny;
                                    nsum[2] += nz;
                                }
                            }
                            WriteNormalizedNormal(nsum, firstMip.Pixels.data() + dstIdx, dstLin);
                        } else {
                            float rgba[4]{};
                            for (uint32_t dy = 0; dy < blockH; ++dy) {
                                const size_t rowBase = (static_cast<size_t>(sy0 + dy) * srcW + sx0) * 4u;
                                for (uint32_t dx = 0; dx < blockW; ++dx) {
                                    const size_t sIdx = rowBase + dx * 4u;
                                    if (options.SRGB) {
                                        rgba[0] += srgbLut[srcBytes[sIdx + 0u]];
                                        rgba[1] += srgbLut[srcBytes[sIdx + 1u]];
                                        rgba[2] += srgbLut[srcBytes[sIdx + 2u]];
                                    } else {
                                        rgba[0] += static_cast<float>(srcBytes[sIdx + 0u]) * (1.0f / 255.0f);
                                        rgba[1] += static_cast<float>(srcBytes[sIdx + 1u]) * (1.0f / 255.0f);
                                        rgba[2] += static_cast<float>(srcBytes[sIdx + 2u]) * (1.0f / 255.0f);
                                    }
                                    rgba[3] += static_cast<float>(srcBytes[sIdx + 3u]) * (1.0f / 255.0f);
                                }
                            }
                            for (unsigned c = 0; c < 4u; ++c) rgba[c] *= invCount;
                            WriteLinearColor(rgba, options.SRGB, firstMip.Pixels.data() + dstIdx, dstLin);
                        }
                    }
                }
                levels.push_back(std::move(firstMip));
            }

            if (options.GenerateMips) {
                uint32_t curW = firstW;
                uint32_t curH = firstH;
                std::vector<float> nextLinear;
                while (curW > 1u || curH > 1u) {
                    const uint32_t nextW = (std::max)(1u, curW / 2u);
                    const uint32_t nextH = (std::max)(1u, curH / 2u);
                    const uint32_t stepX = (curW == nextW) ? 1u : 2u;
                    const uint32_t stepY = (curH == nextH) ? 1u : 2u;
                    const float invStep = 1.0f / static_cast<float>(stepX * stepY);
                    const size_t nextPixels = static_cast<size_t>(nextW) * nextH;
                    ImageMipData mip{nextW, nextH};
                    mip.Pixels.resize(nextPixels * 4u);
                    const bool keepNextLinear = (nextW > 1u || nextH > 1u);
                    if (keepNextLinear) nextLinear.resize(nextPixels * 4u);

                    for (uint32_t y = 0; y < nextH; ++y) {
                        const uint32_t sy = y * stepY;
                        for (uint32_t x = 0; x < nextW; ++x) {
                            const uint32_t sx = x * stepX;
                            const size_t dstIdx = (static_cast<size_t>(y) * nextW + x) * 4u;
                            float accum[4]{};
                            for (uint32_t dy = 0; dy < stepY; ++dy) {
                                const size_t rowIdx = (static_cast<size_t>(sy + dy) * curW + sx) * 4u;
                                for (uint32_t dx = 0; dx < stepX; ++dx) {
                                    const size_t sIdx = rowIdx + dx * 4u;
                                    accum[0] += curLinear[sIdx + 0u];
                                    accum[1] += curLinear[sIdx + 1u];
                                    accum[2] += curLinear[sIdx + 2u];
                                    accum[3] += curLinear[sIdx + 3u];
                                }
                            }
                            float* dstLin = keepNextLinear ? (nextLinear.data() + dstIdx) : nullptr;
                            if (options.RenormalizeNormals) {
                                WriteNormalizedNormal(accum, mip.Pixels.data() + dstIdx, dstLin);
                            } else {
                                for (unsigned c = 0; c < 4u; ++c) accum[c] *= invStep;
                                WriteLinearColor(accum, options.SRGB, mip.Pixels.data() + dstIdx, dstLin);
                            }
                        }
                    }
                    levels.push_back(std::move(mip));
                    curW = nextW;
                    curH = nextH;
                    if (keepNextLinear) curLinear.swap(nextLinear);
                }
            }
            image->Mips = std::move(levels);
            return image;
        }

        const auto& srgbLut = GetSRGBToLinearLUT();
        const auto& source = image->Mips.front().Pixels;
        auto sample = [&](size_t index, unsigned channel) {
            if (hdr) { float value; std::memcpy(&value, source.data() + (index * 4 + channel) * sizeof(float), sizeof(value)); return static_cast<double>(value); }
            if (options.SRGB && channel < 3) return static_cast<double>(srgbLut[source[index * 4 + channel]]);
            return source[index * 4 + channel] / 255.0;
        };
        double transparent[3]{1, 1, 1}, totalAlpha = 0, sums[3]{};
        if (options.AlphaWeighted && !options.RenormalizeNormals) {
            for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i) {
                const auto alpha = sample(i, 3); totalAlpha += alpha;
                for (unsigned c = 0; c < 3; ++c) sums[c] += sample(i, c) * alpha;
            }
            if (totalAlpha > 0) for (unsigned c = 0; c < 3; ++c) transparent[c] = sums[c] / totalAlpha;
        }
        // Build from the original image to keep odd dimensions and transparent
        // glyph edges consistent across GL and native uploads.
        std::vector<ImageMipData> levels;
        for (uint32_t w = width, h = height;; w = (std::max)(1u, w / 2), h = (std::max)(1u, h / 2)) {
            if (options.MaxResolution && (w > options.MaxResolution || h > options.MaxResolution)) continue;
            ImageMipData mip{w, h}; mip.Pixels.resize(static_cast<size_t>(w) * h * image->BytesPerPixel());
            for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) {
                const uint32_t x0 = static_cast<uint64_t>(x) * width / w, x1 = static_cast<uint64_t>(x + 1) * width / w;
                const uint32_t y0 = static_cast<uint64_t>(y) * height / h, y1 = static_cast<uint64_t>(y + 1) * height / h;
                if (options.RenormalizeNormals && !hdr) {
                    double nsum[3]{};
                    for (uint32_t sy = y0; sy < y1; ++sy) for (uint32_t sx = x0; sx < x1; ++sx) {
                        const auto index = static_cast<size_t>(sy) * width + sx;
                        const double nx = sample(index, 0) * 2.0 - 1.0;
                        const double ny = sample(index, 1) * 2.0 - 1.0;
                        const double nz = std::sqrt((std::max)(0.0, 1.0 - nx * nx - ny * ny));
                        nsum[0] += nx; nsum[1] += ny; nsum[2] += nz;
                    }
                    const double len = std::sqrt(nsum[0] * nsum[0] + nsum[1] * nsum[1] + nsum[2] * nsum[2]);
                    const double invLen = (len > 1e-6) ? (1.0 / len) : 0.0;
                    const double ux = (len > 1e-6) ? (nsum[0] * invLen) : 0.0;
                    const double uy = (len > 1e-6) ? (nsum[1] * invLen) : 0.0;
                    const double uz = (len > 1e-6) ? (nsum[2] * invLen) : 1.0;
                    const auto dst = (static_cast<size_t>(y) * w + x) * 4;
                    mip.Pixels[dst + 0] = static_cast<uint8_t>((std::clamp)(std::lround((ux * 0.5 + 0.5) * 255.0), 0l, 255l));
                    mip.Pixels[dst + 1] = static_cast<uint8_t>((std::clamp)(std::lround((uy * 0.5 + 0.5) * 255.0), 0l, 255l));
                    mip.Pixels[dst + 2] = static_cast<uint8_t>((std::clamp)(std::lround((uz * 0.5 + 0.5) * 255.0), 0l, 255l));
                    mip.Pixels[dst + 3] = 255;
                    continue;
                }
                double rgba[4]{};
                for (uint32_t sy = y0; sy < y1; ++sy) for (uint32_t sx = x0; sx < x1; ++sx) {
                    const auto index = static_cast<size_t>(sy) * width + sx;
                    const auto alpha = sample(index, 3); rgba[3] += alpha;
                    for (unsigned c = 0; c < 3; ++c) rgba[c] += sample(index, c) * (options.AlphaWeighted ? alpha : 1.0);
                }
                const auto count = static_cast<double>(x1 - x0) * (y1 - y0), alpha = rgba[3];
                rgba[3] /= count;
                for (unsigned c = 0; c < 3; ++c) rgba[c] = options.AlphaWeighted ? (alpha > 0 ? rgba[c] / alpha : transparent[c]) : rgba[c] / count;
                for (unsigned c = 0; c < 4; ++c) {
                    const auto index = (static_cast<size_t>(y) * w + x) * 4 + c;
                    if (hdr) { const auto value = static_cast<float>(rgba[c]); std::memcpy(mip.Pixels.data() + index * sizeof(value), &value, sizeof(value)); }
                    else {
                        auto value = rgba[c];
                        if (options.SRGB && c < 3) value = value <= 0.0031308 ? value * 12.92 : 1.055 * std::pow(value, 1 / 2.4) - 0.055;
                        mip.Pixels[index] = static_cast<uint8_t>((std::clamp)(std::lround(value * 255), 0l, 255l));
                    }
                }
            }
            levels.push_back(std::move(mip));
            if (!options.GenerateMips || (w == 1 && h == 1)) break;
        }
        image->Mips = std::move(levels); return image;
    }
    std::string ImageInterpretationKey(const ImageDecodeOptions& options) {
        return std::to_string(options.FlipVertically) + ":" + std::to_string(options.SRGB) + ":" +
            std::to_string(options.GenerateMips) + ":" + std::to_string(options.AlphaWeighted) + ":" +
            std::to_string(options.ForceFloat) + ":" + std::to_string(options.RenormalizeNormals) + ":" +
            std::to_string(options.MaxResolution) + ":" + std::to_string(static_cast<uint32_t>(options.UsageHint));
    }
    ImageSourceData LoadRawImageSource(const std::filesystem::path& path, const ImageDecodeOptions& options) {
        static std::mutex mutex;
        struct Entry { ImageSourceData Data; uint64_t Used = 0; };
        static std::unordered_map<std::string, Entry> entries;
        static uint64_t clock = 0;
        const auto source = FileSystem::ResolveAssetPath(path);
        std::error_code error;
        auto canonical = std::filesystem::absolute(source, error).lexically_normal();
        if (error) canonical = source.lexically_normal();
        const auto sourceKey = std::to_string(FileSystem::GetSourceGeneration()) + ":" + canonical.generic_string();
        const auto key = sourceKey + "|" + ImageInterpretationKey(options);
        auto bytes = FileSystem::ReadBinaryFile(source);
        const auto revision = ImageContentRevision(bytes);
        {
            std::lock_guard lock(mutex);
            if (auto found = entries.find(key); found != entries.end()) {
                found->second.Used = ++clock;
                if (!bytes.empty() && found->second.Data.Image && found->second.Data.Revision == revision) {
                    return found->second.Data;
                }
            }
        }
        std::string failure;
        auto image = DecodeImage(bytes, options, &failure);
        std::lock_guard lock(mutex);
        auto& entry = entries[key];
        entry.Used = ++clock;
        if (image) {
            entry.Data = {sourceKey, {}, {}, revision, std::move(image), false};
            entry.Data.RequestKey = key;
            entry.Data.SourcePath = canonical;
        }
        auto result = entry.Data;
        if (result.SourceKey.empty()) result.SourceKey = sourceKey;
        result.RequestKey = key;
        result.SourcePath = canonical;
        if (!image && !failure.empty()) { result.Error = std::move(failure); result.UsedLastGood = result.Image != nullptr; }
        if (entries.size() > 256) {
            auto oldest = entries.end();
            for (auto it = entries.begin(); it != entries.end(); ++it) if (it->first != key && (oldest == entries.end() || it->second.Used < oldest->second.Used)) oldest = it;
            if (oldest != entries.end()) entries.erase(oldest);
        }
        return result;
    }

    bool DecodeImage16(std::span<const uint8_t> bytes,
                       uint32_t desiredChannels,
                       DecodedImage16& outImage,
                       std::string* error) {
        outImage = {};
        if (bytes.empty() || bytes.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
            if (error) *error = "Invalid or oversized 16-bit image buffer";
            return false;
        }
        if (desiredChannels > 4u) {
            if (error) *error = "Unsupported desired channel count for DecodeImage16";
            return false;
        }
        int width = 0;
        int height = 0;
        int channelsInFile = 0;
        stbi_us* decoded = stbi_load_16_from_memory(
            bytes.data(),
            static_cast<int>(bytes.size()),
            &width,
            &height,
            &channelsInFile,
            static_cast<int>(desiredChannels));
        if (!decoded || width <= 0 || height <= 0) {
            if (error) {
                const char* reason = stbi_failure_reason();
                *error = reason ? reason : "stbi_load_16_from_memory failed";
            }
            if (decoded) stbi_image_free(decoded);
            return false;
        }
        const uint32_t effectiveChannels = (desiredChannels >= 1u && desiredChannels <= 4u)
            ? desiredChannels
            : static_cast<uint32_t>(std::max(1, channelsInFile));
        const size_t sampleCount = static_cast<size_t>(width) * static_cast<size_t>(height) * effectiveChannels;
        outImage.Width = static_cast<uint32_t>(width);
        outImage.Height = static_cast<uint32_t>(height);
        outImage.Channels = effectiveChannels;
        outImage.Pixels.assign(decoded, decoded + sampleCount);
        stbi_image_free(decoded);
        return true;
    }
}
