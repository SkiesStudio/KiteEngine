#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteSpline/SplineCurve.hpp>
#include <cstdint>
#include <vector>

namespace KiteSpline {

struct DeformedMeshChunk {
    std::uint32_t ChunkIndex = 0u;
    std::vector<Kite::SDK::ProceduralVertexPOD> Vertices;
    std::vector<std::uint32_t> Indices;
    float LocalBoundsMin[3]{0.0f, 0.0f, 0.0f};
    float LocalBoundsMax[3]{0.0f, 0.0f, 0.0f};
};

struct SplineMeshDeformOptions {
    float CustomSpacing = 0.0f;
    SplineDeformAxis DeformAxis = SplineDeformAxis::AutoLongest;
    bool ScaleToSplineWidth = false;
    float LateralOffset = 0.0f;
    float VerticalOffset = 0.0f;
    float RangeStart01 = 0.0f;
    float RangeEnd01 = 1.0f;
    float ChunkLength = 0.0f;

    const std::vector<Kite::SDK::ProceduralVertexPOD>* StartCapVertices = nullptr;
    const std::vector<std::uint32_t>* StartCapIndices = nullptr;
    const float* StartCapBoundsMin3 = nullptr;
    const float* StartCapBoundsMax3 = nullptr;

    const std::vector<Kite::SDK::ProceduralVertexPOD>* EndCapVertices = nullptr;
    const std::vector<std::uint32_t>* EndCapIndices = nullptr;
    const float* EndCapBoundsMin3 = nullptr;
    const float* EndCapBoundsMax3 = nullptr;
};

struct DeformedMeshResult {
    std::vector<Kite::SDK::ProceduralVertexPOD> Vertices;
    std::vector<std::uint32_t> Indices;
    std::vector<DeformedMeshChunk> Chunks;
    float LocalBoundsMin[3]{0.0f, 0.0f, 0.0f};
    float LocalBoundsMax[3]{0.0f, 0.0f, 0.0f};
    std::vector<float> PhysicsVerticesXYZ;
    std::vector<std::uint32_t> PhysicsIndices;
};

struct alignas(16) GPUSplineSamplePOD {
    float PositionAndArcLength[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
    float TangentAndRoll[4]{ 0.0f, 0.0f, 1.0f, 0.0f };
    float UpAndWidthScale[4]{ 0.0f, 1.0f, 0.0f, 1.0f };
    float RightAndHeightScale[4]{ 1.0f, 0.0f, 0.0f, 1.0f };
};
static_assert(sizeof(GPUSplineSamplePOD) == 64);

class SplineMeshDeformer {
public:
    static DeformedMeshResult DeformAlongSpline(
        const SplineArcLengthTable& localTable,
        const std::vector<Kite::SDK::ProceduralVertexPOD>& sourceVertices,
        const std::vector<std::uint32_t>& sourceIndices,
        const float sourceBoundsMin3[3],
        const float sourceBoundsMax3[3],
        const SplineMeshDeformOptions& options);

    static DeformedMeshResult DeformAlongSpline(
        const SplineArcLengthTable& localTable,
        const std::vector<Kite::SDK::ProceduralVertexPOD>& sourceVertices,
        const std::vector<std::uint32_t>& sourceIndices,
        const float sourceBoundsMin3[3],
        const float sourceBoundsMax3[3],
        float customSpacing = 0.0f,
        SplineDeformAxis deformAxis = SplineDeformAxis::AutoLongest);

    static std::vector<GPUSplineSamplePOD> BuildGPUSplineFrames(
        const SplineArcLengthTable& localTable,
        std::uint32_t sampleCount = 64u);
};

} // namespace KiteSpline
