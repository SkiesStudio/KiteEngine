#include <Kite/ColorGradingLUT.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <glm/gtc/packing.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>

namespace Kite {
    namespace {

        std::string TrimWhitespace(std::string_view sv) {
            size_t start = 0;
            while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) {
                ++start;
            }
            size_t end = sv.size();
            while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
                --end;
            }
            return std::string(sv.substr(start, end - start));
        }

        void SetError(std::string* outError, const std::string& message) {
            if (outError) {
                *outError = message;
            }
        }

    } // namespace

    bool ParseCubeLUTText(std::string_view text,
                          ColorGradingLUTData& outLut,
                          std::string* outError) {
        outLut = {};
        if (outError) outError->clear();

        std::istringstream stream{std::string(text)};
        std::string line;
        bool has3DSize = false;

        while (std::getline(stream, line)) {
            const size_t commentPos = line.find('#');
            if (commentPos != std::string::npos) {
                line.erase(commentPos);
            }
            const std::string trimmed = TrimWhitespace(line);
            if (trimmed.empty()) {
                continue;
            }

            if (trimmed.rfind("TITLE", 0) == 0 && (trimmed.size() == 5 || std::isspace(static_cast<unsigned char>(trimmed[5])))) {
                std::string title = TrimWhitespace(std::string_view(trimmed).substr(5));
                if (title.size() >= 2 && title.front() == '"' && title.back() == '"') {
                    title = title.substr(1, title.size() - 2);
                }
                outLut.Title = std::move(title);
                continue;
            }

            if (trimmed.rfind("LUT_1D_SIZE", 0) == 0) {
                SetError(outError, "1D .cube LUTs are unsupported; expected LUT_3D_SIZE");
                outLut = {};
                return false;
            }

            if (trimmed.rfind("LUT_3D_SIZE", 0) == 0 && (trimmed.size() > 11 && std::isspace(static_cast<unsigned char>(trimmed[11])))) {
                std::istringstream ls(trimmed.substr(11));
                int64_t parsedSize = 0;
                if (!(ls >> parsedSize) || parsedSize < 2 || parsedSize > 65) {
                    SetError(outError, "Invalid LUT_3D_SIZE (must be in [2, 65])");
                    outLut = {};
                    return false;
                }
                outLut.Size = static_cast<uint32_t>(parsedSize);
                has3DSize = true;
                const size_t total = static_cast<size_t>(outLut.Size) * outLut.Size * outLut.Size;
                outLut.Entries.reserve(total);
                continue;
            }

            if (trimmed.rfind("DOMAIN_MIN", 0) == 0 && (trimmed.size() > 10 && std::isspace(static_cast<unsigned char>(trimmed[10])))) {
                std::istringstream ls(trimmed.substr(10));
                glm::vec3 dmin{};
                if (!(ls >> dmin.x >> dmin.y >> dmin.z) ||
                    !std::isfinite(dmin.x) || !std::isfinite(dmin.y) || !std::isfinite(dmin.z)) {
                    SetError(outError, "Invalid DOMAIN_MIN in .cube LUT");
                    outLut = {};
                    return false;
                }
                outLut.DomainMin = dmin;
                continue;
            }

            if (trimmed.rfind("DOMAIN_MAX", 0) == 0 && (trimmed.size() > 10 && std::isspace(static_cast<unsigned char>(trimmed[10])))) {
                std::istringstream ls(trimmed.substr(10));
                glm::vec3 dmax{};
                if (!(ls >> dmax.x >> dmax.y >> dmax.z) ||
                    !std::isfinite(dmax.x) || !std::isfinite(dmax.y) || !std::isfinite(dmax.z)) {
                    SetError(outError, "Invalid DOMAIN_MAX in .cube LUT");
                    outLut = {};
                    return false;
                }
                outLut.DomainMax = dmax;
                continue;
            }

            if (trimmed.rfind("LUT_3D_INPUT_RANGE", 0) == 0) {
                continue;
            }

            // Parse numeric RGB entry triplet
            std::istringstream ls(trimmed);
            glm::vec3 rgb{};
            std::string trailing;
            if ((ls >> rgb.r >> rgb.g >> rgb.b) && !(ls >> trailing)) {
                if (!std::isfinite(rgb.r) || !std::isfinite(rgb.g) || !std::isfinite(rgb.b)) {
                    SetError(outError, "Non-finite RGB value in .cube LUT");
                    outLut = {};
                    return false;
                }
                outLut.Entries.push_back(rgb);
            } else if (!std::isalpha(static_cast<unsigned char>(trimmed.front()))) {
                SetError(outError, "Malformed .cube LUT entry line: " + trimmed);
                outLut = {};
                return false;
            }
        }

        if (!has3DSize) {
            SetError(outError, "Missing LUT_3D_SIZE directive in .cube LUT");
            outLut = {};
            return false;
        }
        if (!(outLut.DomainMax.x > outLut.DomainMin.x &&
              outLut.DomainMax.y > outLut.DomainMin.y &&
              outLut.DomainMax.z > outLut.DomainMin.z)) {
            SetError(outError, "Invalid LUT domain bounds (DomainMax <= DomainMin)");
            outLut = {};
            return false;
        }
        const size_t expected = static_cast<size_t>(outLut.Size) * outLut.Size * outLut.Size;
        if (outLut.Entries.size() != expected) {
            SetError(outError, "LUT entry count mismatch (expected " + std::to_string(expected) +
                               ", got " + std::to_string(outLut.Entries.size()) + ")");
            outLut = {};
            return false;
        }
        return true;
    }

    bool LoadCubeLUTFile(const std::filesystem::path& path,
                         ColorGradingLUTData& outLut,
                         std::string* outError) {
        outLut = {};
        if (path.empty()) {
            SetError(outError, "Empty .cube LUT file path");
            return false;
        }
        std::string text = FileSystem::ReadTextFile(path);
        if (text.empty() && !FileSystem::HasMountedPackage()) {
            const std::filesystem::path resolved = FileSystem::ResolveAssetPath(path);
            std::ifstream file(resolved, std::ios::in | std::ios::binary);
            if (!file.is_open()) {
                SetError(outError, "Failed to open .cube LUT file: " + PathToUtf8(path));
                return false;
            }
            std::ostringstream ss;
            ss << file.rdbuf();
            text = ss.str();
        }
        if (text.empty()) {
            SetError(outError, "Failed to read .cube LUT file: " + PathToUtf8(path));
            return false;
        }
        return ParseCubeLUTText(text, outLut, outError);
    }

    ColorGradingLUTData CreateIdentityColorGradingLUT(uint32_t size) {
        const uint32_t n = std::clamp(size, 2u, 65u);
        ColorGradingLUTData lut;
        lut.Size = n;
        lut.Title = "Identity";
        lut.Entries.resize(static_cast<size_t>(n) * n * n);
        const float denom = static_cast<float>(n - 1u);
        for (uint32_t b = 0; b < n; ++b) {
            for (uint32_t g = 0; g < n; ++g) {
                for (uint32_t r = 0; r < n; ++r) {
                    const size_t idx = (static_cast<size_t>(b) * n + g) * n + r;
                    lut.Entries[idx] = glm::vec3(
                        static_cast<float>(r) / denom,
                        static_cast<float>(g) / denom,
                        static_cast<float>(b) / denom);
                }
            }
        }
        return lut;
    }

    glm::vec3 SampleColorGradingLUT(const ColorGradingLUTData& lut, const glm::vec3& rgb) {
        if (!lut.IsValid()) {
            return glm::clamp(rgb, glm::vec3(0.0f), glm::vec3(1.0f));
        }
        const glm::vec3 span = lut.DomainMax - lut.DomainMin;
        const glm::vec3 norm = glm::clamp((rgb - lut.DomainMin) / span, glm::vec3(0.0f), glm::vec3(1.0f));
        const float scale = static_cast<float>(lut.Size - 1u);
        const glm::vec3 coord = norm * scale;

        const uint32_t r0 = std::min(static_cast<uint32_t>(coord.r), lut.Size - 1u);
        const uint32_t g0 = std::min(static_cast<uint32_t>(coord.g), lut.Size - 1u);
        const uint32_t b0 = std::min(static_cast<uint32_t>(coord.b), lut.Size - 1u);
        const uint32_t r1 = std::min(r0 + 1u, lut.Size - 1u);
        const uint32_t g1 = std::min(g0 + 1u, lut.Size - 1u);
        const uint32_t b1 = std::min(b0 + 1u, lut.Size - 1u);

        const float fr = coord.r - static_cast<float>(r0);
        const float fg = coord.g - static_cast<float>(g0);
        const float fb = coord.b - static_cast<float>(b0);

        auto fetch = [&](uint32_t r, uint32_t g, uint32_t b) -> const glm::vec3& {
            return lut.Entries[(static_cast<size_t>(b) * lut.Size + g) * lut.Size + r];
        };

        const glm::vec3 c00 = glm::mix(fetch(r0, g0, b0), fetch(r1, g0, b0), fr);
        const glm::vec3 c10 = glm::mix(fetch(r0, g1, b0), fetch(r1, g1, b0), fr);
        const glm::vec3 c01 = glm::mix(fetch(r0, g0, b1), fetch(r1, g0, b1), fr);
        const glm::vec3 c11 = glm::mix(fetch(r0, g1, b1), fetch(r1, g1, b1), fr);
        const glm::vec3 c0 = glm::mix(c00, c10, fg);
        const glm::vec3 c1 = glm::mix(c01, c11, fg);
        return glm::mix(c0, c1, fb);
    }

    bool BakeColorGradingLUTToRGBA16F(const ColorGradingLUTData& lut,
                                      std::vector<uint16_t>& outHalfRGBA,
                                      uint32_t targetSize) {
        if (!lut.IsValid() || targetSize < 2u || targetSize > 65u) {
            return false;
        }
        const size_t texelCount = static_cast<size_t>(targetSize) * targetSize * targetSize;
        outHalfRGBA.resize(texelCount * 4u);

        const bool exactIdentityDomain =
            lut.Size == targetSize &&
            glm::all(glm::lessThan(glm::abs(lut.DomainMin), glm::vec3(1e-5f))) &&
            glm::all(glm::lessThan(glm::abs(lut.DomainMax - glm::vec3(1.0f)), glm::vec3(1e-5f)));

        if (exactIdentityDomain) {
            for (size_t i = 0; i < texelCount; ++i) {
                const glm::vec3 c = glm::clamp(lut.Entries[i], glm::vec3(0.0f), glm::vec3(1.0f));
                outHalfRGBA[i * 4u + 0u] = static_cast<uint16_t>(glm::packHalf1x16(c.r));
                outHalfRGBA[i * 4u + 1u] = static_cast<uint16_t>(glm::packHalf1x16(c.g));
                outHalfRGBA[i * 4u + 2u] = static_cast<uint16_t>(glm::packHalf1x16(c.b));
                outHalfRGBA[i * 4u + 3u] = 0x3C00u; // 1.0 in IEEE 754 FP16
            }
            return true;
        }

        const float denom = static_cast<float>(targetSize - 1u);
        for (uint32_t b = 0; b < targetSize; ++b) {
            for (uint32_t g = 0; g < targetSize; ++g) {
                for (uint32_t r = 0; r < targetSize; ++r) {
                    const glm::vec3 uvw(
                        static_cast<float>(r) / denom,
                        static_cast<float>(g) / denom,
                        static_cast<float>(b) / denom);
                    const glm::vec3 c = glm::clamp(SampleColorGradingLUT(lut, uvw), glm::vec3(0.0f), glm::vec3(1.0f));
                    const size_t i = (static_cast<size_t>(b) * targetSize + g) * targetSize + r;
                    outHalfRGBA[i * 4u + 0u] = static_cast<uint16_t>(glm::packHalf1x16(c.r));
                    outHalfRGBA[i * 4u + 1u] = static_cast<uint16_t>(glm::packHalf1x16(c.g));
                    outHalfRGBA[i * 4u + 2u] = static_cast<uint16_t>(glm::packHalf1x16(c.b));
                    outHalfRGBA[i * 4u + 3u] = 0x3C00u;
                }
            }
        }
        return true;
    }

    float ComputePhysicalCameraEV100(float apertureFNumber,
                                       float shutterSpeedSeconds,
                                       float iso) {
        const float safeAperture = std::max(std::isfinite(apertureFNumber) ? apertureFNumber : 4.0f, 0.5f);
        const float safeShutter = std::max(std::isfinite(shutterSpeedSeconds) ? shutterSpeedSeconds : (1.0f / 125.0f), 1e-6f);
        const float safeISO = std::max(std::isfinite(iso) ? iso : 100.0f, 1.0f);
        return std::log2((safeAperture * safeAperture / safeShutter) * (100.0f / safeISO));
    }

    float ComputePhysicalExposureMultiplier(float ev100,
                                            float exposureCompensationEV) {
        const float safeEV = std::isfinite(ev100) ? ev100 : 10.0f;
        const float safeEC = std::isfinite(exposureCompensationEV) ? exposureCompensationEV : 0.0f;
        // Standard physical camera calibration factor: L_max = 1.2 * 2^EV100, exposure = 1 / L_max
        const float maxLuminance = std::max(1.2f * std::exp2(safeEV - safeEC), 1e-6f);
        return 1.0f / maxLuminance;
    }

    float ComputeEV100FromExposureMultiplier(float exposureMultiplier) {
        const float safeExp = std::max(std::isfinite(exposureMultiplier) ? exposureMultiplier : 1.0f, 1e-6f);
        return std::log2(1.0f / std::max(1.2f * safeExp, 1e-6f));
    }

    void ComputeAutoExposureBoundsFromEV100(float minEV100,
                                             float maxEV100,
                                             float exposureCompensationEV,
                                             float& outMinExposure,
                                             float& outMaxExposure) {
        const float loEV = std::min(minEV100, maxEV100);
        const float hiEV = std::max(minEV100, maxEV100);
        outMinExposure = ComputePhysicalExposureMultiplier(hiEV, exposureCompensationEV);
        outMaxExposure = std::max(ComputePhysicalExposureMultiplier(loEV, exposureCompensationEV), outMinExposure + 1e-6f);
    }

} // namespace Kite
