#pragma once
#include <Kite/Export.hpp>

#include <Kite/VFXCommon.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Kite {

    enum class VFXCurveInterpolation : uint8_t {
        Step = 0,
        Linear = 1,
        CubicHermite = 2
    };

    struct VFXCurveKey {
        float Time = 0.0f;
        float Value = 1.0f;
        float InTangent = 0.0f;
        float OutTangent = 0.0f;
        VFXCurveInterpolation Mode = VFXCurveInterpolation::Linear;

        bool operator==(const VFXCurveKey&) const = default;
    };

    struct VFXScalarCurve {
        std::vector<VFXCurveKey> Keys;

        KITE_API float Evaluate(float t) const;
        KITE_API bool Validate(std::vector<std::string>& outErrors, const std::string& label = "Curve") const;
        bool operator==(const VFXScalarCurve&) const = default;

        KITE_API static VFXScalarCurve FromConstant(float value);
        KITE_API static VFXScalarCurve FromLinear(float startValue, float endValue);
        KITE_API static VFXScalarCurve FromFloatCurve(const FloatCurve& legacy, uint32_t sampleCount = 16);
    };

    enum class VFXDistributionMode : uint8_t {
        Constant = 0,
        UniformRange = 1,
        Curve = 2,
        RandomBetweenTwoCurves = 3
    };

    struct VFXFloatDistribution {
        VFXDistributionMode Mode = VFXDistributionMode::Constant;
        float ConstantValue = 1.0f;
        float MinValue = 1.0f;
        float MaxValue = 1.0f;
        VFXScalarCurve MinCurve = VFXScalarCurve::FromConstant(1.0f);
        VFXScalarCurve MaxCurve = VFXScalarCurve::FromConstant(1.0f);

        KITE_API float Evaluate(float normalizedLifetime, float birthFraction) const;
        KITE_API bool Validate(std::vector<std::string>& outErrors, const std::string& label = "Distribution") const;
        bool operator==(const VFXFloatDistribution&) const = default;

        KITE_API static VFXFloatDistribution MakeConstant(float v);
        KITE_API static VFXFloatDistribution MakeUniformRange(float minV, float maxV);
        KITE_API static VFXFloatDistribution MakeCurve(const VFXScalarCurve& curve);
        KITE_API static VFXFloatDistribution MakeRandomBetweenTwoCurves(const VFXScalarCurve& minC, const VFXScalarCurve& maxC);
    };

    // Scene-linear RGB helpers (IEC 61966-2-1)
    float SrgbToLinearChannel(float c) noexcept;
    float LinearToSrgbChannel(float c) noexcept;
    glm::vec3 SrgbToLinear(const glm::vec3& srgb) noexcept;
    glm::vec3 LinearToSrgb(const glm::vec3& linear) noexcept;

    struct VFXColorStop {
        float Time = 0.0f;
        glm::vec3 LinearRGB{1.0f};

        bool operator==(const VFXColorStop&) const = default;
    };

    struct VFXAlphaStop {
        float Time = 0.0f;
        float Alpha = 1.0f;

        bool operator==(const VFXAlphaStop&) const = default;
    };

    struct VFXColorAlphaGradient {
        std::vector<VFXColorStop> ColorStops;
        std::vector<VFXAlphaStop> AlphaStops;

        KITE_API VFXColorAlphaGradient();
        KITE_API glm::vec4 EvaluateLinear(float t) const;
        KITE_API bool Validate(std::vector<std::string>& outErrors, const std::string& label = "ColorAlphaGradient") const;
        bool operator==(const VFXColorAlphaGradient&) const = default;

        KITE_API static VFXColorAlphaGradient FromColorGradient(const ColorGradient& grad, bool inputIsSrgb = true);
    };

    // IEEE-754 binary16 conversion & 1D RGBA16F LUT packer
    KITE_API uint16_t FloatToHalf(float value) noexcept;
    KITE_API float HalfToFloat(uint16_t bits) noexcept;

    inline constexpr char kVFXCurveLutKTDCDomain[4] = { 'V', 'F', 'X', 'C' };
    inline constexpr char kVFXCurveLutSectionFourCC[4] = { 'V', 'C', 'R', 'V' };
    inline constexpr uint32_t kVFXCurveLutSchemaVersion = 1u;

    class VFXLutAtlas {
    public:
        KITE_API explicit VFXLutAtlas(uint32_t width = 128);

        KITE_API void Clear();
        KITE_API uint32_t AddScalarCurveRow(const VFXScalarCurve& r,
                                            const VFXScalarCurve* g = nullptr,
                                            const VFXScalarCurve* b = nullptr,
                                            const VFXScalarCurve* a = nullptr);
        KITE_API uint32_t AddDualCurveRow(const VFXFloatDistribution& distA,
                                          const VFXFloatDistribution* distB = nullptr);
        KITE_API uint32_t AddLinearGradientRow(const VFXColorAlphaGradient& gradient);

        KITE_API glm::vec4 SampleRow(uint32_t rowIndex, float t) const;

        uint32_t GetWidth() const { return m_Width; }
        uint32_t GetRowCount() const { return m_RowCount; }
        const std::vector<uint16_t>& GetRGBA16FData() const { return m_Data; }
        KITE_API uint64_t ComputeHash() const;

        KITE_API bool SerializeVCRVSection(std::vector<uint8_t>& outBytes, std::string* outDiag = nullptr) const;
        KITE_API bool DeserializeVCRVSection(std::span<const uint8_t> bytes, std::string* outDiag = nullptr);
        KITE_API bool SerializeToKTDC(std::vector<uint8_t>& outBytes, std::string* outDiag = nullptr) const;
        KITE_API bool DeserializeFromKTDC(std::span<const uint8_t> bytes, std::string* outDiag = nullptr);

        bool operator==(const VFXLutAtlas&) const = default;

    private:
        uint32_t AppendRow(const std::vector<glm::vec4>& texels);

        uint32_t m_Width = 128;
        uint32_t m_RowCount = 0;
        std::vector<uint16_t> m_Data;
    };

} // namespace Kite
