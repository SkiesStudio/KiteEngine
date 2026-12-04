#include <KiteSpline/SplineExtruder.hpp>
#include <algorithm>
#include <cmath>

namespace KiteSpline {
namespace {

void Normalize3(float v[3], float fbX, float fbY, float fbZ) {
    const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (std::isfinite(len) && len > 1e-6f) {
        const float inv = 1.0f / len;
        v[0] *= inv; v[1] *= inv; v[2] *= inv;
    } else {
        v[0] = fbX; v[1] = fbY; v[2] = fbZ;
    }
}

void ComputeEdgeNormal2D(const std::vector<SplineProfileVertex>& prof,
                         std::size_t idx,
                         float& outNx,
                         float& outNy) {
    if (prof.size() < 2u) {
        outNx = 0.0f; outNy = 1.0f;
        return;
    }
    const std::size_t i0 = (idx == 0u) ? 0u : (idx - 1u);
    const std::size_t i1 = (idx + 1u < prof.size()) ? (idx + 1u) : (prof.size() - 1u);
    const float dx = prof[i1].OffsetX - prof[i0].OffsetX;
    const float dy = prof[i1].OffsetY - prof[i0].OffsetY;
    // Rotate 2D tangent (dx, dy) +90 deg CCW -> (-dy, dx) for +Y-up road surface
    float nx = -dy;
    float ny = dx;
    const float len = std::sqrt(nx * nx + ny * ny);
    if (len > 1e-6f) {
        nx /= len;
        ny /= len;
    } else {
        nx = 0.0f;
        ny = 1.0f;
    }
    outNx = nx;
    outNy = ny;
}

ExtrudedMeshLOD BuildSingleLOD(const NativeSpline& spline,
                               const SplineArcLengthTable& table,
                               float stepDist,
                               float curvatureTol,
                               float maxDistance) {
    ExtrudedMeshLOD lod{};
    lod.MaxDistance = maxDistance;
    const float totalLen = table.TotalLength();
    if (totalLen <= 1e-5f) return lod;

    const std::vector<float> distances = SplineExtruder::SampleAdaptiveDistances(table, stepDist, curvatureTol);
    if (distances.size() < 2u) return lod;

    // Sample profile template (using scaled offsets relative to sample width)
    const float refHalfW = std::max(0.1f, spline.Width * 0.5f);
    const std::vector<SplineProfileVertex> baseProfile =
        SplineExtruder::BuildProfileVertices(spline.ProfileKind, refHalfW, spline.CustomProfile);
    if (baseProfile.size() < 2u) return lod;

    const std::size_t ringVerts = baseProfile.size();
    const std::size_t ringCount = distances.size();
    const float uvTileLen = std::max(0.01f, spline.UVTileLength);

    lod.Vertices.reserve(ringCount * ringVerts);
    std::vector<std::uint32_t> ringTags(ringCount, spline.DefaultSurfaceTagId);

    for (std::size_t r = 0u; r < ringCount; ++r) {
        const float d = distances[r];
        const SplineFrameSample sample = table.SampleAtDistance(d);
        ringTags[r] = (sample.SurfaceTagId != 0u) ? sample.SurfaceTagId : spline.DefaultSurfaceTagId;
        const float widthScale = std::max(0.01f, sample.Width * 0.5f) / refHalfW;
        const float vCoord = d / uvTileLen;

        for (std::size_t k = 0u; k < ringVerts; ++k) {
            const auto& pv = baseProfile[k];
            const float localX = pv.OffsetX * widthScale;
            const float localY = pv.OffsetY;

            float nx2d = 0.0f, ny2d = 1.0f;
            ComputeEdgeNormal2D(baseProfile, k, nx2d, ny2d);

            Kite::SDK::ProceduralVertexPOD vert{};
            for (int c = 0; c < 3; ++c) {
                vert.Position[c] = sample.Position[c] +
                                   sample.Right[c] * localX +
                                   sample.Up[c] * localY;
                vert.Normal[c] = sample.Right[c] * nx2d + sample.Up[c] * ny2d;
                vert.Tangent[c] = sample.Tangent[c];
            }
            Normalize3(vert.Normal, 0.0f, 1.0f, 0.0f);
            Normalize3(vert.Tangent, 0.0f, 0.0f, 1.0f);
            vert.Tangent[3] = 1.0f;
            vert.TexCoord[0] = pv.U;
            vert.TexCoord[1] = vCoord;
            vert.Color[0] = vert.Color[1] = vert.Color[2] = vert.Color[3] = 1.0f;
            lod.Vertices.push_back(vert);
        }
    }

    const std::size_t quadsAcross = ringVerts - 1u;
    const std::size_t segsAlong = ringCount - 1u;
    lod.Indices.reserve(segsAlong * quadsAcross * 6u);
    lod.PerTriangleSurfaceTagIds.reserve(segsAlong * quadsAcross * 2u);

    for (std::size_t r = 0u; r < segsAlong; ++r) {
        const std::uint32_t row0 = static_cast<std::uint32_t>(r * ringVerts);
        const std::uint32_t row1 = static_cast<std::uint32_t>((r + 1u) * ringVerts);
        const std::uint32_t segTag = ringTags[r];
        for (std::size_t k = 0u; k < quadsAcross; ++k) {
            const std::uint32_t i00 = row0 + static_cast<std::uint32_t>(k);
            const std::uint32_t i01 = i00 + 1u;
            const std::uint32_t i10 = row1 + static_cast<std::uint32_t>(k);
            const std::uint32_t i11 = i10 + 1u;

            // CCW +Y-up winding matching (Right x Tangent = Up)
            lod.Indices.push_back(i00);
            lod.Indices.push_back(i01);
            lod.Indices.push_back(i11);
            lod.PerTriangleSurfaceTagIds.push_back(segTag);

            lod.Indices.push_back(i00);
            lod.Indices.push_back(i11);
            lod.Indices.push_back(i10);
            lod.PerTriangleSurfaceTagIds.push_back(segTag);
        }
    }

    return lod;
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
    std::vector<float> distances;
    const float totalLen = table.TotalLength();
    if (totalLen <= 1e-5f) return distances;

    const float clampedStep = std::clamp(baseStep, 0.1f, std::max(0.25f, totalLen));
    const std::uint32_t coarseSteps = std::clamp(
        static_cast<std::uint32_t>(std::ceil(totalLen / clampedStep)),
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

    SplineFrameSample prev = table.SampleAtDistance(0.0f);
    distances.push_back(0.0f);
    for (std::uint32_t i = 1u; i <= coarseSteps; ++i) {
        const float d = (i == coarseSteps) ? totalLen : (static_cast<float>(i) / static_cast<float>(coarseSteps)) * totalLen;
        const SplineFrameSample curr = table.SampleAtDistance(d);
        subdivide(subdivide, prev.Distance, d, prev, curr, 0);
        prev = curr;
    }
    return distances;
}

ExtrudedSplineResult SplineExtruder::Build(const NativeSpline& spline, std::uint32_t lodCount) {
    ExtrudedSplineResult out{};
    if (!spline.Valid()) return out;

    SplineArcLengthTable table;
    table.BuildLocal(spline, 16u);
    if (table.TotalLength() <= 1e-5f) return out;

    const std::uint32_t count = std::clamp(lodCount, 1u, 4u);
    static constexpr float kLodDistances[4] = {60.0f, 180.0f, 500.0f, 2000.0f};
    const float baseStep = std::max(0.05f, spline.Step);

    for (std::uint32_t l = 0u; l < count; ++l) {
        const float stepScale = static_cast<float>(1u << l);
        const float tolScale = stepScale;
        ExtrudedMeshLOD lod = BuildSingleLOD(
            spline,
            table,
            baseStep * stepScale,
            spline.CurvatureTolerance * tolScale,
            kLodDistances[l]);
        if (!lod.Vertices.empty() && !lod.Indices.empty()) {
            out.LODs.push_back(std::move(lod));
        }
    }

    if (!out.LODs.empty()) {
        const auto& verts0 = out.LODs[0].Vertices;
        out.LocalBoundsMin[0] = out.LocalBoundsMin[1] = out.LocalBoundsMin[2] = 1e20f;
        out.LocalBoundsMax[0] = out.LocalBoundsMax[1] = out.LocalBoundsMax[2] = -1e20f;
        out.PhysicsVerticesXYZ.reserve(verts0.size() * 3u);
        for (const auto& v : verts0) {
            for (int c = 0; c < 3; ++c) {
                out.LocalBoundsMin[c] = std::min(out.LocalBoundsMin[c], v.Position[c]);
                out.LocalBoundsMax[c] = std::max(out.LocalBoundsMax[c], v.Position[c]);
                out.PhysicsVerticesXYZ.push_back(v.Position[c]);
            }
        }
        // Pad min/max slightly so flat horizontal road bounds remain strictly non-degenerate
        for (int c = 0; c < 3; ++c) {
            if (out.LocalBoundsMax[c] - out.LocalBoundsMin[c] < 0.05f) {
                out.LocalBoundsMin[c] -= 0.05f;
                out.LocalBoundsMax[c] += 0.05f;
            }
        }
        out.PhysicsIndices = out.LODs[0].Indices;
        out.PhysicsSurfaceTagIds = out.LODs[0].PerTriangleSurfaceTagIds;
    }

    return out;
}

} // namespace KiteSpline
