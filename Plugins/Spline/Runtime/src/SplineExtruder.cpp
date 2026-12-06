#include <KiteSpline/SplineExtruder.hpp>
#include <algorithm>
#include <cmath>
#include <map>

namespace KiteSpline {
namespace {

constexpr float kPi = 3.14159265359f;

void Normalize3(float v[3], float fbX, float fbY, float fbZ) {
    const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (std::isfinite(len) && len > 1e-6f) {
        const float inv = 1.0f / len;
        v[0] *= inv; v[1] *= inv; v[2] *= inv;
    } else {
        v[0] = fbX; v[1] = fbY; v[2] = fbZ;
    }
}

void Cross3(const float a[3], const float b[3], float out[3]) noexcept {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

float Dot3(const float a[3], const float b[3]) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

struct ExpandedCorner {
    float OffsetX = 0.0f;
    float OffsetY = 0.0f;
    float U = 0.0f;
    float Nx2d = 0.0f;
    float Ny2d = 1.0f;
};

struct ExpandedEdge {
    std::uint32_t Corner0 = 0u;
    std::uint32_t Corner1 = 0u;
    std::uint32_t MaterialSlot = 0u;
};

struct ExpandedProfile {
    std::vector<ExpandedCorner> Corners;
    std::vector<ExpandedEdge> Edges;
};

void ComputeSegmentNormal2D(const SplineProfileVertex& a,
                            const SplineProfileVertex& b,
                            float& outNx,
                            float& outNy) noexcept {
    const float dx = b.OffsetX - a.OffsetX;
    const float dy = b.OffsetY - a.OffsetY;
    float nx = -dy;
    float ny = dx;
    const float len = std::hypot(nx, ny);
    if (len > 1e-6f) {
        outNx = nx / len;
        outNy = ny / len;
    } else {
        outNx = 0.0f;
        outNy = 1.0f;
    }
}

ExpandedProfile BuildExpandedProfile(const std::vector<SplineProfileVertex>& baseProfile,
                                     float creaseAngleDeg) {
    ExpandedProfile out;
    if (baseProfile.size() < 2u) return out;

    const std::size_t edgeCount = baseProfile.size() - 1u;
    std::vector<float> edgeNx(edgeCount, 0.0f);
    std::vector<float> edgeNy(edgeCount, 1.0f);
    std::vector<std::uint32_t> edgeSlot(edgeCount, 0u);

    for (std::size_t e = 0u; e < edgeCount; ++e) {
        ComputeSegmentNormal2D(baseProfile[e], baseProfile[e + 1u], edgeNx[e], edgeNy[e]);
        edgeSlot[e] = (baseProfile[e].MaterialSlot == baseProfile[e + 1u].MaterialSlot)
            ? baseProfile[e].MaterialSlot
            : std::max(baseProfile[e].MaterialSlot, baseProfile[e + 1u].MaterialSlot);
    }

    const float clampedDeg = std::clamp(creaseAngleDeg, 0.0f, 180.0f);
    const float cosCrease = std::cos(clampedDeg * (kPi / 180.0f));

    out.Corners.reserve(edgeCount * 2u);
    out.Edges.reserve(edgeCount);

    auto pushCorner = [&](std::size_t pvIdx, float nx, float ny) -> std::uint32_t {
        const auto& pv = baseProfile[pvIdx];
        const std::uint32_t id = static_cast<std::uint32_t>(out.Corners.size());
        out.Corners.push_back({pv.OffsetX, pv.OffsetY, pv.U, nx, ny});
        return id;
    };

    std::uint32_t prevEndCorner = 0u;
    bool prevSharedWithNext = false;

    for (std::size_t e = 0u; e < edgeCount; ++e) {
        std::uint32_t c0 = 0u;
        if (e == 0u || !prevSharedWithNext) {
            c0 = pushCorner(e, edgeNx[e], edgeNy[e]);
        } else {
            c0 = prevEndCorner;
        }

        bool shareNext = false;
        float endNx = edgeNx[e];
        float endNy = edgeNy[e];
        if (e + 1u < edgeCount) {
            const float dotN = edgeNx[e] * edgeNx[e + 1u] + edgeNy[e] * edgeNy[e + 1u];
            if (dotN >= cosCrease && edgeSlot[e] == edgeSlot[e + 1u]) {
                shareNext = true;
                float avgX = edgeNx[e] + edgeNx[e + 1u];
                float avgY = edgeNy[e] + edgeNy[e + 1u];
                const float len = std::hypot(avgX, avgY);
                if (len > 1e-5f) {
                    endNx = avgX / len;
                    endNy = avgY / len;
                }
            }
        }

        const std::uint32_t c1 = pushCorner(e + 1u, endNx, endNy);
        out.Edges.push_back({c0, c1, edgeSlot[e]});
        prevEndCorner = c1;
        prevSharedWithNext = shareNext;
    }

    return out;
}

std::vector<float> SampleAdaptiveDistancesInRange(const SplineArcLengthTable& table,
                                                  float startDist,
                                                  float endDist,
                                                  float baseStep,
                                                  float curvatureTolerance) {
    std::vector<float> distances;
    const float spanLen = endDist - startDist;
    if (spanLen <= 1e-5f) return distances;

    const float clampedStep = std::clamp(baseStep, 0.1f, std::max(0.25f, spanLen));
    const std::uint32_t coarseSteps = std::clamp(
        static_cast<std::uint32_t>(std::ceil(spanLen / clampedStep)),
        1u,
        2048u);
    const float minSubStep = std::max(0.08f, clampedStep * 0.25f);
    const float curTol = std::clamp(curvatureTolerance, 0.0005f, 1.0f);

    auto subdivide = [&](auto& self, float d0, float d1, const SplineFrameSample& s0, const SplineFrameSample& s1, int depth) -> void {
        const float dotT = s0.Tangent[0] * s1.Tangent[0] +
                           s0.Tangent[1] * s1.Tangent[1] +
                           s0.Tangent[2] * s1.Tangent[2];
        const float span = d1 - d0;
        if (depth < 3 && span > minSubStep * 1.5f && (1.0f - dotT) > curTol && distances.size() < 4096u) {
            const float midD = 0.5f * (d0 + d1);
            const SplineFrameSample sMid = table.SampleAtDistance(midD);
            self(self, d0, midD, s0, sMid, depth + 1);
            self(self, midD, d1, sMid, s1, depth + 1);
        } else {
            distances.push_back(d1);
        }
    };

    SplineFrameSample prev = table.SampleAtDistance(startDist);
    distances.push_back(startDist);
    for (std::uint32_t i = 1u; i <= coarseSteps; ++i) {
        const float d = (i == coarseSteps)
            ? endDist
            : (startDist + (static_cast<float>(i) / static_cast<float>(coarseSteps)) * spanLen);
        const SplineFrameSample curr = table.SampleAtDistance(d);
        subdivide(subdivide, prev.Distance, d, prev, curr, 0);
        prev = curr;
    }
    return distances;
}

Kite::SDK::ProceduralVertexPOD BuildRingVertex(const SplineFrameSample& sample,
                                               const ExpandedCorner& corner,
                                               float widthScale,
                                               float vCoord) {
    const float localX = corner.OffsetX * widthScale;
    const float localY = corner.OffsetY * std::max(0.01f, sample.HeightScale);

    Kite::SDK::ProceduralVertexPOD vert{};
    for (int c = 0; c < 3; ++c) {
        vert.Position[c] = sample.Position[c] +
                           sample.Right[c] * localX +
                           sample.Up[c] * localY;
        vert.Normal[c] = sample.Right[c] * corner.Nx2d + sample.Up[c] * corner.Ny2d;
        vert.Tangent[c] = sample.Tangent[c];
    }
    Normalize3(vert.Normal, 0.0f, 1.0f, 0.0f);
    Normalize3(vert.Tangent, 0.0f, 0.0f, 1.0f);

    float binorm[3]{};
    Cross3(vert.Normal, vert.Tangent, binorm);
    vert.Tangent[3] = (Dot3(binorm, sample.Right) >= 0.0f) ? 1.0f : -1.0f;

    vert.TexCoord[0] = corner.U;
    vert.TexCoord[1] = vCoord;
    vert.Color[0] = vert.Color[1] = vert.Color[2] = vert.Color[3] = 1.0f;
    return vert;
}

void AppendEndCapFan(ExtrudedMeshLOD& lod,
                     const SplineArcLengthTable& table,
                     float capDist,
                     float normalSign,
                     const std::vector<SplineProfileVertex>& baseProfile,
                     float refHalfW,
                     std::uint32_t surfaceTagId) {
    if (baseProfile.size() < 3u) return;
    const SplineFrameSample sample = table.SampleAtDistance(capDist);
    const float widthScale = std::max(0.01f, sample.Width * 0.5f) / refHalfW;
    const float hScale = std::max(0.01f, sample.HeightScale);

    float outN[3]{
        sample.Tangent[0] * normalSign,
        sample.Tangent[1] * normalSign,
        sample.Tangent[2] * normalSign
    };
    Normalize3(outN, 0.0f, 0.0f, normalSign);

    float centroid[3]{0.0f, 0.0f, 0.0f};
    std::vector<Kite::SDK::ProceduralVertexPOD> perimeter;
    perimeter.reserve(baseProfile.size());

    for (const auto& pv : baseProfile) {
        const float lx = pv.OffsetX * widthScale;
        const float ly = pv.OffsetY * hScale;
        Kite::SDK::ProceduralVertexPOD v{};
        for (int c = 0; c < 3; ++c) {
            v.Position[c] = sample.Position[c] + sample.Right[c] * lx + sample.Up[c] * ly;
            v.Normal[c] = outN[c];
            v.Tangent[c] = sample.Right[c];
            centroid[c] += v.Position[c];
        }
        Normalize3(v.Tangent, 1.0f, 0.0f, 0.0f);
        v.Tangent[3] = 1.0f;
        v.TexCoord[0] = pv.U;
        v.TexCoord[1] = ly / std::max(0.25f, refHalfW);
        v.Color[0] = v.Color[1] = v.Color[2] = v.Color[3] = 1.0f;
        perimeter.push_back(v);
    }

    const float invN = 1.0f / static_cast<float>(perimeter.size());
    Kite::SDK::ProceduralVertexPOD centerV{};
    for (int c = 0; c < 3; ++c) {
        centerV.Position[c] = centroid[c] * invN;
        centerV.Normal[c] = outN[c];
        centerV.Tangent[c] = sample.Right[c];
    }
    Normalize3(centerV.Tangent, 1.0f, 0.0f, 0.0f);
    centerV.Tangent[3] = 1.0f;
    centerV.TexCoord[0] = 0.5f;
    centerV.TexCoord[1] = 0.5f;
    centerV.Color[0] = centerV.Color[1] = centerV.Color[2] = centerV.Color[3] = 1.0f;

    const std::uint32_t centerIdx = static_cast<std::uint32_t>(lod.Vertices.size());
    lod.Vertices.push_back(centerV);
    const std::uint32_t ringStart = static_cast<std::uint32_t>(lod.Vertices.size());
    for (const auto& pv : perimeter) {
        lod.Vertices.push_back(pv);
    }

    const std::size_t pCount = perimeter.size();
    for (std::size_t k = 0u; k < pCount; ++k) {
        const std::uint32_t iA = ringStart + static_cast<std::uint32_t>(k);
        const std::uint32_t iB = ringStart + static_cast<std::uint32_t>((k + 1u) % pCount);
        const auto& pc = lod.Vertices[centerIdx].Position;
        const auto& pa = lod.Vertices[iA].Position;
        const auto& pb = lod.Vertices[iB].Position;
        const float e1[3]{pa[0] - pc[0], pa[1] - pc[1], pa[2] - pc[2]};
        const float e2[3]{pb[0] - pc[0], pb[1] - pc[1], pb[2] - pc[2]};
        float triN[3]{};
        Cross3(e1, e2, triN);
        if (Dot3(triN, outN) >= 0.0f) {
            lod.Indices.push_back(centerIdx);
            lod.Indices.push_back(iA);
            lod.Indices.push_back(iB);
        } else {
            lod.Indices.push_back(centerIdx);
            lod.Indices.push_back(iB);
            lod.Indices.push_back(iA);
        }
        lod.PerTriangleSurfaceTagIds.push_back(surfaceTagId);
    }
}

void ComputeLODBounds(const std::vector<Kite::SDK::ProceduralVertexPOD>& verts,
                      float outMin[3],
                      float outMax[3]) {
    if (verts.empty()) {
        outMin[0] = outMin[1] = outMin[2] = -0.05f;
        outMax[0] = outMax[1] = outMax[2] = 0.05f;
        return;
    }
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

void BuildChunkSpanLOD(const NativeSpline& spline,
                       const SplineArcLengthTable& table,
                       const std::vector<SplineProfileVertex>& baseProfile,
                       const ExpandedProfile& expanded,
                       float refHalfW,
                       float uvTileLen,
                       float dStart,
                       float dEnd,
                       float stepDist,
                       float curvatureTol,
                       float maxDistance,
                       bool emitStartCap,
                       bool emitEndCap,
                       std::uint32_t chunkIdx,
                       ExtrudedMeshLOD& outMergedLod,
                       std::map<std::pair<std::uint32_t, std::uint32_t>, ExtrudedMeshChunk>& chunkMap,
                       std::uint32_t lodIndex) {
    const std::vector<float> distances = SampleAdaptiveDistancesInRange(
        table, dStart, dEnd, stepDist, curvatureTol);
    if (distances.size() < 2u || expanded.Edges.empty()) return;

    const std::size_t ringVerts = expanded.Corners.size();
    const std::size_t ringCount = distances.size();

    outMergedLod.MaxDistance = maxDistance;
    const std::uint32_t baseMergedVertex = static_cast<std::uint32_t>(outMergedLod.Vertices.size());
    outMergedLod.Vertices.reserve(outMergedLod.Vertices.size() + ringCount * ringVerts);

    std::vector<SplineFrameSample> ringSamples(ringCount);
    for (std::size_t r = 0u; r < ringCount; ++r) {
        const float d = distances[r];
        ringSamples[r] = table.SampleAtDistance(d);
        const float widthScale = std::max(0.01f, ringSamples[r].Width * 0.5f) / refHalfW;
        const float vCoord = d / uvTileLen;
        for (const auto& corner : expanded.Corners) {
            outMergedLod.Vertices.push_back(BuildRingVertex(ringSamples[r], corner, widthScale, vCoord));
        }
    }

    const std::size_t segsAlong = ringCount - 1u;
    outMergedLod.Indices.reserve(outMergedLod.Indices.size() + segsAlong * expanded.Edges.size() * 6u);
    outMergedLod.PerTriangleSurfaceTagIds.reserve(
        outMergedLod.PerTriangleSurfaceTagIds.size() + segsAlong * expanded.Edges.size() * 2u);

    for (std::size_t r = 0u; r < segsAlong; ++r) {
        const std::uint32_t row0 = baseMergedVertex + static_cast<std::uint32_t>(r * ringVerts);
        const std::uint32_t row1 = baseMergedVertex + static_cast<std::uint32_t>((r + 1u) * ringVerts);
        const std::uint32_t segTag = (ringSamples[r].SurfaceTagId != 0u)
            ? ringSamples[r].SurfaceTagId
            : spline.DefaultSurfaceTagId;

        const std::size_t cpCount = spline.ControlPoints.size();
        const std::size_t segCount = (spline.ClosedLoop || cpCount < 2u) ? cpCount : (cpCount - 1u);
        const std::size_t cpIdx = (segCount > 0u)
            ? (std::min<std::size_t>(static_cast<std::size_t>(std::max(0.0f, ringSamples[r].Param) * static_cast<float>(segCount)), cpCount - 1u))
            : 0u;
        const std::uint32_t sampleMatSlot = (cpCount > 0u) ? spline.ControlPoints[cpIdx].MaterialSlot : 0u;

        for (const auto& edge : expanded.Edges) {
            const std::uint32_t i00 = row0 + edge.Corner0;
            const std::uint32_t i01 = row0 + edge.Corner1;
            const std::uint32_t i10 = row1 + edge.Corner0;
            const std::uint32_t i11 = row1 + edge.Corner1;

            outMergedLod.Indices.push_back(i00);
            outMergedLod.Indices.push_back(i01);
            outMergedLod.Indices.push_back(i11);
            outMergedLod.PerTriangleSurfaceTagIds.push_back(segTag);

            outMergedLod.Indices.push_back(i00);
            outMergedLod.Indices.push_back(i11);
            outMergedLod.Indices.push_back(i10);
            outMergedLod.PerTriangleSurfaceTagIds.push_back(segTag);

            const std::uint32_t rawSlot = (edge.MaterialSlot != 0u) ? edge.MaterialSlot : sampleMatSlot;
            const std::uint32_t matSlot = (rawSlot < spline.MaterialSlots.size()) ? rawSlot : 0u;
            auto& chunk = chunkMap[{chunkIdx, matSlot}];
            chunk.ChunkIndex = chunkIdx;
            chunk.MaterialSlot = matSlot;
            if (chunk.LODs.size() <= lodIndex) {
                chunk.LODs.resize(lodIndex + 1u);
            }
            ExtrudedMeshLOD& subLod = chunk.LODs[lodIndex];
            subLod.MaxDistance = maxDistance;

            const std::uint32_t subBase = static_cast<std::uint32_t>(subLod.Vertices.size());
            subLod.Vertices.push_back(outMergedLod.Vertices[i00]);
            subLod.Vertices.push_back(outMergedLod.Vertices[i01]);
            subLod.Vertices.push_back(outMergedLod.Vertices[i10]);
            subLod.Vertices.push_back(outMergedLod.Vertices[i11]);

            subLod.Indices.push_back(subBase + 0u);
            subLod.Indices.push_back(subBase + 1u);
            subLod.Indices.push_back(subBase + 3u);
            subLod.PerTriangleSurfaceTagIds.push_back(segTag);

            subLod.Indices.push_back(subBase + 0u);
            subLod.Indices.push_back(subBase + 3u);
            subLod.Indices.push_back(subBase + 2u);
            subLod.PerTriangleSurfaceTagIds.push_back(segTag);
        }
    }

    if (emitStartCap) {
        const std::uint32_t capTag = (ringSamples.front().SurfaceTagId != 0u)
            ? ringSamples.front().SurfaceTagId : spline.DefaultSurfaceTagId;
        AppendEndCapFan(outMergedLod, table, dStart, -1.0f, baseProfile, refHalfW, capTag);
        auto& capChunk = chunkMap[{chunkIdx, 0u}];
        capChunk.ChunkIndex = chunkIdx;
        capChunk.MaterialSlot = 0u;
        if (capChunk.LODs.size() <= lodIndex) capChunk.LODs.resize(lodIndex + 1u);
        capChunk.LODs[lodIndex].MaxDistance = maxDistance;
        AppendEndCapFan(capChunk.LODs[lodIndex], table, dStart, -1.0f, baseProfile, refHalfW, capTag);
    }
    if (emitEndCap) {
        const std::uint32_t capTag = (ringSamples.back().SurfaceTagId != 0u)
            ? ringSamples.back().SurfaceTagId : spline.DefaultSurfaceTagId;
        AppendEndCapFan(outMergedLod, table, dEnd, 1.0f, baseProfile, refHalfW, capTag);
        auto& capChunk = chunkMap[{chunkIdx, 0u}];
        capChunk.ChunkIndex = chunkIdx;
        capChunk.MaterialSlot = 0u;
        if (capChunk.LODs.size() <= lodIndex) capChunk.LODs.resize(lodIndex + 1u);
        capChunk.LODs[lodIndex].MaxDistance = maxDistance;
        AppendEndCapFan(capChunk.LODs[lodIndex], table, dEnd, 1.0f, baseProfile, refHalfW, capTag);
    }
}

} // namespace

std::vector<SplineProfileVertex> SplineExtruder::BuildProfileVertices(
    SplineProfileKind kind,
    float halfWidth,
    const std::vector<SplineProfileVertex>& customProfile) {
    const float hw = std::max(0.05f, halfWidth);
    switch (kind) {
    case SplineProfileKind::CrownedRoadWithCurbs: {
        const float curbW = std::min(0.45f, hw * 0.15f);
        const float curbH = 0.16f;
        const float crownH = 0.08f;
        return {
            {-hw - curbW, 0.0f,   0.00f, 1u},
            {-hw - curbW, curbH,  0.08f, 1u},
            {-hw,         curbH,  0.15f, 1u},
            {-hw,         0.0f,   0.20f, 0u},
            { 0.0f,       crownH, 0.50f, 0u},
            { hw,         0.0f,   0.80f, 0u},
            { hw,         curbH,  0.85f, 1u},
            { hw + curbW, curbH,  0.92f, 1u},
            { hw + curbW, 0.0f,   1.00f, 1u}
        };
    }
    case SplineProfileKind::TrenchChannel: {
        const float rimW = hw;
        const float innerW = hw * 0.65f;
        const float depth = std::max(0.5f, hw * 0.35f);
        return {
            {-rimW,   0.0f,   0.00f, 0u},
            {-innerW, -depth, 0.30f, 0u},
            { innerW, -depth, 0.70f, 0u},
            { rimW,   0.0f,   1.00f, 0u}
        };
    }
    case SplineProfileKind::CustomPolyline: {
        if (customProfile.size() >= 2u) {
            return customProfile;
        }
        [[fallthrough]];
    }
    case SplineProfileKind::FlatRoad:
    default: {
        return {
            {-hw,  0.0f, 0.0f, 0u},
            {0.0f, 0.0f, 0.5f, 0u},
            { hw,  0.0f, 1.0f, 0u}
        };
    }
    }
}

std::vector<float> SplineExtruder::SampleAdaptiveDistances(const SplineArcLengthTable& table,
                                                           float baseStep,
                                                           float curvatureTolerance) {
    return SampleAdaptiveDistancesInRange(table, 0.0f, table.TotalLength(), baseStep, curvatureTolerance);
}

ExtrudedSplineResult SplineExtruder::Build(const NativeSpline& spline, std::uint32_t lodCount) {
    ExtrudedSplineResult out{};
    if (!spline.Valid()) return out;

    SplineArcLengthTable table;
    table.BuildLocal(spline, 16u);
    const float totalLen = table.TotalLength();
    if (totalLen <= 1e-5f) return out;

    const float refHalfW = std::max(0.1f, spline.Width * 0.5f);
    const std::vector<SplineProfileVertex> baseProfile =
        BuildProfileVertices(spline.ProfileKind, refHalfW, spline.CustomProfile);
    if (baseProfile.size() < 2u) return out;

    const ExpandedProfile expanded = BuildExpandedProfile(baseProfile, spline.CreaseAngleDeg);
    if (expanded.Edges.empty()) return out;

    const float rawTileLen = std::max(0.01f, spline.UVTileLength);
    const float uvTileLen = spline.ClosedLoop
        ? (totalLen / std::max(1.0f, std::round(totalLen / rawTileLen)))
        : rawTileLen;

    const std::uint32_t chunkCount = (spline.ChunkLength > 1e-2f && totalLen > spline.ChunkLength)
        ? std::clamp<std::uint32_t>(static_cast<std::uint32_t>(std::ceil(totalLen / spline.ChunkLength)), 1u, 128u)
        : 1u;

    const std::uint32_t count = std::clamp(lodCount, 1u, 4u);
    static constexpr float kLodDistances[4] = {60.0f, 180.0f, 500.0f, 2000.0f};
    const float baseStep = std::max(0.05f, spline.Step);

    std::map<std::pair<std::uint32_t, std::uint32_t>, ExtrudedMeshChunk> chunkMap;
    for (std::uint32_t l = 0u; l < count; ++l) {
        const float scale = static_cast<float>(1u << l);
        ExtrudedMeshLOD mergedLod{};
        mergedLod.MaxDistance = kLodDistances[l];

        for (std::uint32_t c = 0u; c < chunkCount; ++c) {
            const float dStart = (static_cast<float>(c) / static_cast<float>(chunkCount)) * totalLen;
            const float dEnd = (c + 1u == chunkCount)
                ? totalLen
                : ((static_cast<float>(c + 1u) / static_cast<float>(chunkCount)) * totalLen);
            const bool emitStartCap = (!spline.ClosedLoop && spline.StartCap && c == 0u);
            const bool emitEndCap = (!spline.ClosedLoop && spline.EndCap && c + 1u == chunkCount);
            BuildChunkSpanLOD(spline, table, baseProfile, expanded, refHalfW, uvTileLen,
                              dStart, dEnd, baseStep * scale, spline.CurvatureTolerance * scale,
                              kLodDistances[l], emitStartCap, emitEndCap, c,
                              mergedLod, chunkMap, l);
        }

        if (!mergedLod.Vertices.empty() && !mergedLod.Indices.empty()) {
            out.LODs.push_back(std::move(mergedLod));
        }
    }

    for (auto& [key, chunk] : chunkMap) {
        (void)key;
        if (chunk.LODs.empty() || chunk.LODs[0].Vertices.empty() || chunk.LODs[0].Indices.empty()) continue;
        ComputeLODBounds(chunk.LODs[0].Vertices, chunk.LocalBoundsMin, chunk.LocalBoundsMax);
        out.Chunks.push_back(std::move(chunk));
    }

    if (!out.LODs.empty()) {
        const auto& verts0 = out.LODs[0].Vertices;
        ComputeLODBounds(verts0, out.LocalBoundsMin, out.LocalBoundsMax);
        out.PhysicsVerticesXYZ.reserve(verts0.size() * 3u);
        for (const auto& v : verts0) {
            out.PhysicsVerticesXYZ.push_back(v.Position[0]);
            out.PhysicsVerticesXYZ.push_back(v.Position[1]);
            out.PhysicsVerticesXYZ.push_back(v.Position[2]);
        }
        out.PhysicsIndices = out.LODs[0].Indices;
        out.PhysicsSurfaceTagIds = out.LODs[0].PerTriangleSurfaceTagIds;
    }

    return out;
}

} // namespace KiteSpline
