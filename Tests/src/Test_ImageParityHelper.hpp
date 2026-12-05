#pragma once

#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <system_error>
#include <vector>

namespace Kite::TestParity {

    enum class ParityPassKind {
        StaticDeterministic = 0,
        TemporalOrStochastic = 1
    };

    struct ImageParityMetrics {
        double PSNR = 0.0;
        double SSIM = 0.0;
        uint8_t MaxChannelDelta = 0;
        uint8_t P995ChannelDelta = 0;
        uint8_t P999ChannelDelta = 0;
        double MeanAbsError = 0.0;
        uint32_t Width = 0;
        uint32_t Height = 0;
    };

    struct ImageParityThresholds {
        double MinPSNR = 40.0;
        double MinSSIM = 0.985;
        uint8_t MaxTailDelta = 4u;
        double TailQuantile = 0.999;
    };

    inline ImageParityThresholds DefaultThresholds(ParityPassKind kind) noexcept {
        ImageParityThresholds t{};
        t.MinPSNR = 40.0;
        t.MinSSIM = 0.985;
        t.MaxTailDelta = 4u;
        t.TailQuantile = (kind == ParityPassKind::TemporalOrStochastic) ? 0.995 : 0.999;
        return t;
    }

    inline ImageParityMetrics ComputeImageParityRGBA8(const uint8_t* a,
                                                      const uint8_t* b,
                                                      uint32_t width,
                                                      uint32_t height) {
        ImageParityMetrics metrics{};
        metrics.Width = width;
        metrics.Height = height;
        if (!a || !b || width == 0u || height == 0u) {
            return metrics;
        }

        const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
        const size_t totalChannels = pixelCount * 3ull;
        std::array<uint64_t, 256> deltaHist{};
        double mseSum = 0.0;
        double maeSum = 0.0;

        for (size_t p = 0; p < pixelCount; ++p) {
            const size_t base = p * 4ull;
            for (size_t c = 0; c < 3ull; ++c) {
                const int va = static_cast<int>(a[base + c]);
                const int vb = static_cast<int>(b[base + c]);
                const uint32_t absDelta = static_cast<uint32_t>(va >= vb ? (va - vb) : (vb - va));
                deltaHist[std::min<uint32_t>(absDelta, 255u)] += 1ull;
                if (absDelta > metrics.MaxChannelDelta) {
                    metrics.MaxChannelDelta = static_cast<uint8_t>(std::min<uint32_t>(absDelta, 255u));
                }
                const double d = static_cast<double>(va - vb);
                mseSum += d * d;
                maeSum += static_cast<double>(absDelta);
            }
        }

        const double mse = mseSum / static_cast<double>(totalChannels);
        metrics.MeanAbsError = maeSum / static_cast<double>(totalChannels);
        metrics.PSNR = (mse <= 1e-12) ? 120.0 : (10.0 * std::log10((255.0 * 255.0) / mse));

        auto quantileFromHist = [&](double q) -> uint8_t {
            const uint64_t targetCount = static_cast<uint64_t>(
                std::ceil(q * static_cast<double>(totalChannels)));
            uint64_t accum = 0ull;
            for (uint32_t d = 0; d < 256u; ++d) {
                accum += deltaHist[d];
                if (accum >= std::max<uint64_t>(1ull, targetCount)) {
                    return static_cast<uint8_t>(d);
                }
            }
            return metrics.MaxChannelDelta;
        };
        metrics.P995ChannelDelta = quantileFromHist(0.995);
        metrics.P999ChannelDelta = quantileFromHist(0.999);

        // 8x8 windowed luminance SSIM (Rec.709 luma in [0, 255])
        constexpr double c1 = (0.01 * 255.0) * (0.01 * 255.0);
        constexpr double c2 = (0.03 * 255.0) * (0.03 * 255.0);
        auto lumaAt = [&](const uint8_t* buf, uint32_t x, uint32_t y) -> double {
            const size_t base = (static_cast<size_t>(y) * width + x) * 4ull;
            return 0.2126 * buf[base + 0u] + 0.7152 * buf[base + 1u] + 0.0722 * buf[base + 2u];
        };

        if (width < 8u || height < 8u) {
            double meanA = 0.0, meanB = 0.0;
            for (uint32_t y = 0; y < height; ++y) {
                for (uint32_t x = 0; x < width; ++x) {
                    meanA += lumaAt(a, x, y);
                    meanB += lumaAt(b, x, y);
                }
            }
            meanA /= static_cast<double>(pixelCount);
            meanB /= static_cast<double>(pixelCount);
            double varA = 0.0, varB = 0.0, cov = 0.0;
            for (uint32_t y = 0; y < height; ++y) {
                for (uint32_t x = 0; x < width; ++x) {
                    const double da = lumaAt(a, x, y) - meanA;
                    const double db = lumaAt(b, x, y) - meanB;
                    varA += da * da;
                    varB += db * db;
                    cov += da * db;
                }
            }
            varA /= static_cast<double>(pixelCount);
            varB /= static_cast<double>(pixelCount);
            cov /= static_cast<double>(pixelCount);
            const double num = (2.0 * meanA * meanB + c1) * (2.0 * cov + c2);
            const double den = (meanA * meanA + meanB * meanB + c1) * (varA + varB + c2);
            metrics.SSIM = (den > 0.0) ? (num / den) : 1.0;
            return metrics;
        }

        const uint32_t step = (width >= 64u && height >= 64u) ? 4u : 2u;
        double ssimSum = 0.0;
        uint64_t windowCount = 0ull;
        for (uint32_t y0 = 0; y0 + 8u <= height; y0 += step) {
            for (uint32_t x0 = 0; x0 + 8u <= width; x0 += step) {
                double sumA = 0.0, sumB = 0.0;
                double sumAA = 0.0, sumBB = 0.0, sumAB = 0.0;
                for (uint32_t dy = 0; dy < 8u; ++dy) {
                    for (uint32_t dx = 0; dx < 8u; ++dx) {
                        const double la = lumaAt(a, x0 + dx, y0 + dy);
                        const double lb = lumaAt(b, x0 + dx, y0 + dy);
                        sumA += la;
                        sumB += lb;
                        sumAA += la * la;
                        sumBB += lb * lb;
                        sumAB += la * lb;
                    }
                }
                constexpr double invN = 1.0 / 64.0;
                const double muA = sumA * invN;
                const double muB = sumB * invN;
                const double varA = std::max(0.0, sumAA * invN - muA * muA);
                const double varB = std::max(0.0, sumBB * invN - muB * muB);
                const double cov = sumAB * invN - muA * muB;
                const double num = (2.0 * muA * muB + c1) * (2.0 * cov + c2);
                const double den = (muA * muA + muB * muB + c1) * (varA + varB + c2);
                ssimSum += (den > 0.0) ? (num / den) : 1.0;
                windowCount += 1ull;
            }
        }
        metrics.SSIM = (windowCount > 0ull) ? (ssimSum / static_cast<double>(windowCount)) : 1.0;
        return metrics;
    }

    inline ImageParityMetrics ComputeImageParityRGBA8(const std::vector<uint8_t>& a,
                                                      const std::vector<uint8_t>& b,
                                                      uint32_t width,
                                                      uint32_t height) {
        const size_t expected = static_cast<size_t>(width) * static_cast<size_t>(height) * 4ull;
        if (a.size() < expected || b.size() < expected || expected == 0ull) {
            return {};
        }
        return ComputeImageParityRGBA8(a.data(), b.data(), width, height);
    }

    inline bool EvaluateParity(const ImageParityMetrics& metrics,
                               const ImageParityThresholds& thresholds) noexcept {
        if (metrics.Width == 0u || metrics.Height == 0u) {
            return false;
        }
        const uint8_t observedTail = (thresholds.TailQuantile <= 0.996)
            ? metrics.P995ChannelDelta
            : metrics.P999ChannelDelta;
        return metrics.PSNR >= thresholds.MinPSNR &&
               metrics.SSIM >= thresholds.MinSSIM &&
               observedTail <= thresholds.MaxTailDelta;
    }

    inline bool SaveParityDiffPNG(const std::filesystem::path& outputPath,
                                  const uint8_t* a,
                                  const uint8_t* b,
                                  uint32_t width,
                                  uint32_t height,
                                  uint32_t amplify = 8u) {
        if (!a || !b || width == 0u || height == 0u) {
            return false;
        }
        std::error_code ec;
        if (outputPath.has_parent_path()) {
            std::filesystem::create_directories(outputPath.parent_path(), ec);
        }

        const uint32_t outWidth = width * 3u;
        std::vector<uint8_t> strip(static_cast<size_t>(outWidth) * height * 4ull, 255u);
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const size_t srcBase = (static_cast<size_t>(y) * width + x) * 4ull;
                const size_t outA = (static_cast<size_t>(y) * outWidth + x) * 4ull;
                const size_t outB = (static_cast<size_t>(y) * outWidth + (width + x)) * 4ull;
                const size_t outD = (static_cast<size_t>(y) * outWidth + (width * 2u + x)) * 4ull;
                for (size_t c = 0; c < 3ull; ++c) {
                    const uint8_t va = a[srcBase + c];
                    const uint8_t vb = b[srcBase + c];
                    const uint32_t diff = static_cast<uint32_t>(va >= vb ? (va - vb) : (vb - va));
                    strip[outA + c] = va;
                    strip[outB + c] = vb;
                    strip[outD + c] = static_cast<uint8_t>(std::min<uint32_t>(255u, diff * std::max(1u, amplify)));
                }
            }
        }
        return stbi_write_png(outputPath.string().c_str(),
                              static_cast<int>(outWidth),
                              static_cast<int>(height),
                              4,
                              strip.data(),
                              static_cast<int>(outWidth * 4u)) != 0;
    }

} // namespace Kite::TestParity
