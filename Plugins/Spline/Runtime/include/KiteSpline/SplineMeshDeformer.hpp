#pragma once
#include <Kite/PluginSDK.hpp>
#include <KiteSpline/SplineCurve.hpp>
#include <cstdint>
#include <vector>

namespace KiteSpline {

struct DeformedMeshResult {
    std::vector<Kite::SDK::ProceduralVertexPOD> Vertices;
    std::vector<std::uint32_t> Indices;
    float LocalBoundsMin[3]{0.0f, 0.0f, 0.0f};
    float LocalBoundsMax[3]{0.0f, 0.0f, 0.0f};
    std::vector<float> PhysicsVerticesXYZ;
    std::vector<std::uint32_t> PhysicsIndices;
};

class SplineMeshDeformer {
public:
    static DeformedMeshResult DeformAlongSpline(
        const SplineArcLengthTable& localTable,
        const std::vector<Kite::SDK::ProceduralVertexPOD>& sourceVertices,
        const std::vector<std::uint32_t>& sourceIndices,
        const float sourceBoundsMin3[3],
        const float sourceBoundsMax3[3],
        float customSpacing = 0.0f,
        SplineDeformAxis deformAxis = SplineDeformAxis::AutoLongest);
};

} // namespace KiteSpline
