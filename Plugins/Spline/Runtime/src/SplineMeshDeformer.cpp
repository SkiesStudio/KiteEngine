#include <KiteSpline/SplineMeshDeformer.hpp>
#include <algorithm>
#include <cmath>
#include <map>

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
    float LatSpan = 1.0f;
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
        m = {2, 0, -1.0f, 1.0f, 1.0f, bmin[2], bmax[2], std::max(0.05f, bmax[0] - bmin[0])};
        break;
    case SplineDeformAxis::PosX:
        m = {0, 2, 1.0f, 1.0f, 1.0f, bmin[0], bmax[0], std::max(0.05f, bmax[2] - bmin[2])};
        break;
    case SplineDeformAxis::NegX:
        m = {0, 2, -1.0f, -1.0f, -1.0f, bmin[0], bmax[0], std::max(0.05f, bmax[2] - bmin[2])};
        break;
    case SplineDeformAxis::PosZ:
    default:
        m = {2, 0, 1.0f, -1.0f, -1.0f, bmin[2], bmax[2], std::max(0.05f, bmax[0] - bmin[0])};
        break;
    }
    return m;
}

void ComputeBounds(const std::vector<Kite::SDK::ProceduralVertexPOD>& verts,
                   float outMin[3],
                   float outMax[3]) {
    outMin[0] = outMin[1] = outMin[2] = 1e20f;
    outMax[0] = outMax[1] = outMax[2] = -1e20f;
    for (const auto& v : verts) {
        for (int c = 0; c < 3; ++c) {
            outMin[c] = std::min(outMin[c], v.Position[c]);
            outMax[c] = std::max(outMax[c], v.Position[c]);
        }
    }
    for (int c = 0; c < 3; ++c) {
        if (outMax[c] - outMin[c] < 0.05f) {
            outMin[c] -= 0.05f;
            outMax[c] += 0.05f;
        }
    }
}

void AppendDeformedPiece(const SplineArcLengthTable& localTable,
                       const std::vector<Kite::SDK::ProceduralVertexPOD>& pieceVerts,
                       const std::vector<std::uint32_t>& pieceIndices,
                       const AxisMapping& am,
                       float startDist,
                       float stretchScale,
                       float clampMinDist,
                       float clampMaxDist,
                       bool wrapClosedLoop,
                       const SplineMeshDeformOptions& opts,
                       DeformedMeshResult& outMerged,
                       DeformedMeshChunk& outChunk) {
    const std::uint32_t mergedBase = static_cast<std::uint32_t>(outMerged.Vertices.size());
    const std::uint32_t chunkBase = static_cast<std::uint32_t>(outChunk.Vertices.size());
    const float totalLen = localTable.TotalLength();

    for (const auto& sv : pieceVerts) {
        const float rawFwd = (am.FwdSign > 0.0f)
            ? (sv.Position[am.FwdComp] - am.MinFwd)
            : (am.MaxFwd - sv.Position[am.FwdComp]);
        const float localFwd = rawFwd * stretchScale;
        float sampleDist = startDist + localFwd;
        if (wrapClosedLoop) {
            sampleDist = std::fmod(sampleDist, totalLen);
            if (sampleDist < 0.0f) sampleDist += totalLen;
        } else {
            sampleDist = std::clamp(sampleDist, clampMinDist, clampMaxDist);
        }

        const SplineFrameSample frame = localTable.SampleAtDistance(sampleDist);
        const float latScale = opts.ScaleToSplineWidth ? (frame.Width / am.LatSpan) : 1.0f;
        const float localLat = sv.Position[am.LatComp] * am.PosLatSign * latScale + opts.LateralOffset;
        const float localVert = sv.Position[1] * std::max(0.01f, frame.HeightScale) + opts.VerticalOffset;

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
            outMerged.PhysicsVerticesXYZ.push_back(dv.Position[c]);
        }
        NormalizeVec3(dv.Normal, 0.0f, 1.0f, 0.0f);
        NormalizeVec3(dv.Tangent, 1.0f, 0.0f, 0.0f);
        dv.Tangent[3] = sv.Tangent[3];
        dv.TexCoord[0] = sv.TexCoord[0];
        dv.TexCoord[1] = sv.TexCoord[1];
        std::copy(sv.Color, sv.Color + 4, dv.Color);
        outMerged.Vertices.push_back(dv);
        outChunk.Vertices.push_back(dv);
    }

    for (const std::uint32_t idx : pieceIndices) {
        outMerged.Indices.push_back(mergedBase + idx);
        outChunk.Indices.push_back(chunkBase + idx);
    }
}

} // namespace

DeformedMeshResult SplineMeshDeformer::DeformAlongSpline(
    const SplineArcLengthTable& localTable,
    const std::vector<Kite::SDK::ProceduralVertexPOD>& sourceVertices,
    const std::vector<std::uint32_t>& sourceIndices,
    const float sourceBoundsMin3[3],
    const float sourceBoundsMax3[3],
    const SplineMeshDeformOptions& opts) {
    DeformedMeshResult out{};
    const float totalLen = localTable.TotalLength();
    if (totalLen <= 1e-4f || sourceVertices.empty() || sourceIndices.size() < 3u ||
        !sourceBoundsMin3 || !sourceBoundsMax3) {
        return out;
    }

    const float r0 = std::clamp(opts.RangeStart01, 0.0f, 1.0f);
    const float r1 = std::clamp(opts.RangeEnd01, 0.0f, 1.0f);
    if (r1 <= r0 + 1e-4f) return out;

    const float rangeStartDist = r0 * totalLen;
    const float rangeEndDist = r1 * totalLen;
    const float activeLen = rangeEndDist - rangeStartDist;
    const bool wrapLoop = localTable.IsClosedLoop() && r0 <= 1e-4f && r1 >= 1.0f - 1e-4f;

    const AxisMapping am = ResolveAxisMapping(opts.DeformAxis, sourceBoundsMin3, sourceBoundsMax3);
    const float rawPieceLen = std::max(0.05f, am.MaxFwd - am.MinFwd);
    const float stepLen = (opts.CustomSpacing > 1e-3f) ? opts.CustomSpacing : rawPieceLen;
    const std::uint32_t instanceCount = std::clamp(
        static_cast<std::uint32_t>(std::ceil(activeLen / stepLen)),
        1u,
        2048u);

    const float stretchScale = (opts.CustomSpacing <= 1e-3f && instanceCount > 0u)
        ? (activeLen / (static_cast<float>(instanceCount) * rawPieceLen))
        : 1.0f;

    const std::uint32_t chunkCount = (opts.ChunkLength > 1e-2f && activeLen > opts.ChunkLength)
        ? std::clamp<std::uint32_t>(static_cast<std::uint32_t>(std::ceil(activeLen / opts.ChunkLength)), 1u, 128u)
        : 1u;

    out.Vertices.reserve(instanceCount * sourceVertices.size());
    out.Indices.reserve(instanceCount * sourceIndices.size());
    out.PhysicsVerticesXYZ.reserve(instanceCount * sourceVertices.size() * 3u);

    std::map<std::uint32_t, DeformedMeshChunk> chunkMap;

    if (opts.StartCapVertices && !opts.StartCapVertices->empty() &&
        opts.StartCapIndices && opts.StartCapIndices->size() >= 3u &&
        opts.StartCapBoundsMin3 && opts.StartCapBoundsMax3) {
        const AxisMapping capAm = ResolveAxisMapping(opts.DeformAxis, opts.StartCapBoundsMin3, opts.StartCapBoundsMax3);
        const float capLen = std::max(0.05f, capAm.MaxFwd - capAm.MinFwd);
        const float startCapPos = std::max(0.0f, rangeStartDist - capLen);
        auto& ch0 = chunkMap[0u];
        ch0.ChunkIndex = 0u;
        AppendDeformedPiece(localTable, *opts.StartCapVertices, *opts.StartCapIndices, capAm,
                          startCapPos, 1.0f, 0.0f, totalLen, wrapLoop, opts, out, ch0);
    }

    for (std::uint32_t inst = 0u; inst < instanceCount; ++inst) {
        const float startDist = rangeStartDist + static_cast<float>(inst) * stepLen * stretchScale;
        if (!wrapLoop && startDist > rangeEndDist + 1e-3f) break;

        const float midDist = startDist + 0.5f * rawPieceLen * stretchScale;
        const std::uint32_t chunkIdx = (chunkCount > 1u)
            ? std::min<std::uint32_t>(
                  chunkCount - 1u,
                  static_cast<std::uint32_t>(std::max(0.0f, midDist - rangeStartDist) / opts.ChunkLength))
            : 0u;

        auto& chunk = chunkMap[chunkIdx];
        chunk.ChunkIndex = chunkIdx;
        AppendDeformedPiece(localTable, sourceVertices, sourceIndices, am,
                          startDist, stretchScale, rangeStartDist, rangeEndDist, wrapLoop, opts, out, chunk);
    }

    if (opts.EndCapVertices && !opts.EndCapVertices->empty() &&
        opts.EndCapIndices && opts.EndCapIndices->size() >= 3u &&
        opts.EndCapBoundsMin3 && opts.EndCapBoundsMax3) {
        const AxisMapping capAm = ResolveAxisMapping(opts.DeformAxis, opts.EndCapBoundsMin3, opts.EndCapBoundsMax3);
        const std::uint32_t lastIdx = chunkCount - 1u;
        auto& chLast = chunkMap[lastIdx];
        chLast.ChunkIndex = lastIdx;
        AppendDeformedPiece(localTable, *opts.EndCapVertices, *opts.EndCapIndices, capAm,
                          rangeEndDist, 1.0f, 0.0f, totalLen, wrapLoop, opts, out, chLast);
    }

    for (auto& [idx, ch] : chunkMap) {
        (void)idx;
        if (ch.Vertices.empty() || ch.Indices.empty()) continue;
        ComputeBounds(ch.Vertices, ch.LocalBoundsMin, ch.LocalBoundsMax);
        out.Chunks.push_back(std::move(ch));
    }

    if (!out.Vertices.empty()) {
        ComputeBounds(out.Vertices, out.LocalBoundsMin, out.LocalBoundsMax);
        out.PhysicsIndices = out.Indices;
    }

    return out;
}

DeformedMeshResult SplineMeshDeformer::DeformAlongSpline(
    const SplineArcLengthTable& localTable,
    const std::vector<Kite::SDK::ProceduralVertexPOD>& sourceVertices,
    const std::vector<std::uint32_t>& sourceIndices,
    const float sourceBoundsMin3[3],
    const float sourceBoundsMax3[3],
    float customSpacing,
    SplineDeformAxis deformAxis) {
    SplineMeshDeformOptions opts{};
    opts.CustomSpacing = customSpacing;
    opts.DeformAxis = deformAxis;
    return DeformAlongSpline(localTable, sourceVertices, sourceIndices, sourceBoundsMin3, sourceBoundsMax3, opts);
}

std::vector<GPUSplineSamplePOD> SplineMeshDeformer::BuildGPUSplineFrames(
    const SplineArcLengthTable& localTable,
    std::uint32_t sampleCount) {
    const std::uint32_t count = std::max<std::uint32_t>(2u, sampleCount);
    std::vector<GPUSplineSamplePOD> samples(count);
    const float totalLen = localTable.TotalLength();
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    for (std::uint32_t i = 0u; i < count; ++i) {
        const float u = static_cast<float>(i) / static_cast<float>(count - 1u);
        const float dist = totalLen * u;
        const SplineFrameSample frame = localTable.SampleAtDistance(dist);
        auto& out = samples[i];
        out.PositionAndArcLength[0] = frame.Position[0];
        out.PositionAndArcLength[1] = frame.Position[1];
        out.PositionAndArcLength[2] = frame.Position[2];
        out.PositionAndArcLength[3] = frame.Distance;
        out.TangentAndRoll[0] = frame.Tangent[0];
        out.TangentAndRoll[1] = frame.Tangent[1];
        out.TangentAndRoll[2] = frame.Tangent[2];
        out.TangentAndRoll[3] = frame.RollDeg * kDegToRad;
        out.UpAndWidthScale[0] = frame.Up[0];
        out.UpAndWidthScale[1] = frame.Up[1];
        out.UpAndWidthScale[2] = frame.Up[2];
        out.UpAndWidthScale[3] = frame.Width;
        out.RightAndHeightScale[0] = frame.Right[0];
        out.RightAndHeightScale[1] = frame.Right[1];
        out.RightAndHeightScale[2] = frame.Right[2];
        out.RightAndHeightScale[3] = frame.HeightScale;
    }
    return samples;
}

} // namespace KiteSpline
