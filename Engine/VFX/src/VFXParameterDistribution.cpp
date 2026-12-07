#include <Kite/VFXParameterDistribution.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace Kite {

    float SrgbToLinearChannel(float c) noexcept {
        c = std::clamp(c, 0.0f, 1.0f);
        if (c <= 0.04045f) {
            return c / 12.92f;
        }
        return std::pow((c + 0.055f) / 1.055f, 2.4f);
    }

    float LinearToSrgbChannel(float c) noexcept {
        c = std::clamp(c, 0.0f, 1.0f);
        if (c <= 0.0031308f) {
            return c * 12.92f;
        }
        return 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    }

    glm::vec3 SrgbToLinear(const glm::vec3& srgb) noexcept {
        return glm::vec3(SrgbToLinearChannel(srgb.x), SrgbToLinearChannel(srgb.y), SrgbToLinearChannel(srgb.z));
    }

    glm::vec3 LinearToSrgb(const glm::vec3& linear) noexcept {
        return glm::vec3(LinearToSrgbChannel(linear.x), LinearToSrgbChannel(linear.y), LinearToSrgbChannel(linear.z));
    }

    float VFXScalarCurve::Evaluate(float t) const {
        if (Keys.empty()) return 1.0f;
        t = std::clamp(t, 0.0f, 1.0f);
        if (Keys.size() == 1 || t <= Keys.front().Time) return Keys.front().Value;
        if (t >= Keys.back().Time) return Keys.back().Value;

        for (size_t i = 0; i + 1 < Keys.size(); ++i) {
            const auto& k0 = Keys[i];
            const auto& k1 = Keys[i + 1];
            if (t >= k0.Time && t <= k1.Time) {
                const float dt = k1.Time - k0.Time;
                if (dt <= 1e-6f) return k0.Value;
                if (k0.Mode == VFXCurveInterpolation::Step) {
                    return k0.Value;
                }
                const float u = std::clamp((t - k0.Time) / dt, 0.0f, 1.0f);
                if (k0.Mode == VFXCurveInterpolation::Linear) {
                    return glm::mix(k0.Value, k1.Value, u);
                }
                // Cubic Hermite spline scaled by segment length dt
                const float u2 = u * u;
                const float u3 = u2 * u;
                const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
                const float h10 = u3 - 2.0f * u2 + u;
                const float h01 = -2.0f * u3 + 3.0f * u2;
                const float h11 = u3 - u2;
                return h00 * k0.Value + h10 * dt * k0.OutTangent + h01 * k1.Value + h11 * dt * k1.InTangent;
            }
        }
        return Keys.back().Value;
    }

    bool VFXScalarCurve::Validate(std::vector<std::string>& outErrors, const std::string& label) const {
        bool ok = true;
        float prevTime = -1.0f;
        for (size_t i = 0; i < Keys.size(); ++i) {
            const auto& k = Keys[i];
            if (!std::isfinite(k.Time) || k.Time < 0.0f || k.Time > 1.0f) {
                outErrors.push_back(label + " key " + std::to_string(i) + " has Time outside [0, 1].");
                ok = false;
            }
            if (k.Time < prevTime) {
                outErrors.push_back(label + " keys must be monotonic non-decreasing in Time.");
                ok = false;
            }
            prevTime = k.Time;
            if (!std::isfinite(k.Value) || !std::isfinite(k.InTangent) || !std::isfinite(k.OutTangent)) {
                outErrors.push_back(label + " key " + std::to_string(i) + " has non-finite Value or tangent.");
                ok = false;
            }
            if (static_cast<uint32_t>(k.Mode) > static_cast<uint32_t>(VFXCurveInterpolation::CubicHermite)) {
                outErrors.push_back(label + " key " + std::to_string(i) + " has unknown interpolation mode.");
                ok = false;
            }
        }
        return ok;
    }

    VFXScalarCurve VFXScalarCurve::FromConstant(float value) {
        VFXScalarCurve c;
        c.Keys = {
            {0.0f, value, 0.0f, 0.0f, VFXCurveInterpolation::Linear},
            {1.0f, value, 0.0f, 0.0f, VFXCurveInterpolation::Linear}
        };
        return c;
    }

    VFXScalarCurve VFXScalarCurve::FromLinear(float startValue, float endValue) {
        VFXScalarCurve c;
        const float slope = endValue - startValue;
        c.Keys = {
            {0.0f, startValue, slope, slope, VFXCurveInterpolation::Linear},
            {1.0f, endValue, slope, slope, VFXCurveInterpolation::Linear}
        };
        return c;
    }

    VFXScalarCurve VFXScalarCurve::FromFloatCurve(const FloatCurve& legacy, uint32_t sampleCount) {
        VFXScalarCurve c;
        sampleCount = std::max(sampleCount, 2u);
        c.Keys.reserve(sampleCount);
        for (uint32_t i = 0; i < sampleCount; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(sampleCount - 1u);
            VFXCurveKey key;
            key.Time = t;
            key.Value = legacy.Evaluate(t);
            key.Mode = VFXCurveInterpolation::Linear;
            c.Keys.push_back(key);
        }
        return c;
    }

    float VFXFloatDistribution::Evaluate(float normalizedLifetime, float birthFraction) const {
        const float frac = std::clamp(birthFraction, 0.0f, 1.0f);
        switch (Mode) {
            case VFXDistributionMode::Constant:
                return ConstantValue;
            case VFXDistributionMode::UniformRange:
                return (MinValue >= MaxValue) ? MinValue : glm::mix(MinValue, MaxValue, frac);
            case VFXDistributionMode::Curve:
                return MinCurve.Evaluate(normalizedLifetime);
            case VFXDistributionMode::RandomBetweenTwoCurves:
                return glm::mix(MinCurve.Evaluate(normalizedLifetime),
                                MaxCurve.Evaluate(normalizedLifetime),
                                frac);
        }
        return ConstantValue;
    }

    bool VFXFloatDistribution::Validate(std::vector<std::string>& outErrors, const std::string& label) const {
        bool ok = true;
        if (static_cast<uint32_t>(Mode) > static_cast<uint32_t>(VFXDistributionMode::RandomBetweenTwoCurves)) {
            outErrors.push_back(label + " has invalid distribution mode.");
            return false;
        }
        if (!std::isfinite(ConstantValue) || !std::isfinite(MinValue) || !std::isfinite(MaxValue)) {
            outErrors.push_back(label + " has non-finite scalar bounds.");
            ok = false;
        }
        if (MinValue > MaxValue) {
            outErrors.push_back(label + " has inverted range (MinValue > MaxValue).");
            ok = false;
        }
        if (!MinCurve.Validate(outErrors, label + ".MinCurve")) ok = false;
        if (!MaxCurve.Validate(outErrors, label + ".MaxCurve")) ok = false;
        return ok;
    }

    VFXFloatDistribution VFXFloatDistribution::MakeConstant(float v) {
        VFXFloatDistribution d;
        d.Mode = VFXDistributionMode::Constant;
        d.ConstantValue = v;
        d.MinValue = v;
        d.MaxValue = v;
        d.MinCurve = VFXScalarCurve::FromConstant(v);
        d.MaxCurve = d.MinCurve;
        return d;
    }

    VFXFloatDistribution VFXFloatDistribution::MakeUniformRange(float minV, float maxV) {
        VFXFloatDistribution d;
        d.Mode = VFXDistributionMode::UniformRange;
        d.ConstantValue = minV;
        d.MinValue = minV;
        d.MaxValue = maxV;
        d.MinCurve = VFXScalarCurve::FromConstant(minV);
        d.MaxCurve = VFXScalarCurve::FromConstant(maxV);
        return d;
    }

    VFXFloatDistribution VFXFloatDistribution::MakeCurve(const VFXScalarCurve& curve) {
        VFXFloatDistribution d;
        d.Mode = VFXDistributionMode::Curve;
        d.MinCurve = curve;
        d.MaxCurve = curve;
        return d;
    }

    VFXFloatDistribution VFXFloatDistribution::MakeRandomBetweenTwoCurves(const VFXScalarCurve& minC, const VFXScalarCurve& maxC) {
        VFXFloatDistribution d;
        d.Mode = VFXDistributionMode::RandomBetweenTwoCurves;
        d.MinCurve = minC;
        d.MaxCurve = maxC;
        return d;
    }

    VFXColorAlphaGradient::VFXColorAlphaGradient() {
        ColorStops = { {0.0f, glm::vec3(1.0f)}, {1.0f, glm::vec3(1.0f)} };
        AlphaStops = { {0.0f, 1.0f}, {1.0f, 0.0f} };
    }

    glm::vec4 VFXColorAlphaGradient::EvaluateLinear(float t) const {
        t = std::clamp(t, 0.0f, 1.0f);
        glm::vec3 rgb(1.0f);
        if (!ColorStops.empty()) {
            if (ColorStops.size() == 1 || t <= ColorStops.front().Time) {
                rgb = ColorStops.front().LinearRGB;
            } else if (t >= ColorStops.back().Time) {
                rgb = ColorStops.back().LinearRGB;
            } else {
                for (size_t i = 0; i + 1 < ColorStops.size(); ++i) {
                    if (t >= ColorStops[i].Time && t <= ColorStops[i + 1].Time) {
                        const float span = ColorStops[i + 1].Time - ColorStops[i].Time;
                        const float u = (span > 1e-6f) ? std::clamp((t - ColorStops[i].Time) / span, 0.0f, 1.0f) : 0.0f;
                        rgb = glm::mix(ColorStops[i].LinearRGB, ColorStops[i + 1].LinearRGB, u);
                        break;
                    }
                }
            }
        }

        float alpha = 1.0f;
        if (!AlphaStops.empty()) {
            if (AlphaStops.size() == 1 || t <= AlphaStops.front().Time) {
                alpha = AlphaStops.front().Alpha;
            } else if (t >= AlphaStops.back().Time) {
                alpha = AlphaStops.back().Alpha;
            } else {
                for (size_t i = 0; i + 1 < AlphaStops.size(); ++i) {
                    if (t >= AlphaStops[i].Time && t <= AlphaStops[i + 1].Time) {
                        const float span = AlphaStops[i + 1].Time - AlphaStops[i].Time;
                        const float u = (span > 1e-6f) ? std::clamp((t - AlphaStops[i].Time) / span, 0.0f, 1.0f) : 0.0f;
                        alpha = glm::mix(AlphaStops[i].Alpha, AlphaStops[i + 1].Alpha, u);
                        break;
                    }
                }
            }
        }

        return glm::vec4(rgb, alpha);
    }

    bool VFXColorAlphaGradient::Validate(std::vector<std::string>& outErrors, const std::string& label) const {
        bool ok = true;
        float prevColorTime = -1.0f;
        for (size_t i = 0; i < ColorStops.size(); ++i) {
            const auto& s = ColorStops[i];
            if (!std::isfinite(s.Time) || s.Time < 0.0f || s.Time > 1.0f || s.Time < prevColorTime) {
                outErrors.push_back(label + " color stop " + std::to_string(i) + " has invalid or non-monotonic Time.");
                ok = false;
            }
            prevColorTime = s.Time;
            if (!std::isfinite(s.LinearRGB.x) || !std::isfinite(s.LinearRGB.y) || !std::isfinite(s.LinearRGB.z) ||
                s.LinearRGB.x < 0.0f || s.LinearRGB.y < 0.0f || s.LinearRGB.z < 0.0f) {
                outErrors.push_back(label + " color stop " + std::to_string(i) + " has non-finite or negative LinearRGB.");
                ok = false;
            }
        }

        float prevAlphaTime = -1.0f;
        for (size_t i = 0; i < AlphaStops.size(); ++i) {
            const auto& s = AlphaStops[i];
            if (!std::isfinite(s.Time) || s.Time < 0.0f || s.Time > 1.0f || s.Time < prevAlphaTime) {
                outErrors.push_back(label + " alpha stop " + std::to_string(i) + " has invalid or non-monotonic Time.");
                ok = false;
            }
            prevAlphaTime = s.Time;
            if (!std::isfinite(s.Alpha) || s.Alpha < 0.0f || s.Alpha > 1.0f) {
                outErrors.push_back(label + " alpha stop " + std::to_string(i) + " has Alpha outside [0, 1].");
                ok = false;
            }
        }
        return ok;
    }

    VFXColorAlphaGradient VFXColorAlphaGradient::FromColorGradient(const ColorGradient& grad, bool inputIsSrgb) {
        VFXColorAlphaGradient out;
        out.ColorStops.clear();
        out.AlphaStops.clear();

        if (grad.ColorKeys.empty()) {
            out.ColorStops.push_back({0.0f, inputIsSrgb ? SrgbToLinear(glm::vec3(grad.StartColor)) : glm::vec3(grad.StartColor)});
            out.ColorStops.push_back({1.0f, inputIsSrgb ? SrgbToLinear(glm::vec3(grad.EndColor)) : glm::vec3(grad.EndColor)});
        } else {
            for (const auto& ck : grad.ColorKeys) {
                out.ColorStops.push_back({std::clamp(ck.Time, 0.0f, 1.0f),
                                          inputIsSrgb ? SrgbToLinear(ck.Color) : ck.Color});
            }
        }

        if (grad.AlphaKeys.empty()) {
            out.AlphaStops.push_back({0.0f, std::clamp(grad.StartColor.a, 0.0f, 1.0f)});
            out.AlphaStops.push_back({1.0f, std::clamp(grad.EndColor.a, 0.0f, 1.0f)});
        } else {
            for (const auto& ak : grad.AlphaKeys) {
                out.AlphaStops.push_back({std::clamp(ak.Time, 0.0f, 1.0f), std::clamp(ak.Alpha, 0.0f, 1.0f)});
            }
        }

        std::stable_sort(out.ColorStops.begin(), out.ColorStops.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
        std::stable_sort(out.AlphaStops.begin(), out.AlphaStops.end(), [](const auto& a, const auto& b) { return a.Time < b.Time; });
        return out;
    }

    uint16_t FloatToHalf(float value) noexcept {
        if (!std::isfinite(value)) {
            value = 0.0f;
        }
        const uint32_t f = std::bit_cast<uint32_t>(value);
        const uint32_t sign = (f >> 16) & 0x8000u;
        const int32_t exp = static_cast<int32_t>((f >> 23) & 0xFFu) - 127 + 15;
        uint32_t mant = f & 0x7FFFFFu;

        if (exp <= 0) {
            if (exp < -10) {
                return static_cast<uint16_t>(sign);
            }
            mant |= 0x800000u;
            const uint32_t shift = static_cast<uint32_t>(14 - exp);
            uint32_t halfMant = mant >> shift;
            if ((mant >> (shift - 1u)) & 1u) {
                halfMant += 1u;
            }
            return static_cast<uint16_t>(sign | halfMant);
        }
        if (exp >= 31) {
            return static_cast<uint16_t>(sign | 0x7BFFu); // Clamp to finite max half (~65504)
        }
        const uint32_t rounded = (mant + 0x1000u);
        if (rounded & 0x800000u) {
            if (exp + 1 >= 31) {
                return static_cast<uint16_t>(sign | 0x7BFFu);
            }
            return static_cast<uint16_t>(sign | ((static_cast<uint32_t>(exp + 1)) << 10));
        }
        return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | (rounded >> 13));
    }

    float HalfToFloat(uint16_t bits) noexcept {
        const uint32_t sign = (static_cast<uint32_t>(bits) & 0x8000u) << 16;
        uint32_t exp = (bits >> 10) & 0x1Fu;
        uint32_t mant = bits & 0x3FFu;

        if (exp == 0u) {
            if (mant == 0u) {
                return std::bit_cast<float>(sign);
            }
            exp = 1u;
            while ((mant & 0x400u) == 0u) {
                mant <<= 1u;
                --exp;
            }
            mant &= 0x3FFu;
            const uint32_t fExp = (127u - 15u + exp) << 23;
            return std::bit_cast<float>(sign | fExp | (mant << 13));
        }
        if (exp == 31u) {
            return std::bit_cast<float>(sign | 0x7F800000u | (mant << 13));
        }
        const uint32_t fExp = (exp - 15u + 127u) << 23;
        return std::bit_cast<float>(sign | fExp | (mant << 13));
    }

    VFXLutAtlas::VFXLutAtlas(uint32_t width)
        : m_Width(std::max(width, 2u)) {}

    void VFXLutAtlas::Clear() {
        m_RowCount = 0;
        m_Data.clear();
    }

    uint32_t VFXLutAtlas::AppendRow(const std::vector<glm::vec4>& texels) {
        const uint32_t rowIndex = m_RowCount++;
        m_Data.reserve(m_Data.size() + m_Width * 4u);
        for (uint32_t x = 0; x < m_Width; ++x) {
            const glm::vec4& v = texels[x];
            m_Data.push_back(FloatToHalf(v.x));
            m_Data.push_back(FloatToHalf(v.y));
            m_Data.push_back(FloatToHalf(v.z));
            m_Data.push_back(FloatToHalf(v.w));
        }
        return rowIndex;
    }

    uint32_t VFXLutAtlas::AddScalarCurveRow(const VFXScalarCurve& r,
                                            const VFXScalarCurve* g,
                                            const VFXScalarCurve* b,
                                            const VFXScalarCurve* a) {
        std::vector<glm::vec4> texels(m_Width);
        const float denom = static_cast<float>(m_Width - 1u);
        for (uint32_t x = 0; x < m_Width; ++x) {
            const float t = static_cast<float>(x) / denom;
            texels[x] = glm::vec4(
                r.Evaluate(t),
                g ? g->Evaluate(t) : 0.0f,
                b ? b->Evaluate(t) : 0.0f,
                a ? a->Evaluate(t) : 1.0f
            );
        }
        return AppendRow(texels);
    }

    uint32_t VFXLutAtlas::AddDualCurveRow(const VFXFloatDistribution& distA,
                                          const VFXFloatDistribution* distB) {
        std::vector<glm::vec4> texels(m_Width);
        const float denom = static_cast<float>(m_Width - 1u);
        auto evalBounds = [](const VFXFloatDistribution& d, float t, float& outMin, float& outMax) {
            switch (d.Mode) {
                case VFXDistributionMode::Constant:
                    outMin = outMax = d.ConstantValue;
                    break;
                case VFXDistributionMode::UniformRange:
                    outMin = d.MinValue;
                    outMax = d.MaxValue;
                    break;
                case VFXDistributionMode::Curve:
                    outMin = outMax = d.MinCurve.Evaluate(t);
                    break;
                case VFXDistributionMode::RandomBetweenTwoCurves:
                    outMin = d.MinCurve.Evaluate(t);
                    outMax = d.MaxCurve.Evaluate(t);
                    break;
            }
        };
        for (uint32_t x = 0; x < m_Width; ++x) {
            const float t = static_cast<float>(x) / denom;
            float minA = 0.0f, maxA = 0.0f, minB = 0.0f, maxB = 0.0f;
            evalBounds(distA, t, minA, maxA);
            if (distB) {
                evalBounds(*distB, t, minB, maxB);
            }
            texels[x] = glm::vec4(minA, maxA, minB, maxB);
        }
        return AppendRow(texels);
    }

    uint32_t VFXLutAtlas::AddLinearGradientRow(const VFXColorAlphaGradient& gradient) {
        std::vector<glm::vec4> texels(m_Width);
        const float denom = static_cast<float>(m_Width - 1u);
        for (uint32_t x = 0; x < m_Width; ++x) {
            const float t = static_cast<float>(x) / denom;
            texels[x] = gradient.EvaluateLinear(t);
        }
        return AppendRow(texels);
    }

    glm::vec4 VFXLutAtlas::SampleRow(uint32_t rowIndex, float t) const {
        if (rowIndex >= m_RowCount || m_Width == 0) {
            return glm::vec4(0.0f);
        }
        t = std::clamp(t, 0.0f, 1.0f);
        const float coord = t * static_cast<float>(m_Width - 1u);
        const uint32_t x0 = std::min(static_cast<uint32_t>(std::floor(coord)), m_Width - 1u);
        const uint32_t x1 = std::min(x0 + 1u, m_Width - 1u);
        const float frac = coord - static_cast<float>(x0);

        auto load = [&](uint32_t x) {
            const size_t base = (static_cast<size_t>(rowIndex) * m_Width + x) * 4u;
            return glm::vec4(
                HalfToFloat(m_Data[base + 0u]),
                HalfToFloat(m_Data[base + 1u]),
                HalfToFloat(m_Data[base + 2u]),
                HalfToFloat(m_Data[base + 3u])
            );
        };
        return glm::mix(load(x0), load(x1), frac);
    }

    uint64_t VFXLutAtlas::ComputeHash() const {
        uint64_t h = 14695981039346656037ULL;
        const uint32_t dims[2] = {m_Width, m_RowCount};
        const auto* dBytes = reinterpret_cast<const uint8_t*>(dims);
        for (size_t i = 0; i < sizeof(dims); ++i) {
            h ^= dBytes[i];
            h *= 1099511628211ULL;
        }
        const auto* bytes = reinterpret_cast<const uint8_t*>(m_Data.data());
        const size_t byteLen = m_Data.size() * sizeof(uint16_t);
        for (size_t i = 0; i < byteLen; ++i) {
            h ^= bytes[i];
            h *= 1099511628211ULL;
        }
        return h;
    }

    bool VFXLutAtlas::SerializeVCRVSection(std::vector<uint8_t>& outBytes, std::string* outDiag) const {
        outBytes.clear();
        const size_t expectedTexels = static_cast<size_t>(m_Width) * static_cast<size_t>(m_RowCount) * 4u;
        if (m_Width < 2u || m_Data.size() != expectedTexels) {
            if (outDiag) *outDiag = "Invalid VFXLutAtlas buffer size during VCRV serialization";
            return false;
        }
        constexpr uint32_t kVCRVMagic = 0x56524356u; // 'VCRV'
        const uint64_t contentHash = ComputeHash();
        const size_t payloadBytes = expectedTexels * sizeof(uint16_t);
        outBytes.resize(24u + payloadBytes);

        uint8_t* dst = outBytes.data();
        const uint32_t ver = kVFXCurveLutSchemaVersion;
        std::memcpy(dst + 0u, &kVCRVMagic, 4u);
        std::memcpy(dst + 4u, &ver, 4u);
        std::memcpy(dst + 8u, &m_Width, 4u);
        std::memcpy(dst + 12u, &m_RowCount, 4u);
        std::memcpy(dst + 16u, &contentHash, 8u);
        if (payloadBytes > 0u) {
            std::memcpy(dst + 24u, m_Data.data(), payloadBytes);
        }
        return true;
    }

    bool VFXLutAtlas::DeserializeVCRVSection(std::span<const uint8_t> bytes, std::string* outDiag) {
        auto fail = [&](const char* msg) -> bool {
            if (outDiag) *outDiag = msg;
            return false;
        };
        if (bytes.size() < 24u) {
            return fail("Truncated VCRV section header");
        }
        uint32_t magic = 0u, ver = 0u, width = 0u, rows = 0u;
        uint64_t expectedHash = 0ull;
        std::memcpy(&magic, bytes.data() + 0u, 4u);
        std::memcpy(&ver, bytes.data() + 4u, 4u);
        std::memcpy(&width, bytes.data() + 8u, 4u);
        std::memcpy(&rows, bytes.data() + 12u, 4u);
        std::memcpy(&expectedHash, bytes.data() + 16u, 8u);

        constexpr uint32_t kVCRVMagic = 0x56524356u;
        if (magic != kVCRVMagic) return fail("Invalid VCRV section magic");
        if (ver != kVFXCurveLutSchemaVersion) return fail("Unsupported VCRV section schema version");
        if (width < 2u || width > 4096u || rows > 65536u) return fail("VCRV dimensions out of bounds");

        const uint64_t texelHalfs = static_cast<uint64_t>(width) * static_cast<uint64_t>(rows) * 4ull;
        const uint64_t payloadBytes = texelHalfs * sizeof(uint16_t);
        if (bytes.size() != 24u + payloadBytes) {
            return fail("VCRV section byte size mismatch");
        }

        VFXLutAtlas parsed(width);
        parsed.m_RowCount = rows;
        parsed.m_Data.resize(static_cast<size_t>(texelHalfs));
        if (payloadBytes > 0u) {
            std::memcpy(parsed.m_Data.data(), bytes.data() + 24u, static_cast<size_t>(payloadBytes));
        }
        if (parsed.ComputeHash() != expectedHash) {
            return fail("VCRV content hash mismatch");
        }
        *this = std::move(parsed);
        return true;
    }

    bool VFXLutAtlas::SerializeToKTDC(std::vector<uint8_t>& outBytes, std::string* outDiag) const {
        SectionedBinaryWriter::SectionInput sec;
        std::memcpy(sec.FourCC, kVFXCurveLutSectionFourCC, 4u);
        sec.SchemaVersion = kVFXCurveLutSchemaVersion;
        sec.Flags = KTDC_SECTION_MANDATORY;
        if (!SerializeVCRVSection(sec.Data, outDiag)) {
            return false;
        }
        SHA256Digest productKey{};
        const uint64_t h = ComputeHash();
        std::memcpy(productKey.Bytes.data(), &h, sizeof(h));
        return SectionedBinaryWriter::Serialize(
            kVFXCurveLutKTDCDomain, productKey, { std::move(sec) }, outBytes, 0u, outDiag);
    }

    bool VFXLutAtlas::DeserializeFromKTDC(std::span<const uint8_t> bytes, std::string* outDiag) {
        SectionedBinaryReader reader;
        if (!reader.Parse(bytes, kVFXCurveLutKTDCDomain, outDiag) ||
            !reader.ValidateMandatorySections(outDiag)) {
            return false;
        }
        std::span<const uint8_t> vcrvSpan;
        std::string secDiag;
        if (reader.ReadSection(kVFXCurveLutSectionFourCC, kVFXCurveLutSchemaVersion, vcrvSpan, &secDiag) !=
            SectionedBinaryReader::SectionReadStatus::Ok) {
            if (outDiag) *outDiag = secDiag.empty() ? "Missing VCRV section" : secDiag;
            return false;
        }
        return DeserializeVCRVSection(vcrvSpan, outDiag);
    }

} // namespace Kite
