#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "Test_ImageParityHelper.hpp"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

namespace {

    using namespace Kite::TestParity;

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
            return false;
        }
        return true;
    }

    std::vector<uint8_t> BuildGradientImage(uint32_t width, uint32_t height) {
        std::vector<uint8_t> img(static_cast<size_t>(width) * height * 4ull, 255u);
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const size_t idx = (static_cast<size_t>(y) * width + x) * 4ull;
                img[idx + 0u] = static_cast<uint8_t>((x * 255u) / std::max(1u, width - 1u));
                img[idx + 1u] = static_cast<uint8_t>((y * 255u) / std::max(1u, height - 1u));
                img[idx + 2u] = static_cast<uint8_t>(((x + y) * 127u) / std::max(1u, width + height - 2u));
            }
        }
        return img;
    }

} // namespace

int main() {
    bool ok = true;
    constexpr uint32_t W = 64u, H = 64u;
    const auto base = BuildGradientImage(W, H);

    // 1. Exact identity image check
    {
        const auto m = ComputeImageParityRGBA8(base, base, W, H);
        ok &= Check(std::abs(m.PSNR - 120.0) < 1e-6, "Identical image PSNR must be 120 dB");
        ok &= Check(std::abs(m.SSIM - 1.0) < 1e-6, "Identical image SSIM must be 1.0");
        ok &= Check(m.MaxChannelDelta == 0u && m.P995ChannelDelta == 0u && m.P999ChannelDelta == 0u,
                    "Identical image deltas must be 0");
        ok &= Check(EvaluateParity(m, DefaultThresholds(ParityPassKind::StaticDeterministic)),
                    "Identical image must pass StaticDeterministic gate");
        ok &= Check(EvaluateParity(m, DefaultThresholds(ParityPassKind::TemporalOrStochastic)),
                    "Identical image must pass TemporalOrStochastic gate");
    }

    // 2. Subtle uniform noise (+/- 2/255) passes both static and temporal gates
    {
        auto subtle = base;
        for (size_t i = 0; i < subtle.size(); i += 4ull) {
            const int v = static_cast<int>(subtle[i]) + ((i % 8ull == 0ull) ? 2 : -1);
            subtle[i] = static_cast<uint8_t>(std::clamp(v, 0, 255));
        }
        const auto m = ComputeImageParityRGBA8(base, subtle, W, H);
        ok &= Check(m.PSNR > 40.0 && m.SSIM > 0.985 && m.P999ChannelDelta <= 2u,
                    "Subtle +/-2/255 noise metrics out of expected bounds");
        ok &= Check(EvaluateParity(m, DefaultThresholds(ParityPassKind::StaticDeterministic)),
                    "Subtle noise must pass StaticDeterministic gate");
        ok &= Check(EvaluateParity(m, DefaultThresholds(ParityPassKind::TemporalOrStochastic)),
                    "Subtle noise must pass TemporalOrStochastic gate");
    }

    // 3. 0.3% outlier pixels (delta = 20/255): fails p99.9 static, passes p99.5 temporal
    {
        auto temporal = base;
        const size_t totalPixels = static_cast<size_t>(W) * H;
        const size_t outlierStride = 333ull; // ~0.3% pixels
        for (size_t p = 0; p < totalPixels; p += outlierStride) {
            const size_t idx = p * 4ull;
            const int v = static_cast<int>(temporal[idx]);
            temporal[idx] = static_cast<uint8_t>(v >= 20 ? (v - 20) : (v + 20));
        }
        const auto m = ComputeImageParityRGBA8(base, temporal, W, H);
        ok &= Check(m.PSNR > 40.0 && m.SSIM > 0.985, "0.3% sparse delta should keep PSNR > 40 and SSIM > 0.985");
        ok &= Check(m.P999ChannelDelta > 4u && m.P995ChannelDelta == 0u,
                    "0.3% outlier delta must sit between p99.5 and p99.9");
        ok &= Check(!EvaluateParity(m, DefaultThresholds(ParityPassKind::StaticDeterministic)),
                    "0.3% sparse outlier must FAIL StaticDeterministic (p99.9) gate");
        ok &= Check(EvaluateParity(m, DefaultThresholds(ParityPassKind::TemporalOrStochastic)),
                    "0.3% sparse outlier must PASS TemporalOrStochastic (p99.5) gate");
    }

    // 4. Large shift fails parity and SaveParityDiffPNG produces valid PNG output
    {
        auto shifted = base;
        for (size_t i = 0; i < shifted.size(); i += 4ull) {
            shifted[i + 0u] = static_cast<uint8_t>((shifted[i + 0u] + 90u) % 256u);
            shifted[i + 1u] = static_cast<uint8_t>(255u - shifted[i + 1u]);
        }
        const auto m = ComputeImageParityRGBA8(base, shifted, W, H);
        ok &= Check(!EvaluateParity(m, DefaultThresholds(ParityPassKind::StaticDeterministic)),
                    "Inverted/shifted image must fail parity gate");
        ok &= Check(m.PSNR < 25.0 && m.SSIM < 0.80,
                    "Inverted/shifted image must exhibit low PSNR and SSIM");

        const auto tempDir = std::filesystem::temp_directory_path() / "KiteEngine" / "M30ParityHelperTest";
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        const auto pngPath = tempDir / "diff_panel.png";
        ok &= Check(SaveParityDiffPNG(pngPath, base.data(), shifted.data(), W, H, 8u),
                    "SaveParityDiffPNG must write valid diff PNG");
        std::ifstream in(pngPath, std::ios::binary);
        uint8_t magic[4]{};
        in.read(reinterpret_cast<char*>(magic), 4);
        ok &= Check(in.good() && magic[0] == 0x89u && magic[1] == 'P' && magic[2] == 'N' && magic[3] == 'G',
                    "Saved diff artifact must carry valid PNG header");
        in.close();
        std::filesystem::remove_all(tempDir, ec);
    }

    if (!ok) {
        std::cerr << "KiteM30ParityHelperTests: FAIL\n";
        return 1;
    }
    std::cout << "KiteM30ParityHelperTests: PASS\n";
    return 0;
}
