#include <Kite/IESProfile.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>
#include <glm/gtc/packing.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace Kite {
    namespace {
        bool StartsWithCaseInsensitive(std::string_view text, std::string_view prefix) {
            if (text.size() < prefix.size()) return false;
            for (size_t i = 0u; i < prefix.size(); ++i) {
                if (std::tolower(static_cast<unsigned char>(text[i])) !=
                    std::tolower(static_cast<unsigned char>(prefix[i]))) {
                    return false;
                }
            }
            return true;
        }

        std::string_view TrimLeft(std::string_view s) {
            size_t i = 0u;
            while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
            return s.substr(i);
        }

        bool ReadNextFloat(const std::vector<double>& tokens, size_t& cursor, float& outVal) {
            if (cursor >= tokens.size()) return false;
            outVal = static_cast<float>(tokens[cursor++]);
            return std::isfinite(outVal);
        }

        bool ReadNextInt(const std::vector<double>& tokens, size_t& cursor, int& outVal) {
            if (cursor >= tokens.size()) return false;
            const double d = tokens[cursor++];
            if (!std::isfinite(d)) return false;
            outVal = static_cast<int>(std::llround(d));
            return true;
        }

        float FoldHorizontalAzimuth(const IESProfileData& profile, float horizontalDeg) {
            float az = std::fmod(horizontalDeg, 360.0f);
            if (az < 0.0f) az += 360.0f;
            if (profile.HorizontalAngles.empty()) return 0.0f;
            const float hMax = profile.HorizontalAngles.back();
            if (hMax <= 1e-3f) return 0.0f;            // Azimuthally symmetric (0 only)
            if (hMax <= 90.0f + 1e-3f) {               // Quadrant symmetric [0, 90]
                if (az > 270.0f) return 360.0f - az;
                if (az > 180.0f) return az - 180.0f;
                if (az > 90.0f) return 180.0f - az;
                return az;
            }
            if (hMax <= 180.0f + 1e-3f) {              // Bilateral symmetric [0, 180]
                return (az > 180.0f) ? (360.0f - az) : az;
            }
            return std::clamp(az, profile.HorizontalAngles.front(), hMax);
        }

        void FindBracket(const std::vector<float>& axis, float value, uint32_t& outIdx0, uint32_t& outIdx1, float& outT) {
            const uint32_t n = static_cast<uint32_t>(axis.size());
            if (n <= 1u || value <= axis.front()) {
                outIdx0 = outIdx1 = 0u;
                outT = 0.0f;
                return;
            }
            if (value >= axis.back()) {
                outIdx0 = outIdx1 = n - 1u;
                outT = 0.0f;
                return;
            }
            const auto it = std::upper_bound(axis.begin(), axis.end(), value);
            const uint32_t hi = static_cast<uint32_t>(std::distance(axis.begin(), it));
            const uint32_t lo = hi - 1u;
            const float span = axis[hi] - axis[lo];
            outIdx0 = lo;
            outIdx1 = hi;
            outT = (span > 1e-6f) ? std::clamp((value - axis[lo]) / span, 0.0f, 1.0f) : 0.0f;
        }
    } // namespace

    bool ParseIESProfileText(std::string_view text, IESProfileData& outProfile, std::string* outError) {
        outProfile = {};
        if (text.empty()) {
            if (outError) *outError = "IES_EMPTY_INPUT";
            return false;
        }

        std::vector<double> numericTokens;
        bool foundTilt = false;
        bool tiltInclude = false;
        size_t pos = 0u;
        while (pos < text.size()) {
            size_t eol = text.find('\n', pos);
            if (eol == std::string_view::npos) eol = text.size();
            std::string_view line = text.substr(pos, eol - pos);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1u);
            pos = (eol < text.size()) ? (eol + 1u) : eol;

            const std::string_view trimmed = TrimLeft(line);
            if (!foundTilt) {
                if (StartsWithCaseInsensitive(trimmed, "TILT=")) {
                    foundTilt = true;
                    const std::string_view tiltVal = TrimLeft(trimmed.substr(5u));
                    tiltInclude = StartsWithCaseInsensitive(tiltVal, "INCLUDE");
                }
                continue;
            }
            if (trimmed.empty()) continue;

            // Parse space/comma-delimited numeric tokens after TILT=
            const char* p = trimmed.data();
            const char* end = p + trimmed.size();
            while (p < end) {
                while (p < end && (std::isspace(static_cast<unsigned char>(*p)) || *p == ',')) ++p;
                if (p >= end) break;
                char* next = nullptr;
                const double val = std::strtod(p, &next);
                if (next == p) {
                    if (outError) *outError = "IES_INVALID_NUMERIC_TOKEN";
                    return false;
                }
                numericTokens.push_back(val);
                p = next;
            }
        }

        if (!foundTilt) {
            if (outError) *outError = "IES_MISSING_TILT_HEADER";
            return false;
        }

        size_t cursor = 0u;
        if (tiltInclude) {
            float lampToLum = 0.0f;
            int tiltPairs = 0;
            if (!ReadNextFloat(numericTokens, cursor, lampToLum) ||
                !ReadNextInt(numericTokens, cursor, tiltPairs) ||
                tiltPairs < 0 || tiltPairs > 4096) {
                if (outError) *outError = "IES_INVALID_TILT_BLOCK";
                return false;
            }
            const size_t skipCount = static_cast<size_t>(tiltPairs) * 2u;
            if (cursor + skipCount > numericTokens.size()) {
                if (outError) *outError = "IES_TRUNCATED_TILT_BLOCK";
                return false;
            }
            cursor += skipCount;
        }

        int numLamps = 0, numV = 0, numH = 0, photoType = 0, unitsType = 0;
        float lumensPerLamp = 0.0f, multiplier = 1.0f, w = 0.0f, l = 0.0f, h = 0.0f;
        float ballast = 1.0f, futureUse = 1.0f, watts = 0.0f;
        if (!ReadNextInt(numericTokens, cursor, numLamps) ||
            !ReadNextFloat(numericTokens, cursor, lumensPerLamp) ||
            !ReadNextFloat(numericTokens, cursor, multiplier) ||
            !ReadNextInt(numericTokens, cursor, numV) ||
            !ReadNextInt(numericTokens, cursor, numH) ||
            !ReadNextInt(numericTokens, cursor, photoType) ||
            !ReadNextInt(numericTokens, cursor, unitsType) ||
            !ReadNextFloat(numericTokens, cursor, w) ||
            !ReadNextFloat(numericTokens, cursor, l) ||
            !ReadNextFloat(numericTokens, cursor, h) ||
            !ReadNextFloat(numericTokens, cursor, ballast) ||
            !ReadNextFloat(numericTokens, cursor, futureUse) ||
            !ReadNextFloat(numericTokens, cursor, watts)) {
            if (outError) *outError = "IES_TRUNCATED_PHOTOMETRIC_HEADER";
            return false;
        }
        (void)unitsType; (void)w; (void)l; (void)h; (void)futureUse; (void)watts;

        if (numV <= 0 || numH <= 0 || numV > 4096 || numH > 4096) {
            if (outError) *outError = "IES_INVALID_ANGLE_DIMENSIONS";
            return false;
        }
        const size_t expectedCandela = static_cast<size_t>(numV) * static_cast<size_t>(numH);
        if (cursor + static_cast<size_t>(numV) + static_cast<size_t>(numH) + expectedCandela > numericTokens.size()) {
            if (outError) *outError = "IES_TRUNCATED_CANDELA_DATA";
            return false;
        }

        outProfile.VerticalCount = static_cast<uint32_t>(numV);
        outProfile.HorizontalCount = static_cast<uint32_t>(numH);
        outProfile.PhotometricType = static_cast<uint32_t>(std::max(1, photoType));
        outProfile.CandelaMultiplier = multiplier * ballast;
        outProfile.TotalLumens = (numLamps > 0 && lumensPerLamp > 0.0f) ? (static_cast<float>(numLamps) * lumensPerLamp) : 0.0f;

        outProfile.VerticalAngles.resize(static_cast<size_t>(numV));
        for (int i = 0; i < numV; ++i) {
            if (!ReadNextFloat(numericTokens, cursor, outProfile.VerticalAngles[i])) return false;
        }
        outProfile.HorizontalAngles.resize(static_cast<size_t>(numH));
        for (int i = 0; i < numH; ++i) {
            if (!ReadNextFloat(numericTokens, cursor, outProfile.HorizontalAngles[i])) return false;
        }

        outProfile.CandelaValues.resize(expectedCandela);
        float peak = 0.0f;
        const float scale = (std::max)(0.0f, outProfile.CandelaMultiplier);
        for (size_t i = 0u; i < expectedCandela; ++i) {
            float raw = 0.0f;
            if (!ReadNextFloat(numericTokens, cursor, raw)) return false;
            const float cd = (std::max)(0.0f, raw * scale);
            outProfile.CandelaValues[i] = cd;
            peak = (std::max)(peak, cd);
        }
        if (peak <= 1e-6f) {
            if (outError) *outError = "IES_ZERO_PEAK_CANDELA";
            outProfile = {};
            return false;
        }

        outProfile.PeakCandela = peak;
        const float invPeak = 1.0f / peak;
        for (float& c : outProfile.CandelaValues) {
            c = std::clamp(c * invPeak, 0.0f, 1.0f);
        }
        return true;
    }

    bool LoadIESProfileFile(const std::filesystem::path& path, IESProfileData& outProfile, std::string* outError) {
        if (path.empty()) {
            if (outError) *outError = "IES_EMPTY_PATH";
            return false;
        }
        std::string text = FileSystem::ReadTextFile(path);
        if (text.empty() && !FileSystem::HasMountedPackage()) {
            const std::filesystem::path resolved = FileSystem::ResolveAssetPath(path);
            std::ifstream file(resolved, std::ios::in | std::ios::binary);
            if (file.is_open()) {
                std::ostringstream ss;
                ss << file.rdbuf();
                text = ss.str();
            }
        }
        if (text.empty()) {
            if (outError) *outError = "IES_FILE_NOT_FOUND";
            return false;
        }
        return ParseIESProfileText(text, outProfile, outError);
    }

    float SampleIESProfileNormalized(const IESProfileData& profile, float verticalDeg, float horizontalDeg) {
        if (profile.VerticalCount == 0u || profile.HorizontalCount == 0u || profile.CandelaValues.empty()) {
            return 1.0f;
        }
        const float vDeg = std::clamp(verticalDeg, 0.0f, 180.0f);
        const float hDeg = FoldHorizontalAzimuth(profile, horizontalDeg);
        uint32_t v0 = 0u, v1 = 0u, h0 = 0u, h1 = 0u;
        float tv = 0.0f, th = 0.0f;
        FindBracket(profile.VerticalAngles, vDeg, v0, v1, tv);
        FindBracket(profile.HorizontalAngles, hDeg, h0, h1, th);

        const uint32_t nv = profile.VerticalCount;
        const float c00 = profile.CandelaValues[static_cast<size_t>(h0) * nv + v0];
        const float c10 = profile.CandelaValues[static_cast<size_t>(h0) * nv + v1];
        const float c01 = profile.CandelaValues[static_cast<size_t>(h1) * nv + v0];
        const float c11 = profile.CandelaValues[static_cast<size_t>(h1) * nv + v1];
        const float row0 = c00 + (c10 - c00) * tv;
        const float row1 = c01 + (c11 - c01) * tv;
        return std::clamp(row0 + (row1 - row0) * th, 0.0f, 1.0f);
    }

    bool BakeIESProfileToRGBA16F(const IESProfileData& profile,
                                  uint32_t width,
                                  uint32_t height,
                                  std::vector<uint16_t>& outHalfRGBA) {
        if (width == 0u || height == 0u || profile.CandelaValues.empty()) return false;
        outHalfRGBA.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
        for (uint32_t y = 0u; y < height; ++y) {
            const float vNorm = (static_cast<float>(y) + 0.5f) / static_cast<float>(height);
            const float hDeg = vNorm * 360.0f;
            for (uint32_t x = 0u; x < width; ++x) {
                const float uNorm = (static_cast<float>(x) + 0.5f) / static_cast<float>(width);
                const float vDeg = uNorm * 180.0f;
                const float val = SampleIESProfileNormalized(profile, vDeg, hDeg);
                const uint16_t halfVal = glm::packHalf1x16(val);
                const uint16_t halfOne = glm::packHalf1x16(1.0f);
                const size_t base = (static_cast<size_t>(y) * width + x) * 4u;
                outHalfRGBA[base + 0u] = halfVal;
                outHalfRGBA[base + 1u] = halfVal;
                outHalfRGBA[base + 2u] = halfVal;
                outHalfRGBA[base + 3u] = halfOne;
            }
        }
        return true;
    }
} // namespace Kite
