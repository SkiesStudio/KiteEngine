#include <KiteSpline/SplineMeshDeformer.hpp>
#include <algorithm>
#include <cmath>

namespace KiteSpline {
namespace {

void NormalizeVec3(float v[3], float fbX, float fbY, float fbZ) {
    const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (std::isfinite(len) && len > 1e-6f) {
        const float inv = 1.0f / len;
        v[0] *= inv;
        v[1] *= inv;
        v[2] *= inv;
    } else {
        v[0] = fbX;
        v[1] = fbY;
        v[2] = fbZ;
    }
}

} // namespace

DeformedMeshResult SplineMeshDeformer::DeformAlongSpline(
    const SplineArcLengthTable& localTable,
    const std::vector<Kite::SDK::ProceduralVertexPOD>& sourceVertices,
    const std::vector<std::uint32_t>& sourceIndices,
    const float sourceBoundsMin3[3],
    const float sourceBoundsMax3[3],
    float customSpacing) {
    DeformedMeshResult out{};
    const float totalLen = localTable.TotalLength();
    if (totalLen <= 1e-4f || sourceVertices.empty() || sourceIndices.size() < 3u ||
        !sourceBoundsMin3 || !sourceBoundsMax3) {
        return out;
    }

    const float spanX = sourceBoundsMax3[0] - sourceBoundsMin3[0];
    const float spanZ = sourceBoundsMax3[2] - sourceBoundsMin3[2];
    const bool forwardIsZ = (spanZ >= 1e-3f) || (spanZ >= spanX);
    const float minFwd = forwardIsZ ? sourceBoundsMin3[2] : sourceBoundsMin3[0];
    const float maxFwd = forwardIsZ ? sourceBoundsMax3[2] : sourceBoundsMax3[0];
    const float rawPieceLen = std::max(0.05f, maxFwd - minFwd);
    const float stepLen = (customSpacing > 1e-3f) ? customSpacing : rawPieceLen;
    const std::uint32_t instanceCount = std::clamp(
        static_cast<std::uint32_t>(std::ceil(totalLen / stepLen)),
        1u,
        2048u);

    const std::size_t vPerPiece = sourceVertices.size();
    const std::size_t iPerPiece = sourceIndices.size();
    out.Vertices.reserve(instanceCount * vPerPiece);
    out.Indices.reserve(instanceCount * iPerPiece);
    out.PhysicsVerticesXYZ.reserve(instanceCount * vPerPiece * 3u);

    out.LocalBoundsMin[0] = out.LocalBoundsMin[1] = out.LocalBoundsMin[2] = 1e20f;
    out.LocalBoundsMax[0] = out.LocalBoundsMax[1] = out.LocalBoundsMax[2] = -1e20f;

    // Stretch/fit slightly only when tiling seamlessly without custom gaps so end meets curve end.
    const float stretchScale = (customSpacing <= 1e-3f && instanceCount > 0u)
        ? (totalLen / (static_cast<float>(instanceCount) * rawPieceLen))
        : 1.0f;

    for (std::uint32_t inst = 0u; inst < instanceCount; ++inst) {
        const float startDist = static_cast<float>(inst) * stepLen * stretchScale;
        if (!localTable.IsClosedLoop() && startDist > totalLen + 1e-3f) break;

        const std::uint32_t baseVert = static_cast<std::uint32_t>(out.Vertices.size());
        for (const auto& sv : sourceVertices) {
            const float localFwd = ((forwardIsZ ? sv.Position[2] : sv.Position[0]) - minFwd) * stretchScale;
            const float localLat = forwardIsZ ? sv.Position[0] : -sv.Position[2];
            const float localVert = sv.Position[1];

            const float sampleDist = localTable.IsClosedLoop()
                ? (startDist + localFwd)
                : std::clamp(startDist + localFwd, 0.0f, totalLen);
            const SplineFrameSample frame = localTable.SampleAtDistance(sampleDist);

            const float nFwd = forwardIsZ ? sv.Normal[2] : sv.Normal[0];
            const float nLat = forwardIsZ ? sv.Normal[0] : -sv.Normal[2];
            const float nVert = sv.Normal[1];

            const float tFwd = forwardIsZ ? sv.Tangent[2] : sv.Tangent[0];
            const float tLat = forwardIsZ ? sv.Tangent[0] : -sv.Tangent[2];
            const float tVert = sv.Tangent[1];

            Kite::SDK::ProceduralVertexPOD dv{};
            for (int c = 0; c < 3; ++c) {
                dv.Position[c] = frame.Position[c] +
                                 frame.Right[c] * localLat +
                                 frame.Up[c] * localVert;
                dv.Normal[c] = frame.Right[c] * nLat +
                               frame.Up[c] * nVert +
                               frame.Tangent[c] * nFwd;
                dv.Tangent[c] = frame.Right[c] * tLat +
                                frame.Up[c] * tVert +
                                frame.Tangent[c] * tFwd;
                out.LocalBoundsMin[c] = std::min(out.LocalBoundsMin[c], dv.Position[c]);
                out.LocalBoundsMax[c] = std::max(out.LocalBoundsMax[c], dv.Position[c]);
                out.PhysicsVerticesXYZ.push_back(dv.Position[c]);
            }
            NormalizeVec3(dv.Normal, 0.0f, 1.0f, 0.0f);
            NormalizeVec3(dv.Tangent, 1.0f, 0.0f, 0.0f);
            dv.Tangent[3] = sv.Tangent[3];
            dv.TexCoord[0] = sv.TexCoord[0];
            dv.TexCoord[1] = sv.TexCoord[1];
            std::copy(sv.Color, sv.Color + 4, dv.Color);
            out.Vertices.push_back(dv);
        }

        for (const std::uint32_t idx : sourceIndices) {
            out.Indices.push_back(baseVert + idx);
        }
    }

    if (!out.Vertices.empty()) {
        for (int c = 0; c < 3; ++c) {
            if (out.LocalBoundsMax[c] - out.LocalBoundsMin[c] < 0.05f) {
                out.LocalBoundsMin[c] -= 0.05f;
                out.LocalBoundsMax[c] += 0.05f;
            }
        }
        out.PhysicsIndices = out.Indices;
    }

    return out;
}

} // namespace KiteSpline
