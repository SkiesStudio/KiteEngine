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

struct AxisMapping {
    int FwdComp = 2;
    int LatComp = 0;
    float FwdSign = 1.0f;
    float PosLatSign = -1.0f;
    float DirLatSign = -1.0f;
    float MinFwd = 0.0f;
    float MaxFwd = 0.0f;
};

AxisMapping ResolveAxisMapping(SplineDeformAxis axis,
                               const float bmin[3],
                               const float bmax[3]) {
    SplineDeformAxis resolved = axis;
    if (resolved == SplineDeformAxis::AutoLongest) {
        const float spanX = bmax[0] - bmin[0];
        const float spanZ = bmax[2] - bmin[2];
        resolved = (spanZ >= spanX) ? SplineDeformAxis::PosZ : SplineDeformAxis::PosX;
    }

    // All 4 presets keep det([d/dx | d/dy | d/dz]) == +1 against the spline frame (Right x Tangent = Up).
    AxisMapping m{};
    switch (resolved) {
    case SplineDeformAxis::NegZ:
        m = {2, 0, -1.0f, 1.0f, 1.0f, bmin[2], bmax[2]};
        break;
    case SplineDeformAxis::PosX:
        m = {0, 2, 1.0f, 1.0f, 1.0f, bmin[0], bmax[0]};
        break;
    case SplineDeformAxis::NegX:
        m = {0, 2, -1.0f, -1.0f, -1.0f, bmin[0], bmax[0]};
        break;
    case SplineDeformAxis::PosZ:
    default:
        m = {2, 0, 1.0f, -1.0f, -1.0f, bmin[2], bmax[2]};
        break;
    }
    return m;
}

} // namespace

DeformedMeshResult SplineMeshDeformer::DeformAlongSpline(
    const SplineArcLengthTable& localTable,
    const std::vector<Kite::SDK::ProceduralVertexPOD>& sourceVertices,
    const std::vector<std::uint32_t>& sourceIndices,
    const float sourceBoundsMin3[3],
    const float sourceBoundsMax3[3],
    float customSpacing,
    SplineDeformAxis deformAxis) {
    DeformedMeshResult out{};
    const float totalLen = localTable.TotalLength();
    if (totalLen <= 1e-4f || sourceVertices.empty() || sourceIndices.size() < 3u ||
        !sourceBoundsMin3 || !sourceBoundsMax3) {
        return out;
    }

    const AxisMapping am = ResolveAxisMapping(deformAxis, sourceBoundsMin3, sourceBoundsMax3);
    const float rawPieceLen = std::max(0.05f, am.MaxFwd - am.MinFwd);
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

    const float stretchScale = (customSpacing <= 1e-3f && instanceCount > 0u)
        ? (totalLen / (static_cast<float>(instanceCount) * rawPieceLen))
        : 1.0f;

    for (std::uint32_t inst = 0u; inst < instanceCount; ++inst) {
        const float startDist = static_cast<float>(inst) * stepLen * stretchScale;
        if (!localTable.IsClosedLoop() && startDist > totalLen + 1e-3f) break;

        const std::uint32_t baseVert = static_cast<std::uint32_t>(out.Vertices.size());
        for (const auto& sv : sourceVertices) {
            const float rawFwd = (am.FwdSign > 0.0f)
                ? (sv.Position[am.FwdComp] - am.MinFwd)
                : (am.MaxFwd - sv.Position[am.FwdComp]);
            const float localFwd = rawFwd * stretchScale;
            const float localLat = sv.Position[am.LatComp] * am.PosLatSign;
            const float localVert = sv.Position[1];

            const float sampleDist = localTable.IsClosedLoop()
                ? (startDist + localFwd)
                : std::clamp(startDist + localFwd, 0.0f, totalLen);
            const SplineFrameSample frame = localTable.SampleAtDistance(sampleDist);

            const float nFwd = sv.Normal[am.FwdComp] * am.FwdSign;
            const float nLat = sv.Normal[am.LatComp] * am.DirLatSign;
            const float nVert = sv.Normal[1];

            const float tFwd = sv.Tangent[am.FwdComp] * am.FwdSign;
            const float tLat = sv.Tangent[am.LatComp] * am.DirLatSign;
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
