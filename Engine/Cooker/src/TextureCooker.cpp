#include <Kite/TextureCooker.hpp>
#include <Kite/ColorGradingLUT.hpp>
#include <Kite/CookManifest.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/IESProfile.hpp>
#include <Kite/Path.hpp>

#include <bc7enc.h>
#include <rgbcx.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <mutex>

namespace Kite {

    namespace {

        void EnsureEncodersInitialized() {
            static std::once_flag s_InitFlag;
            std::call_once(s_InitFlag, []() {
                rgbcx::init(rgbcx::bc1_approx_mode::cBC1Ideal);
                bc7enc_compress_block_init();
            });
        }

        std::string ToLowerAscii(std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            return s;
        }

        bool HasAnyTransparentAlpha(const DecodedImage& image) {
            if (image.Mips.empty() || image.Mips[0].Pixels.empty()) return false;
            const auto& px = image.Mips[0].Pixels;
            for (size_t i = 3; i < px.size(); i += 4) {
                if (px[i] < 254u) return true;
            }
            return false;
        }

        std::vector<uint8_t> EncodeBCnMip(const ImageMipData& mip,
                                          CookedPixelFormat targetFmt,
                                          bool highQualityBC7) {
            const uint32_t bx = (mip.Width + 3u) / 4u;
            const uint32_t by = (mip.Height + 3u) / 4u;
            const uint32_t blockBytes = GetFormatBlockBytes(targetFmt);
            std::vector<uint8_t> out(static_cast<size_t>(bx) * by * blockBytes, 0);

            bc7enc_compress_block_params bc7Params{};
            if (targetFmt == CookedPixelFormat::BC7_UNORM || targetFmt == CookedPixelFormat::BC7_SRGB) {
                bc7enc_compress_block_params_init(&bc7Params);
                if (!IsSRGBFormat(targetFmt)) {
                    bc7enc_compress_block_params_init_linear_weights(&bc7Params);
                } else {
                    bc7enc_compress_block_params_init_perceptual_weights(&bc7Params);
                }
                bc7Params.m_uber_level = highQualityBC7 ? 1u : 0u;
                bc7Params.m_max_partitions = highQualityBC7 ? 64u : 16u;
            }

            uint8_t tile[16 * 4]{};
            for (uint32_t byIdx = 0; byIdx < by; ++byIdx) {
                for (uint32_t bxIdx = 0; bxIdx < bx; ++bxIdx) {
                    for (uint32_t ty = 0; ty < 4u; ++ty) {
                        const uint32_t sy = (std::min)(byIdx * 4u + ty, mip.Height - 1u);
                        for (uint32_t tx = 0; tx < 4u; ++tx) {
                            const uint32_t sx = (std::min)(bxIdx * 4u + tx, mip.Width - 1u);
                            const size_t srcOff = (static_cast<size_t>(sy) * mip.Width + sx) * 4u;
                            const size_t dstOff = (static_cast<size_t>(ty) * 4u + tx) * 4u;
                            std::memcpy(tile + dstOff, mip.Pixels.data() + srcOff, 4u);
                        }
                    }

                    uint8_t* dstBlock = out.data() + (static_cast<size_t>(byIdx) * bx + bxIdx) * blockBytes;
                    switch (targetFmt) {
                        case CookedPixelFormat::BC1_UNORM:
                        case CookedPixelFormat::BC1_SRGB:
                            rgbcx::encode_bc1(10u, dstBlock, tile, true, false);
                            break;
                        case CookedPixelFormat::BC3_UNORM:
                        case CookedPixelFormat::BC3_SRGB:
                            rgbcx::encode_bc3(10u, dstBlock, tile);
                            break;
                        case CookedPixelFormat::BC4_UNORM:
                            rgbcx::encode_bc4(dstBlock, tile, 4u);
                            break;
                        case CookedPixelFormat::BC5_UNORM:
                            rgbcx::encode_bc5(dstBlock, tile, 0u, 1u, 4u);
                            break;
                        case CookedPixelFormat::BC7_UNORM:
                        case CookedPixelFormat::BC7_SRGB:
                            bc7enc_compress_block(dstBlock, tile, &bc7Params);
                            break;
                        default:
                            break;
                    }
                }
            }
            return out;
        }

    } // namespace

    SHA256Digest TextureCooker::ComputeTextureProductKey(const TextureCookRequest& request,
                                                         const SHA256Digest& sourceFileHash) {
        SHA256Hasher hasher;
        const auto mixTag = [&](std::string_view tag, std::string_view val) {
            const uint32_t tlen = static_cast<uint32_t>(tag.size());
            const uint32_t vlen = static_cast<uint32_t>(val.size());
            hasher.Update(&tlen, sizeof(tlen));
            hasher.Update(tag.data(), tag.size());
            hasher.Update(&vlen, sizeof(vlen));
            hasher.Update(val.data(), val.size());
        };
        const auto mixU32 = [&](std::string_view tag, uint32_t v) {
            mixTag(tag, "u32");
            hasher.Update(&v, sizeof(v));
        };
        const auto mixU64 = [&](std::string_view tag, uint64_t v) {
            mixTag(tag, "u64");
            hasher.Update(&v, sizeof(v));
        };

        mixU64("uuid", request.SourceUUID);
        mixTag("ref", CookManifest::NormalizeRef(request.AuthoredRef));
        mixTag("src", std::string_view(reinterpret_cast<const char*>(sourceFileHash.Bytes.data()), sourceFileHash.Bytes.size()));
        mixTag("prof", std::string_view(reinterpret_cast<const char*>(request.ProfileHash.Bytes.data()), request.ProfileHash.Bytes.size()));
        mixTag("usage", request.UsageTag);
        mixTag("comp", ToLowerAscii(request.CompressionHint));
        mixU32("mips", request.GenerateMips ? 1u : 0u);
        mixU32("flip", request.FlipVertically ? 1u : 0u);
        mixU32("alphaW", request.AlphaWeightedMips ? 1u : 0u);
        mixU32("descMax", request.DescriptorMaxResolution);
        mixU32("hqBc7", request.HighQualityBC7 ? 1u : 0u);
        mixU32("schema", ProducerSchemaVersion);
        mixU32("tool", ProducerToolVersion);
        return hasher.Finalize();
    }

    CookedPixelFormat TextureCooker::SelectTargetFormat(const std::string& usageTag,
                                                        const std::string& compressionHint,
                                                        const ProjectCookProfileConfig& profile,
                                                        uint32_t width,
                                                        uint32_t height,
                                                        uint32_t sourceChannels,
                                                        bool hasNonOpaqueAlpha,
                                                        bool isHDR) {
        const std::string usageLower = ToLowerAscii(usageTag);
        if (isHDR || usageLower == "hdr") {
            return CookedPixelFormat::RGBA16_FLOAT;
        }

        const bool srgb = (usageLower == "color_srgb" || usageLower == "ui" || usageLower.empty());
        const std::string policyLower = ToLowerAscii(profile.TextureCompressionPolicy);
        const std::string hintLower = ToLowerAscii(compressionHint);

        if (usageLower == "ui" ||
            policyLower == "uncompressed" ||
            hintLower == "none" || hintLower == "uncompressed" || hintLower == "rgba8" ||
            width < 4u || height < 4u || (width % 4u) != 0u || (height % 4u) != 0u) {
            return srgb ? CookedPixelFormat::RGBA8_SRGB : CookedPixelFormat::RGBA8_UNORM;
        }

        if (usageLower == "normalmap") {
            return CookedPixelFormat::BC5_UNORM;
        }

        if (usageLower == "data_linear") {
            if (hintLower == "bc4" || (hintLower.empty() && sourceChannels == 1u)) {
                return CookedPixelFormat::BC4_UNORM;
            }
            if (hintLower == "bc1") return CookedPixelFormat::BC1_UNORM;
            if (hintLower == "bc3") return CookedPixelFormat::BC3_UNORM;
            return CookedPixelFormat::BC7_UNORM;
        }

        // Color_sRGB
        if (hintLower == "bc1" && !hasNonOpaqueAlpha) return CookedPixelFormat::BC1_SRGB;
        if (hintLower == "bc3") return CookedPixelFormat::BC3_SRGB;
        if (hintLower == "bc4") return CookedPixelFormat::BC4_UNORM;
        if (hintLower == "bc5") return CookedPixelFormat::BC5_UNORM;
        return CookedPixelFormat::BC7_SRGB;
    }

    TextureCookResult TextureCooker::CookImageBytes(std::span<const uint8_t> rawImageBytes,
                                                    const TextureCookRequest& request,
                                                    const SHA256Digest* precomputedSourceHash) {
        TextureCookResult result;
        if (rawImageBytes.empty()) {
            result.ErrorMessage = "TEXTURE_EMPTY: raw image input is empty (" + request.AuthoredRef + ")";
            return result;
        }

        ImageInfo info{};
        std::string probeErr;
        if (!ProbeImageInfo(rawImageBytes, info, &probeErr)) {
            result.ErrorMessage = "TEXTURE_DECODE: " + request.AuthoredRef + ": " + probeErr;
            return result;
        }

        if (request.Profile.RejectOversizedTextures && request.Profile.MaxTextureResolution > 0u &&
            (info.Width > request.Profile.MaxTextureResolution || info.Height > request.Profile.MaxTextureResolution)) {
            result.ErrorMessage = "TEXTURE_OVERSIZED: '" + request.AuthoredRef + "' (" +
                std::to_string(info.Width) + "x" + std::to_string(info.Height) +
                ") exceeds MaxTextureResolution=" + std::to_string(request.Profile.MaxTextureResolution);
            return result;
        }

        uint32_t effectiveMaxRes = request.Profile.MaxTextureResolution;
        if (request.DescriptorMaxResolution > 0u) {
            effectiveMaxRes = effectiveMaxRes > 0u
                ? (std::min)(effectiveMaxRes, request.DescriptorMaxResolution)
                : request.DescriptorMaxResolution;
        }

        const std::string usageLower = ToLowerAscii(request.UsageTag);
        const bool isHDR = info.HDR || (usageLower == "hdr");

        ImageDecodeOptions decodeOpts{};
        decodeOpts.FlipVertically = isHDR ? false : request.FlipVertically;
        decodeOpts.SRGB = !isHDR && (usageLower == "color_srgb" || usageLower == "ui" || usageLower.empty());
        decodeOpts.GenerateMips = request.GenerateMips;
        decodeOpts.AlphaWeighted = request.AlphaWeightedMips;
        decodeOpts.ForceFloat = isHDR;
        decodeOpts.RenormalizeNormals = (!isHDR && usageLower == "normalmap");
        decodeOpts.MaxResolution = effectiveMaxRes;
        if (usageLower == "hdr") decodeOpts.UsageHint = ImageUsageHint::HDR;
        else if (usageLower == "normalmap") decodeOpts.UsageHint = ImageUsageHint::NormalMap;
        else if (usageLower == "data_linear") decodeOpts.UsageHint = ImageUsageHint::Data_Linear;
        else if (usageLower == "ui") decodeOpts.UsageHint = ImageUsageHint::UI;
        else decodeOpts.UsageHint = ImageUsageHint::Color_sRGB;

        std::string decodeErr;
        auto decoded = DecodeImage(rawImageBytes, decodeOpts, &decodeErr);
        if (!decoded || decoded->Mips.empty()) {
            result.ErrorMessage = "TEXTURE_DECODE: " + request.AuthoredRef + ": " + decodeErr;
            return result;
        }

        const uint32_t w0 = decoded->Mips[0].Width;
        const uint32_t h0 = decoded->Mips[0].Height;
        const SHA256Digest srcHash = precomputedSourceHash
            ? *precomputedSourceHash
            : SHA256Hasher::Compute(rawImageBytes.data(), rawImageBytes.size());

        TextureCookRequest effectiveReq = request;
        if (effectiveReq.ProfileHash == SHA256Digest{}) {
            SHA256Hasher ph;
            ph.Update(request.Profile.Name.data(), request.Profile.Name.size());
            ph.Update(&request.Profile.MaxTextureResolution, sizeof(request.Profile.MaxTextureResolution));
            ph.Update(request.Profile.TextureCompressionPolicy.data(), request.Profile.TextureCompressionPolicy.size());
            const uint8_t rej = request.Profile.RejectOversizedTextures ? 1u : 0u;
            ph.Update(&rej, sizeof(rej));
            effectiveReq.ProfileHash = ph.Finalize();
        }
        const SHA256Digest productKey = ComputeTextureProductKey(effectiveReq, srcHash);

        auto cooked = std::make_shared<DecodedImage>();
        cooked->SourceChannels = decoded->SourceChannels;
        cooked->Options = decodeOpts;

        if (isHDR) {
            cooked->HDR = true;
            cooked->Format = CookedPixelFormat::RGBA16_FLOAT;
            cooked->Mips.resize(decoded->Mips.size());
            for (size_t m = 0; m < decoded->Mips.size(); ++m) {
                const auto& srcMip = decoded->Mips[m];
                const size_t texelCount = static_cast<size_t>(srcMip.Width) * srcMip.Height;
                if (srcMip.Pixels.size() != texelCount * 16u) {
                    result.ErrorMessage = "TEXTURE_HDR_INVALID: unexpected float32 mip buffer size for '" + request.AuthoredRef + "'";
                    return result;
                }
                ImageMipData dstMip;
                dstMip.Width = srcMip.Width;
                dstMip.Height = srcMip.Height;
                dstMip.Pixels.resize(texelCount * 8u);
                for (size_t c = 0; c < texelCount * 4u; ++c) {
                    float val = 0.0f;
                    std::memcpy(&val, srcMip.Pixels.data() + c * 4u, sizeof(float));
                    if (!std::isfinite(val) || val < -1e-4f) {
                        result.ErrorMessage = "TEXTURE_HDR_INVALID: non-finite or negative pixel in HDR image '" + request.AuthoredRef + "'";
                        return result;
                    }
                    const float clamped = (std::clamp)(val, 0.0f, 65504.0f);
                    const uint16_t h16 = EncodeHalfFloat(clamped);
                    std::memcpy(dstMip.Pixels.data() + c * 2u, &h16, sizeof(uint16_t));
                }
                cooked->Mips[m] = std::move(dstMip);
            }
        } else {
            const bool hasAlpha = HasAnyTransparentAlpha(*decoded);
            const CookedPixelFormat targetFmt = SelectTargetFormat(
                request.UsageTag, request.CompressionHint, request.Profile,
                w0, h0, decoded->SourceChannels, hasAlpha, false);
            cooked->HDR = false;
            cooked->Format = targetFmt;
            cooked->Mips.resize(decoded->Mips.size());

            if (!IsBlockCompressedFormat(targetFmt)) {
                for (size_t m = 0; m < decoded->Mips.size(); ++m) {
                    cooked->Mips[m] = decoded->Mips[m];
                }
            } else {
                EnsureEncodersInitialized();
                for (size_t m = 0; m < decoded->Mips.size(); ++m) {
                    cooked->Mips[m].Width = decoded->Mips[m].Width;
                    cooked->Mips[m].Height = decoded->Mips[m].Height;
                    cooked->Mips[m].Pixels = EncodeBCnMip(decoded->Mips[m], targetFmt, request.HighQualityBC7);
                }
            }
        }

        std::string serErr;
        if (!CookedTextureCodec::Serialize(*cooked, productKey, result.KiteTexBytes, &serErr)) {
            result.ErrorMessage = "TEXTURE_SERIALIZE: " + request.AuthoredRef + ": " + serErr;
            return result;
        }

        const std::string hex16 = productKey.ToHex().substr(0, 16);
        result.Success = true;
        result.PixelFormat = cooked->EffectiveFormat();
        result.Width = w0;
        result.Height = h0;
        result.Depth = 1u;
        result.MipCount = static_cast<uint32_t>(cooked->Mips.size());
        result.SourceRevision = ImageContentRevision(rawImageBytes);
        result.ProductKey = productKey;
        result.DerivedPath = "derived/tex/" + hex16 + ".kitetex";
        return result;
    }

    TextureCookResult TextureCooker::CookIESBytes(std::span<const uint8_t> rawIESBytes,
                                                  const TextureCookRequest& request,
                                                  const SHA256Digest* precomputedSourceHash) {
        TextureCookResult result;
        if (rawIESBytes.empty()) {
            result.ErrorMessage = "IES_EMPTY: raw .ies input is empty (" + request.AuthoredRef + ")";
            return result;
        }

        IESProfileData profile{};
        std::string parseErr;
        const std::string_view text(reinterpret_cast<const char*>(rawIESBytes.data()), rawIESBytes.size());
        if (!ParseIESProfileText(text, profile, &parseErr)) {
            result.ErrorMessage = "IES_INVALID: " + request.AuthoredRef + ": " + parseErr;
            return result;
        }

        std::vector<uint16_t> halfRGBA;
        if (!BakeIESProfileToRGBA16F(profile, kCookedIESLUTWidth, kCookedIESLUTHeight, halfRGBA)) {
            result.ErrorMessage = "IES_BAKE_FAILED: " + request.AuthoredRef;
            return result;
        }

        const SHA256Digest srcHash = precomputedSourceHash
            ? *precomputedSourceHash
            : SHA256Hasher::Compute(rawIESBytes.data(), rawIESBytes.size());

        TextureCookRequest effectiveReq = request;
        effectiveReq.UsageTag = "IES_LUT";
        effectiveReq.GenerateMips = false;
        effectiveReq.FlipVertically = false;
        if (effectiveReq.ProfileHash == SHA256Digest{}) {
            SHA256Hasher ph;
            ph.Update(request.Profile.Name.data(), request.Profile.Name.size());
            ph.Update(&request.Profile.MaxTextureResolution, sizeof(request.Profile.MaxTextureResolution));
            ph.Update(request.Profile.TextureCompressionPolicy.data(), request.Profile.TextureCompressionPolicy.size());
            const uint8_t rej = request.Profile.RejectOversizedTextures ? 1u : 0u;
            ph.Update(&rej, sizeof(rej));
            effectiveReq.ProfileHash = ph.Finalize();
        }
        const SHA256Digest productKey = ComputeTextureProductKey(effectiveReq, srcHash);

        auto cooked = std::make_shared<DecodedImage>();
        cooked->HDR = true;
        cooked->IsIESPhotometricLUT = true;
        cooked->Format = CookedPixelFormat::RGBA16_FLOAT;
        cooked->SourceChannels = 4u;
        cooked->Options.ForceFloat = true;
        cooked->Options.UsageHint = ImageUsageHint::IES_LUT;
        cooked->Options.GenerateMips = false;

        ImageMipData mip;
        mip.Width = kCookedIESLUTWidth;
        mip.Height = kCookedIESLUTHeight;
        mip.Depth = 1u;
        mip.Pixels.resize(halfRGBA.size() * sizeof(uint16_t));
        std::memcpy(mip.Pixels.data(), halfRGBA.data(), mip.Pixels.size());
        cooked->Mips.push_back(std::move(mip));

        std::string serErr;
        if (!CookedTextureCodec::Serialize(*cooked, productKey, result.KiteTexBytes, &serErr)) {
            result.ErrorMessage = "IES_SERIALIZE: " + request.AuthoredRef + ": " + serErr;
            return result;
        }

        const std::string hex16 = productKey.ToHex().substr(0, 16);
        result.Success = true;
        result.PixelFormat = CookedPixelFormat::RGBA16_FLOAT;
        result.Width = kCookedIESLUTWidth;
        result.Height = kCookedIESLUTHeight;
        result.Depth = 1u;
        result.MipCount = 1u;
        result.SourceRevision = ImageContentRevision(rawIESBytes);
        result.ProductKey = productKey;
        result.DerivedPath = "derived/tex/" + hex16 + ".kitetex";
        return result;
    }

    TextureCookResult TextureCooker::CookCubeLUTBytes(std::span<const uint8_t> rawCubeBytes,
                                                      const TextureCookRequest& request,
                                                      const SHA256Digest* precomputedSourceHash) {
        TextureCookResult result;
        if (rawCubeBytes.empty()) {
            result.ErrorMessage = "LUT_EMPTY: raw .cube input is empty (" + request.AuthoredRef + ")";
            return result;
        }

        ColorGradingLUTData lut{};
        std::string parseErr;
        const std::string_view text(reinterpret_cast<const char*>(rawCubeBytes.data()), rawCubeBytes.size());
        if (!ParseCubeLUTText(text, lut, &parseErr)) {
            result.ErrorMessage = "LUT_INVALID: " + request.AuthoredRef + ": " + parseErr;
            return result;
        }

        std::vector<uint16_t> halfRGBA;
        if (!BakeColorGradingLUTToRGBA16F(lut, halfRGBA, kCookedColorLUTSize)) {
            result.ErrorMessage = "LUT_BAKE_FAILED: failed resampling .cube LUT to 32x32x32 RGBA16F (" + request.AuthoredRef + ")";
            return result;
        }

        const SHA256Digest srcHash = precomputedSourceHash
            ? *precomputedSourceHash
            : SHA256Hasher::Compute(rawCubeBytes.data(), rawCubeBytes.size());

        TextureCookRequest effectiveReq = request;
        effectiveReq.UsageTag = "ColorLUT_3D";
        effectiveReq.GenerateMips = false;
        effectiveReq.FlipVertically = false;
        if (effectiveReq.ProfileHash == SHA256Digest{}) {
            SHA256Hasher ph;
            ph.Update(request.Profile.Name.data(), request.Profile.Name.size());
            ph.Update(&request.Profile.MaxTextureResolution, sizeof(request.Profile.MaxTextureResolution));
            ph.Update(request.Profile.TextureCompressionPolicy.data(), request.Profile.TextureCompressionPolicy.size());
            const uint8_t rej = request.Profile.RejectOversizedTextures ? 1u : 0u;
            ph.Update(&rej, sizeof(rej));
            effectiveReq.ProfileHash = ph.Finalize();
        }
        const SHA256Digest productKey = ComputeTextureProductKey(effectiveReq, srcHash);

        auto cooked = std::make_shared<DecodedImage>();
        cooked->HDR = true;
        cooked->IsVolume3D = true;
        cooked->Format = CookedPixelFormat::RGBA16_FLOAT;
        cooked->SourceChannels = 4u;
        cooked->Options.ForceFloat = true;
        cooked->Options.UsageHint = ImageUsageHint::ColorLUT_3D;
        cooked->Options.GenerateMips = false;

        ImageMipData mip;
        mip.Width = kCookedColorLUTSize;
        mip.Height = kCookedColorLUTSize;
        mip.Depth = kCookedColorLUTSize;
        mip.Pixels.resize(halfRGBA.size() * sizeof(uint16_t));
        std::memcpy(mip.Pixels.data(), halfRGBA.data(), mip.Pixels.size());
        cooked->Mips.push_back(std::move(mip));

        std::string serErr;
        if (!CookedTextureCodec::Serialize(*cooked, productKey, result.KiteTexBytes, &serErr)) {
            result.ErrorMessage = "LUT_SERIALIZE: " + request.AuthoredRef + ": " + serErr;
            return result;
        }

        const std::string hex16 = productKey.ToHex().substr(0, 16);
        result.Success = true;
        result.PixelFormat = CookedPixelFormat::RGBA16_FLOAT;
        result.Width = kCookedColorLUTSize;
        result.Height = kCookedColorLUTSize;
        result.Depth = kCookedColorLUTSize;
        result.MipCount = 1u;
        result.SourceRevision = ImageContentRevision(rawCubeBytes);
        result.ProductKey = productKey;
        result.DerivedPath = "derived/tex/" + hex16 + ".kitetex";
        return result;
    }

    TextureCookResult TextureCooker::CookFile(const std::filesystem::path& filePath,
                                              const TextureCookRequest& request) {
        TextureCookResult result;
        const std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(filePath);
        if (bytes.empty()) {
            result.ErrorMessage = "TEXTURE_READ: failed reading image file '" + PathToUtf8(filePath) + "'";
            return result;
        }
        const std::string ext = ToLowerAscii(PathToUtf8(filePath.extension()));
        if (ext == ".ies") {
            return CookIESBytes(bytes, request);
        }
        if (ext == ".cube") {
            return CookCubeLUTBytes(bytes, request);
        }
        return CookImageBytes(bytes, request);
    }

} // namespace Kite
