#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteSpline/NativeSpline.hpp>
#include <array>
#include <cstdint>
#include <vector>

namespace KiteSpline {

struct SplineFrameSample {
    float Position[3]{0.0f, 0.0f, 0.0f};
    float Tangent[3]{0.0f, 0.0f, 1.0f};
    float Up[3]{0.0f, 1.0f, 0.0f};
    float Right[3]{1.0f, 0.0f, 0.0f};
    float Distance = 0.0f;
    float Param = 0.0f;
    float Width = 8.0f;
    float RollDeg = 0.0f;
    float HeightScale = 1.0f;
    std::array<float, kSplineMaxCustomAttributes> CustomAttributes{};
    std::uint32_t SurfaceTagId = 0u;
    bool ClosedLoop = false;
};

struct SplineLUTEntry {
    float Position[3]{0.0f, 0.0f, 0.0f};
    float Tangent[3]{0.0f, 0.0f, 1.0f};
    float BaseRight[3]{1.0f, 0.0f, 0.0f};
    float Right[3]{1.0f, 0.0f, 0.0f};
    float Up[3]{0.0f, 1.0f, 0.0f};
    float Distance = 0.0f;
    float Param = 0.0f;
    float Width = 8.0f;
    float RollDeg = 0.0f;
    float HeightScale = 1.0f;
    std::array<float, kSplineMaxCustomAttributes> CustomAttributes{};
    std::uint32_t SurfaceTagId = 0u;
};

class SplineArcLengthTable {
public:
    void Build(const NativeSpline& spline,
               const Kite::SDK::Transform& worldTransform,
               std::uint32_t samplesPerSegment = 16u);

    void BuildLocal(const NativeSpline& spline, std::uint32_t samplesPerSegment = 16u);

    float TotalLength() const { return m_TotalLength; }
    bool IsClosedLoop() const { return m_ClosedLoop; }
    const std::vector<SplineLUTEntry>& Entries() const { return m_Entries; }

    SplineFrameSample SampleAtDistance(float distance) const;
    SplineFrameSample SampleAtParam(float t01) const;
    SplineFrameSample ClosestPoint(const float worldPos3[3]) const;

    void ComputeBounds(float outMin3[3], float outMax3[3]) const;

    std::vector<Kite::SDK::Transform> SampleScatterTransforms(
        float spacing,
        float lateralOffset = 0.0f,
        bool alignToTangent = true,
        SplineForwardAxis forwardAxis = SplineForwardAxis::NegZ) const;

    static void FrameToQuaternionWxyz(const float right3[3],
                                        const float up3[3],
                                        const float tangent3[3],
                                        float outQuatWxyz4[4],
                                        SplineForwardAxis forwardAxis = SplineForwardAxis::NegZ);

private:
    struct SegmentBVHNode {
        float Min[3]{0.0f, 0.0f, 0.0f};
        float Max[3]{0.0f, 0.0f, 0.0f};
        std::uint32_t LeftOrFirst = 0u;
        std::uint32_t RightChild = 0u;
        std::uint32_t Count = 0u;
    };

    SplineFrameSample InterpolatePair(std::size_t i0, std::size_t i1, float alpha, float distance) const;
    void BuildSegmentBVH();

    std::vector<SplineLUTEntry> m_Entries;
    std::vector<SegmentBVHNode> m_BVHNodes;
    std::vector<std::uint32_t> m_BVHSegIndices;
    float m_CachedBoundsMin[3]{0.0f, 0.0f, 0.0f};
    float m_CachedBoundsMax[3]{0.0f, 0.0f, 0.0f};
    bool m_HasCachedBounds = false;
    float m_TotalLength = 0.0f;
    bool m_ClosedLoop = false;
};

void AutoComputeKnotTangents(NativeSpline& spline);
void EnforceKnotTangentConstraint(SplineControlPoint& cp, bool editedOutTangent);
bool InsertPointOnSegment(NativeSpline& spline, float localDistance, std::uint32_t* outInsertedIndex = nullptr);
void ReverseSpline(NativeSpline& spline);
bool ResampleUniform(NativeSpline& spline, float spacingMeters);
bool SimplifyRDP(NativeSpline& spline, float epsilonMeters);
bool SmoothPositions(NativeSpline& spline, std::uint32_t iterations = 1u, float factor = 0.5f);

} // namespace KiteSpline
