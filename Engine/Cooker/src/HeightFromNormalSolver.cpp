#include <Kite/HeightFromNormalSolver.hpp>

#include <Kite/AssetImportCommon.hpp>
#include <Kite/DecodedImage.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <numeric>
#include <vector>

namespace Kite::HeightSynthesis {
namespace {

    struct MultigridLevel {
        uint32_t W = 0u;
        uint32_t H = 0u;
        std::vector<float> U;
        std::vector<float> Rhs;
        std::vector<float> Tmp;
    };

    inline size_t WrapIdx(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
        const uint32_t wx = (x + w) % w;
        const uint32_t wy = (y + h) % h;
        return static_cast<size_t>(wy) * w + wx;
    }

    void SmoothRedBlackGS(MultigridLevel& lvl, int iterations) {
        const uint32_t w = lvl.W;
        const uint32_t h = lvl.H;
        if (w < 2u || h < 2u) return;

        for (int it = 0; it < iterations; ++it) {
            for (int color = 0; color < 2; ++color) {
                for (uint32_t y = 0u; y < h; ++y) {
                    const uint32_t ym = (y == 0u) ? (h - 1u) : (y - 1u);
                    const uint32_t yp = (y + 1u == h) ? 0u : (y + 1u);
                    const size_t row = static_cast<size_t>(y) * w;
                    const size_t rowM = static_cast<size_t>(ym) * w;
                    const size_t rowP = static_cast<size_t>(yp) * w;
                    uint32_t x = static_cast<uint32_t>((y + color) & 1u);
                    for (; x < w; x += 2u) {
                        const uint32_t xm = (x == 0u) ? (w - 1u) : (x - 1u);
                        const uint32_t xp = (x + 1u == w) ? 0u : (x + 1u);
                        const float sumNeighbors =
                            lvl.U[row + xm] + lvl.U[row + xp] +
                            lvl.U[rowM + x] + lvl.U[rowP + x];
                        lvl.U[row + x] = 0.25f * (sumNeighbors - lvl.Rhs[row + x]);
                    }
                }
            }
        }
    }

    void ComputeResidualAndRestrict(MultigridLevel& fine, MultigridLevel& coarse) {
        const uint32_t fw = fine.W;
        const uint32_t fh = fine.H;
        fine.Tmp.resize(static_cast<size_t>(fw) * fh);
        for (uint32_t y = 0u; y < fh; ++y) {
            const uint32_t ym = (y == 0u) ? (fh - 1u) : (y - 1u);
            const uint32_t yp = (y + 1u == fh) ? 0u : (y + 1u);
            const size_t row = static_cast<size_t>(y) * fw;
            const size_t rowM = static_cast<size_t>(ym) * fw;
            const size_t rowP = static_cast<size_t>(yp) * fw;
            for (uint32_t x = 0u; x < fw; ++x) {
                const uint32_t xm = (x == 0u) ? (fw - 1u) : (x - 1u);
                const uint32_t xp = (x + 1u == fw) ? 0u : (x + 1u);
                const float lap = fine.U[row + xm] + fine.U[row + xp] +
                                  fine.U[rowM + x] + fine.U[rowP + x] - 4.0f * fine.U[row + x];
                fine.Tmp[row + x] = fine.Rhs[row + x] - lap;
            }
        }

        const uint32_t cw = coarse.W;
        const uint32_t ch = coarse.H;
        std::fill(coarse.U.begin(), coarse.U.end(), 0.0f);
        double rhsSum = 0.0;
        for (uint32_t cy = 0u; cy < ch; ++cy) {
            const uint32_t fy0 = std::min(fh - 1u, cy * 2u);
            const uint32_t fy1 = std::min(fh - 1u, fy0 + 1u);
            for (uint32_t cx = 0u; cx < cw; ++cx) {
                const uint32_t fx0 = std::min(fw - 1u, cx * 2u);
                const uint32_t fx1 = std::min(fw - 1u, fx0 + 1u);
                // 4 * avg_2x2 equals the sum of the four fine residuals for h_c = 2 * h_f.
                const float val = fine.Tmp[static_cast<size_t>(fy0) * fw + fx0] +
                                  fine.Tmp[static_cast<size_t>(fy0) * fw + fx1] +
                                  fine.Tmp[static_cast<size_t>(fy1) * fw + fx0] +
                                  fine.Tmp[static_cast<size_t>(fy1) * fw + fx1];
                coarse.Rhs[static_cast<size_t>(cy) * cw + cx] = val;
                rhsSum += val;
            }
        }
        const float rhsMean = static_cast<float>(rhsSum / static_cast<double>(cw) / static_cast<double>(ch));
        for (float& v : coarse.Rhs) v -= rhsMean;
    }

    void ProlongateAddBilinear(const MultigridLevel& coarse, MultigridLevel& fine) {
        const uint32_t fw = fine.W;
        const uint32_t fh = fine.H;
        const uint32_t cw = coarse.W;
        const uint32_t ch = coarse.H;
        const float sx = static_cast<float>(cw) / static_cast<float>(fw);
        const float sy = static_cast<float>(ch) / static_cast<float>(fh);

        for (uint32_t y = 0u; y < fh; ++y) {
            const float gy = (static_cast<float>(y) + 0.5f) * sy - 0.5f;
            const int y0i = static_cast<int>(std::floor(gy));
            const float ty = gy - static_cast<float>(y0i);
            const uint32_t y0 = static_cast<uint32_t>((y0i % static_cast<int>(ch) + static_cast<int>(ch)) % static_cast<int>(ch));
            const uint32_t y1 = (y0 + 1u) % ch;
            for (uint32_t x = 0u; x < fw; ++x) {
                const float gx = (static_cast<float>(x) + 0.5f) * sx - 0.5f;
                const int x0i = static_cast<int>(std::floor(gx));
                const float tx = gx - static_cast<float>(x0i);
                const uint32_t x0 = static_cast<uint32_t>((x0i % static_cast<int>(cw) + static_cast<int>(cw)) % static_cast<int>(cw));
                const uint32_t x1 = (x0 + 1u) % cw;
                const float c00 = coarse.U[static_cast<size_t>(y0) * cw + x0];
                const float c10 = coarse.U[static_cast<size_t>(y0) * cw + x1];
                const float c01 = coarse.U[static_cast<size_t>(y1) * cw + x0];
                const float c11 = coarse.U[static_cast<size_t>(y1) * cw + x1];
                const float interp = (c00 * (1.0f - tx) + c10 * tx) * (1.0f - ty) +
                                     (c01 * (1.0f - tx) + c11 * tx) * ty;
                fine.U[static_cast<size_t>(y) * fw + x] += interp;
            }
        }
    }

    void VCycle(std::vector<MultigridLevel>& levels, size_t idx) {
        if (idx + 1u >= levels.size()) {
            SmoothRedBlackGS(levels[idx], 24);
            return;
        }
        SmoothRedBlackGS(levels[idx], 3);
        ComputeResidualAndRestrict(levels[idx], levels[idx + 1u]);
        VCycle(levels, idx + 1u);
        ProlongateAddBilinear(levels[idx + 1u], levels[idx]);
        SmoothRedBlackGS(levels[idx], 3);
    }

    void RemoveMean(std::vector<float>& values) {
        if (values.empty()) return;
        double sum = 0.0;
        for (float v : values) sum += v;
        const float mean = static_cast<float>(sum / static_cast<double>(values.size()));
        for (float& v : values) v -= mean;
    }

    float ComputePearsonCorrelationWithAO(
        std::span<const float> field,
        uint32_t w,
        uint32_t h,
        std::span<const uint8_t> aoRGBA,
        uint32_t aoW,
        uint32_t aoH,
        float& outAoStdDev) {
        outAoStdDev = 0.0f;
        if (w == 0u || h == 0u || aoW == 0u || aoH == 0u ||
            field.size() < static_cast<size_t>(w) * h ||
            aoRGBA.size() < static_cast<size_t>(aoW) * aoH * 4u) {
            return 0.0f;
        }
        const size_t n = static_cast<size_t>(w) * h;
        double sumH = 0.0, sumA = 0.0;
        std::vector<float> aoSampled(n);
        for (uint32_t y = 0u; y < h; ++y) {
            const uint32_t ay = static_cast<uint32_t>((static_cast<uint64_t>(y) * aoH) / h);
            for (uint32_t x = 0u; x < w; ++x) {
                const uint32_t ax = static_cast<uint32_t>((static_cast<uint64_t>(x) * aoW) / w);
                const float ao = static_cast<float>(aoRGBA[(static_cast<size_t>(ay) * aoW + ax) * 4u]) / 255.0f;
                const size_t i = static_cast<size_t>(y) * w + x;
                aoSampled[i] = ao;
                sumH += field[i];
                sumA += ao;
            }
        }
        const float meanH = static_cast<float>(sumH / static_cast<double>(n));
        const float meanA = static_cast<float>(sumA / static_cast<double>(n));
        double cov = 0.0, varH = 0.0, varA = 0.0;
        for (size_t i = 0u; i < n; ++i) {
            const float dh = field[i] - meanH;
            const float da = aoSampled[i] - meanA;
            cov += dh * da;
            varH += dh * dh;
            varA += da * da;
        }
        outAoStdDev = static_cast<float>(std::sqrt(varA / static_cast<double>(n)));
        const double denom = std::sqrt(varH * varA);
        return (denom > 1e-12) ? static_cast<float>(cov / denom) : 0.0f;
    }

    bool LoadDecodedRGBA8(const std::filesystem::path& path,
                          uint32_t maxResolution,
                          bool srgb,
                          uint32_t& outW,
                          uint32_t& outH,
                          std::vector<uint8_t>& outPixels,
                          std::string& outError) {
        const auto bytes = FileSystem::ReadBinaryFile(path);
        if (bytes.empty()) {
            outError = "Failed reading image file: " + PathToUtf8(path);
            return false;
        }
        ImageDecodeOptions opts{};
        opts.MaxResolution = maxResolution;
        opts.SRGB = srgb;
        opts.RenormalizeNormals = false;
        opts.UsageHint = ImageUsageHint::Data_Linear;
        std::string decErr;
        const auto decoded = DecodeImage(bytes, opts, &decErr);
        if (!decoded || decoded->Mips.empty() || decoded->HDR) {
            outError = "Failed decoding LDR image '" + PathToUtf8(path) + "': " + decErr;
            return false;
        }
        const auto& mip0 = decoded->Mips.front();
        outW = mip0.Width;
        outH = mip0.Height;
        outPixels = mip0.Pixels;
        return outW > 0u && outH > 0u && outPixels.size() >= static_cast<size_t>(outW) * outH * 4u;
    }

    bool TryParseJsonFloatAfterKey(std::string_view text, std::string_view key, float& outValue) {
        std::string quotedKey = "\"";
        quotedKey.append(key);
        quotedKey.push_back('"');
        size_t pos = 0u;
        while ((pos = text.find(quotedKey, pos)) != std::string_view::npos) {
            pos += quotedKey.size();
            while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
            if (pos >= text.size() || text[pos] != ':') continue;
            ++pos;
            while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
            size_t end = pos;
            while (end < text.size()) {
                const unsigned char ch = static_cast<unsigned char>(text[end]);
                if (std::isdigit(ch) || ch == '-' || ch == '+' || ch == '.' || ch == 'e' || ch == 'E') {
                    ++end;
                } else {
                    break;
                }
            }
            if (end > pos) {
                try {
                    const float val = std::stof(std::string(text.substr(pos, end - pos)));
                    if (std::isfinite(val)) {
                        outValue = val;
                        return true;
                    }
                } catch (...) {}
            }
        }
        return false;
    }

    bool TryParseJsonStringAfterKey(std::string_view text, std::string_view key, std::string& outValue) {
        std::string quotedKey = "\"";
        quotedKey.append(key);
        quotedKey.push_back('"');
        size_t pos = 0u;
        while ((pos = text.find(quotedKey, pos)) != std::string_view::npos) {
            pos += quotedKey.size();
            while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
            if (pos >= text.size() || text[pos] != ':') continue;
            ++pos;
            while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
            if (pos >= text.size() || text[pos] != '"') continue;
            ++pos;
            const size_t end = text.find('"', pos);
            if (end != std::string_view::npos) {
                outValue.assign(text.substr(pos, end - pos));
                return true;
            }
        }
        return false;
    }

    bool TryParseJsonBoolAfterKey(std::string_view text, std::string_view key, bool& outValue) {
        std::string quotedKey = "\"";
        quotedKey.append(key);
        quotedKey.push_back('"');
        size_t pos = 0u;
        while ((pos = text.find(quotedKey, pos)) != std::string_view::npos) {
            pos += quotedKey.size();
            while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
            if (pos >= text.size() || text[pos] != ':') continue;
            ++pos;
            while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
            if (text.substr(pos).starts_with("true")) { outValue = true; return true; }
            if (text.substr(pos).starts_with("false")) { outValue = false; return true; }
        }
        return false;
    }

    float UnitFactor(std::string unit) {
        unit = AssetImportCommon::ToLowerAscii(unit);
        if (unit == "cm" || unit == "centimeters") return 0.01f;
        if (unit == "mm" || unit == "millimeters") return 0.001f;
        if (unit == "m" || unit == "meters" || unit == "meter") return 1.0f;
        return 0.0f;
    }

    bool TryParsePhysicalSizeMeters(std::string raw, std::string unit, float& x, float& y) {
        raw = AssetImportCommon::ToLowerAscii(raw);
        std::erase_if(raw, [](unsigned char c) { return std::isspace(c); });
        const auto split = raw.find('x');
        auto parse = [](const std::string& dim, float& number, std::string& suffix) {
            size_t end = 0;
            try { number = std::stof(dim, &end); } catch (...) { return false; }
            suffix = dim.substr(end);
            return std::isfinite(number) && number > 0;
        };
        float a, b;
        std::string u, v;
        if (!parse(raw.substr(0, split), a, u) ||
            !parse(split == std::string::npos ? raw : raw.substr(split + 1), b, v)) return false;
        if (unit.empty()) unit = !v.empty() ? v : (!u.empty() ? u : "m");
        a *= UnitFactor(u.empty() ? unit : u);
        b *= UnitFactor(v.empty() ? unit : v);
        if (a <= 0 || b <= 0) return false;
        x = a;
        y = b;
        return true;
    }

} // namespace

    bool GenerateHeightFieldFromNormalRGBA8(
        uint32_t width,
        uint32_t height,
        std::span<const uint8_t> normalRGBA,
        std::span<const uint8_t> optionalAoRGBA,
        uint32_t aoWidth,
        uint32_t aoHeight,
        std::vector<uint8_t>& outHeightLuma,
        std::string& outError,
        const HeightFromNormalOptions& options) {
        outError.clear();
        if (width < 2u || height < 2u || normalRGBA.size() < static_cast<size_t>(width) * height * 4u) {
            outError = "Normal map must be at least 2x2 RGBA8 for Poisson height synthesis";
            return false;
        }

        const size_t n = static_cast<size_t>(width) * height;
        std::vector<float> gx(n, 0.0f);
        std::vector<float> gy(n, 0.0f);
        const float ySign = options.InvertY ? -1.0f : 1.0f;

        for (size_t i = 0u; i < n; ++i) {
            const float nx = (static_cast<float>(normalRGBA[i * 4u + 0u]) / 255.0f) * 2.0f - 1.0f;
            const float ny = ((static_cast<float>(normalRGBA[i * 4u + 1u]) / 255.0f) * 2.0f - 1.0f) * ySign;
            float nz = (static_cast<float>(normalRGBA[i * 4u + 2u]) / 255.0f) * 2.0f - 1.0f;
            if (nz < 0.05f) {
                nz = std::sqrt(std::max(1.0f - nx * nx - ny * ny, 0.0025f));
            }
            nz = std::max(nz, 0.12f);
            gx[i] = std::clamp(-nx / nz, -8.0f, 8.0f);
            gy[i] = std::clamp(ny / nz, -8.0f, 8.0f);
        }

        std::vector<MultigridLevel> levels;
        {
            MultigridLevel top{};
            top.W = width;
            top.H = height;
            top.U.assign(n, 0.0f);
            top.Rhs.assign(n, 0.0f);

            double sumRhs = 0.0;
            for (uint32_t y = 0u; y < height; ++y) {
                const uint32_t ym = (y == 0u) ? (height - 1u) : (y - 1u);
                for (uint32_t x = 0u; x < width; ++x) {
                    const uint32_t xm = (x == 0u) ? (width - 1u) : (x - 1u);
                    const size_t idx = static_cast<size_t>(y) * width + x;
                    const float div = (gx[idx] - gx[static_cast<size_t>(y) * width + xm]) +
                                      (gy[idx] - gy[static_cast<size_t>(ym) * width + x]);
                    top.Rhs[idx] = div;
                    sumRhs += div;
                }
            }
            const float meanRhs = static_cast<float>(sumRhs / static_cast<double>(n));
            for (float& v : top.Rhs) v -= meanRhs;
            levels.push_back(std::move(top));
        }

        while (levels.back().W >= 8u && levels.back().H >= 8u) {
            const uint32_t cw = std::max(4u, (levels.back().W + 1u) / 2u);
            const uint32_t ch = std::max(4u, (levels.back().H + 1u) / 2u);
            if (cw == levels.back().W && ch == levels.back().H) break;
            MultigridLevel coarse{};
            coarse.W = cw;
            coarse.H = ch;
            coarse.U.assign(static_cast<size_t>(cw) * ch, 0.0f);
            coarse.Rhs.assign(static_cast<size_t>(cw) * ch, 0.0f);
            levels.push_back(std::move(coarse));
        }

        for (int cycle = 0; cycle < 8; ++cycle) {
            VCycle(levels, 0u);
            RemoveMean(levels[0].U);
        }

        std::vector<float>& solved = levels[0].U;
        if (options.UseAOCorrelationAutoSign && !optionalAoRGBA.empty()) {
            float aoStd = 0.0f;
            const float corr = ComputePearsonCorrelationWithAO(solved, width, height, optionalAoRGBA, aoWidth, aoHeight, aoStd);
            if (aoStd > 1e-3f && corr < -0.05f) {
                for (float& v : solved) v = -v;
            }
        }

        // Robust percentile remapping to preserve full [0..255] micro-relief contrast.
        std::vector<float> sorted = solved;
        const size_t loIdx = std::min(sorted.size() - 1u, static_cast<size_t>(std::floor(std::clamp(options.LowPercentile, 0.0f, 0.49f) * static_cast<float>(sorted.size()))));
        const size_t hiIdx = std::min(sorted.size() - 1u, static_cast<size_t>(std::floor(std::clamp(options.HighPercentile, 0.51f, 1.0f) * static_cast<float>(sorted.size() - 1u))));
        std::nth_element(sorted.begin(), sorted.begin() + loIdx, sorted.end());
        const float loVal = sorted[loIdx];
        std::nth_element(sorted.begin(), sorted.begin() + hiIdx, sorted.end());
        const float hiVal = sorted[hiIdx];
        const float span = std::max(hiVal - loVal, 1e-6f);

        outHeightLuma.resize(n);
        for (size_t i = 0u; i < n; ++i) {
            const float norm01 = std::clamp((solved[i] - loVal) / span, 0.0f, 1.0f);
            outHeightLuma[i] = static_cast<uint8_t>(std::lround(norm01 * 255.0f));
        }
        return true;
    }

    bool SynthesizeHeightPngFromNormalFile(
        const std::filesystem::path& normalPath,
        const std::filesystem::path& optionalAoOrOrmPath,
        const std::filesystem::path& outHeightPngPath,
        uint32_t maxResolution,
        std::string& outError,
        const HeightFromNormalOptions& options) {
        uint32_t w = 0u, h = 0u;
        std::vector<uint8_t> normalPixels;
        if (!LoadDecodedRGBA8(normalPath, maxResolution, false, w, h, normalPixels, outError)) {
            return false;
        }

        uint32_t aoW = 0u, aoH = 0u;
        std::vector<uint8_t> aoPixels;
        if (!optionalAoOrOrmPath.empty()) {
            std::string aoErr;
            if (!LoadDecodedRGBA8(optionalAoOrOrmPath, maxResolution, false, aoW, aoH, aoPixels, aoErr)) {
                aoW = 0u;
                aoH = 0u;
                aoPixels.clear();
            }
        }

        HeightFromNormalOptions effectiveOpts = options;
        const auto tokens = AssetImportCommon::SplitLowerTokens(PathToUtf8(normalPath.stem()));
        if (!effectiveOpts.InvertY && AssetImportCommon::HasAnyToken(tokens, { "normaldx", "dx" })) {
            effectiveOpts.InvertY = true;
        }

        std::vector<uint8_t> luma;
        if (!GenerateHeightFieldFromNormalRGBA8(w, h, normalPixels, aoPixels, aoW, aoH, luma, outError, effectiveOpts)) {
            return false;
        }

        std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4u);
        for (size_t i = 0u; i < luma.size(); ++i) {
            rgba[i * 4u + 0u] = luma[i];
            rgba[i * 4u + 1u] = luma[i];
            rgba[i * 4u + 2u] = luma[i];
            rgba[i * 4u + 3u] = 255u;
        }
        return AssetImportCommon::WriteRgba8PngFile(outHeightPngPath, w, h, rgba, outError);
    }

    bool PackHeightIntoOrmAlphaPngFile(
        const std::filesystem::path& ormPath,
        const std::filesystem::path& heightOrNormalPath,
        bool heightIsNormalMap,
        const std::filesystem::path& outOrmPngPath,
        uint32_t maxResolution,
        std::string& outError,
        const HeightFromNormalOptions& options) {
        uint32_t ormW = 0u, ormH = 0u;
        std::vector<uint8_t> ormPixels;
        if (!LoadDecodedRGBA8(ormPath, maxResolution, false, ormW, ormH, ormPixels, outError)) {
            return false;
        }

        uint32_t srcW = 0u, srcH = 0u;
        std::vector<uint8_t> srcPixels;
        if (!LoadDecodedRGBA8(heightOrNormalPath, maxResolution, false, srcW, srcH, srcPixels, outError)) {
            return false;
        }

        std::vector<uint8_t> luma;
        if (heightIsNormalMap) {
            HeightFromNormalOptions effectiveOpts = options;
            const auto tokens = AssetImportCommon::SplitLowerTokens(PathToUtf8(heightOrNormalPath.stem()));
            if (!effectiveOpts.InvertY && AssetImportCommon::HasAnyToken(tokens, { "normaldx", "dx" })) {
                effectiveOpts.InvertY = true;
            }
            if (!GenerateHeightFieldFromNormalRGBA8(srcW, srcH, srcPixels, ormPixels, ormW, ormH, luma, outError, effectiveOpts)) {
                return false;
            }
        } else {
            luma.resize(static_cast<size_t>(srcW) * srcH);
            for (size_t i = 0u; i < luma.size(); ++i) {
                luma[i] = srcPixels[i * 4u];
            }
        }

        // Encode into [0..250] so 255 remains the unambiguous legacy unauthored-alpha sentinel.
        for (uint32_t y = 0u; y < ormH; ++y) {
            const uint32_t sy = static_cast<uint32_t>((static_cast<uint64_t>(y) * srcH) / ormH);
            for (uint32_t x = 0u; x < ormW; ++x) {
                const uint32_t sx = static_cast<uint32_t>((static_cast<uint64_t>(x) * srcW) / ormW);
                const float h01 = static_cast<float>(luma[static_cast<size_t>(sy) * srcW + sx]) / 255.0f;
                const uint8_t encodedAlpha = static_cast<uint8_t>(std::clamp<long>(std::lround(h01 * 250.0f), 0L, 250L));
                ormPixels[(static_cast<size_t>(y) * ormW + x) * 4u + 3u] = encodedAlpha;
            }
        }
        return AssetImportCommon::WriteRgba8PngFile(outOrmPngPath, ormW, ormH, ormPixels, outError);
    }

    bool TryExtractMaterialPackHints(
        const std::filesystem::path& sourceDir,
        MaterialPackDisplacementHints& outHints) {
        outHints = {};
        std::error_code ec;
        if (sourceDir.empty()) return false;
        const std::filesystem::path scanRoot = std::filesystem::is_directory(sourceDir, ec)
            ? sourceDir
            : sourceDir.parent_path();
        if (scanRoot.empty() || !std::filesystem::is_directory(scanRoot, ec)) {
            return false;
        }
        std::vector<std::filesystem::path> jsonFiles;
        for (std::filesystem::recursive_directory_iterator it(scanRoot, std::filesystem::directory_options::skip_permission_denied, ec), end;
             it != end; it.increment(ec)) {
            if (ec || !it->is_regular_file(ec)) continue;
            const std::string ext = AssetImportCommon::NormalizedExt(it->path());
            if (ext == ".json" || ext == ".gltf") {
                jsonFiles.push_back(it->path());
            }
        }
        std::sort(jsonFiles.begin(), jsonFiles.end());

        bool hasPhysicalSize = false;
        for (const auto& jf : jsonFiles) {
            const std::string content = FileSystem::ReadTextFile(jf);
            if (content.empty()) continue;

            const std::string lowerContent = AssetImportCommon::ToLowerAscii(content);
            std::string physStr, physicalUnit;
            TryParseJsonStringAfterKey(content, "physicalSizeUnit", physicalUnit);
            if (!hasPhysicalSize && TryParseJsonStringAfterKey(content, "physicalSize", physStr)) {
                hasPhysicalSize = TryParsePhysicalSizeMeters(physStr, physicalUnit,
                    outHints.PhysicalSizeMeters, outHints.TileHeightMeters);
                outHints.HasPhysicalSize = hasPhysicalSize;
                if (!hasPhysicalSize) outHints.Warning += "Invalid physicalSize or units. ";
            }

            for (const char* key : {"displacementScale", "heightScale", "parallaxScale"}) {
                float value = 0;
                if (outHints.HasScale || !TryParseJsonFloatAfterKey(content, key, value) || !std::isfinite(value)) continue;
                const bool quixel = std::string_view(key) == "displacementScale" &&
                    (lowerContent.find("megascans") != std::string::npos ||
                     lowerContent.find("quixel") != std::string::npos ||
                     (!physStr.empty() && lowerContent.find("\"semantictags\"") != std::string::npos));
                std::string unit;
                if (!TryParseJsonStringAfterKey(content, std::string(key) + "Unit", unit) &&
                    !TryParseJsonStringAfterKey(content, "displacementUnit", unit) &&
                    !TryParseJsonStringAfterKey(content, "displacementScaleUnits", unit)) {
                    unit = quixel ? "cm" : "m";
                    if (!quixel) outHints.Warning += "Unspecified displacement units, assuming meters. ";
                }
                outHints.ScaleKey = key;
                outHints.ScaleSource = PathToUtf8(jf.lexically_relative(scanRoot));
                outHints.ScaleUnit = unit;
                outHints.RawDisplacementScale = std::abs(value);
                const float factor = UnitFactor(unit);
                if (!factor) {
                    outHints.Warning += "Unknown displacement unit, ignoring scale. ";
                    break;
                }
                outHints.IsMegascansUnits = quixel && factor == 0.01f;
                outHints.DisplacementMagnitudeMeters = factor * std::abs(value);
                outHints.HasScale = true;
                break;
            }

            float biasVal = 0.5f;
            if (!outHints.HasBias &&
                (TryParseJsonFloatAfterKey(content, "displacementBias", biasVal) ||
                 TryParseJsonFloatAfterKey(content, "heightOffset", biasVal))) {
                outHints.DisplacementBias = biasVal;
                outHints.HasBias = true;
            }

            if (!outHints.HasNormalConvention) {
                std::string conv;
                bool flipFlag = false;
                if (TryParseJsonStringAfterKey(content, "normalConvention", conv) ||
                    TryParseJsonStringAfterKey(content, "greenChannel", conv)) {
                    const std::string cLower = AssetImportCommon::ToLowerAscii(conv);
                    if (cLower.find("dx") != std::string::npos || cLower.find("directx") != std::string::npos ||
                        cLower.find("-y") != std::string::npos || cLower.find("down") != std::string::npos) {
                        outHints.HasNormalConvention = true;
                        outHints.FlipNormalY = true;
                    } else if (cLower.find("gl") != std::string::npos || cLower.find("opengl") != std::string::npos ||
                               cLower.find("+y") != std::string::npos || cLower.find("up") != std::string::npos) {
                        outHints.HasNormalConvention = true;
                        outHints.FlipNormalY = false;
                    }
                } else if (TryParseJsonBoolAfterKey(content, "flipNormalY", flipFlag) ||
                           TryParseJsonBoolAfterKey(content, "flipY", flipFlag)) {
                    outHints.HasNormalConvention = true;
                    outHints.FlipNormalY = flipFlag;
                }
            }
        }

        if (outHints.HasScale) {
            const float dispMeters = outHints.DisplacementMagnitudeMeters;
            outHints.DisplacementMagnitudeMeters = std::clamp(dispMeters, 0.0f, 2.0f);
            const float uvScale = dispMeters / std::max(outHints.PhysicalSizeMeters, 0.05f);
            outHints.CalibratedHeightScaleUV = std::clamp(uvScale, 0.005f, 0.12f);
        }
        return outHints.HasScale || outHints.HasBias || outHints.HasNormalConvention || hasPhysicalSize;
    }

    bool DetectNormalYConventionFromTextures(
        const std::filesystem::path& normalPath,
        const std::filesystem::path& optionalHeightPath,
        const std::filesystem::path& /*optionalAoOrOrmPath*/,
        bool& outFlipNormalY,
        float& outCorrelation) {
        outFlipNormalY = false;
        outCorrelation = 0.0f;
        if (normalPath.empty()) return false;

        const auto tokens = AssetImportCommon::SplitLowerTokens(PathToUtf8(normalPath.stem()));
        if (AssetImportCommon::HasAnyToken(tokens, { "normaldx", "dx", "directx" })) {
            outFlipNormalY = true;
            outCorrelation = -1.0f;
            return true;
        }
        if (AssetImportCommon::HasAnyToken(tokens, { "normalgl", "gl", "opengl" })) {
            outFlipNormalY = false;
            outCorrelation = 1.0f;
            return true;
        }

        if (optionalHeightPath.empty()) return false;

        uint32_t nw = 0u, nh = 0u, hw = 0u, hh = 0u;
        std::vector<uint8_t> nPix, hPix;
        std::string err;
        if (!LoadDecodedRGBA8(normalPath, 256u, false, nw, nh, nPix, err) ||
            !LoadDecodedRGBA8(optionalHeightPath, 256u, false, hw, hh, hPix, err)) {
            return false;
        }
        if (nw < 3u || nh < 3u || hw < 3u || hh < 3u) return false;

        // Cross-check ny (= (G/255)*2 - 1) against image-downward dH/dy_img:
        // OpenGL (+Y up) yields positive correlation (ny * dH > 0); DirectX (-Y down) yields negative correlation.
        double dotSum = 0.0;
        double nyEnergy = 0.0;
        double dhEnergy = 0.0;
        for (uint32_t y = 1u; y + 1u < hw; ++y) {
            if (y >= nh) break;
            const uint32_t hy = std::min(hh - 2u, static_cast<uint32_t>((static_cast<uint64_t>(y) * hh) / nh));
            if (hy == 0u || hy + 1u >= hh) continue;
            for (uint32_t x = 0u; x < nw; ++x) {
                const uint32_t hx = std::min(hw - 1u, static_cast<uint32_t>((static_cast<uint64_t>(x) * hw) / nw));
                const float ny = (static_cast<float>(nPix[(static_cast<size_t>(y) * nw + x) * 4u + 1u]) / 255.0f) * 2.0f - 1.0f;
                const float hUp = static_cast<float>(hPix[(static_cast<size_t>(hy - 1u) * hw + hx) * 4u]) / 255.0f;
                const float hDn = static_cast<float>(hPix[(static_cast<size_t>(hy + 1u) * hw + hx) * 4u]) / 255.0f;
                const float dh = (hDn - hUp) * 0.5f;
                dotSum += static_cast<double>(ny) * static_cast<double>(dh);
                nyEnergy += static_cast<double>(ny) * static_cast<double>(ny);
                dhEnergy += static_cast<double>(dh) * static_cast<double>(dh);
            }
        }
        const double denom = std::sqrt(nyEnergy * dhEnergy);
        if (denom <= 1e-9) return false;
        outCorrelation = static_cast<float>(dotSum / denom);
        if (std::abs(outCorrelation) < 0.02f) return false;
        outFlipNormalY = (outCorrelation < 0.0f);
        return true;
    }

    bool TryExtractJsonDisplacementHints(
        const std::filesystem::path& sourceDir,
        float& outDisplacementScale,
        float& outDisplacementBias,
        bool& outHasScale,
        bool& outHasBias) {
        MaterialPackDisplacementHints hints{};
        TryExtractMaterialPackHints(sourceDir, hints);
        outHasScale = hints.HasScale;
        outHasBias = hints.HasBias;
        if (hints.HasScale) outDisplacementScale = hints.DisplacementMagnitudeMeters;
        if (hints.HasBias) outDisplacementBias = hints.DisplacementBias;
        return outHasScale || outHasBias;
    }

} // namespace Kite::HeightSynthesis
