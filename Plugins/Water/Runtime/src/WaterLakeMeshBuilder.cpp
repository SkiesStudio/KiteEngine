#include <KiteWater/WaterGeometry.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace KiteWater {
namespace {

struct PolyPoint2D {
    float X = 0.0f;
    float Z = 0.0f;
    float SlopeW = 2.0f;
};

float Cross2D(const PolyPoint2D& a, const PolyPoint2D& b, const PolyPoint2D& c) noexcept {
    return (b.X - a.X) * (c.Z - a.Z) - (b.Z - a.Z) * (c.X - a.X);
}

bool PointInTriangleXZ(const PolyPoint2D& p,
                       const PolyPoint2D& a,
                       const PolyPoint2D& b,
                       const PolyPoint2D& c) noexcept {
    const float c1 = Cross2D(a, b, p);
    const float c2 = Cross2D(b, c, p);
    const float c3 = Cross2D(c, a, p);
    const bool hasNeg = (c1 < -1e-5f) || (c2 < -1e-5f) || (c3 < -1e-5f);
    const bool hasPos = (c1 > 1e-5f) || (c2 > 1e-5f) || (c3 > 1e-5f);
    return !(hasNeg && hasPos);
}

bool PointInPolygonXZ(float px, float pz, const std::vector<PolyPoint2D>& poly, float& outMinEdgeDist) noexcept {
    bool inside = false;
    double minDistSq = std::numeric_limits<double>::max();
    const std::size_t n = poly.size();
    for (std::size_t i = 0u, j = n - 1u; i < n; j = i++) {
        const double ax = poly[j].X, az = poly[j].Z;
        const double bx = poly[i].X, bz = poly[i].Z;
        if (((az > pz) != (bz > pz)) &&
            (px < (bx - ax) * (pz - az) / ((bz - az) + ((bz == az) ? 1e-12 : 0.0)) + ax)) {
            inside = !inside;
        }
        const double ex = bx - ax, ez = bz - az;
        const double lenSq = ex * ex + ez * ez;
        double t = (lenSq > 1e-12) ? std::clamp(((px - ax) * ex + (pz - az) * ez) / lenSq, 0.0, 1.0) : 0.0;
        const double qx = ax + t * ex - px;
        const double qz = az + t * ez - pz;
        minDistSq = std::min(minDistSq, qx * qx + qz * qz);
    }
    outMinEdgeDist = static_cast<float>(std::sqrt(minDistSq));
    return inside;
}

bool EarClipTriangulateCCW(const std::vector<PolyPoint2D>& poly, std::vector<std::uint32_t>& outTris) {
    outTris.clear();
    const std::size_t n = poly.size();
    if (n < 3u) return false;

    std::vector<std::uint32_t> indices(n);
    for (std::size_t i = 0u; i < n; ++i) {
        indices[i] = static_cast<std::uint32_t>(i);
    }

    std::size_t guard = n * n + 8u;
    std::size_t cur = 0u;
    while (indices.size() > 3u && guard-- > 0u) {
        const std::size_t m = indices.size();
        bool clipped = false;
        for (std::size_t step = 0u; step < m; ++step) {
            const std::size_t idx = (cur + step) % m;
            const std::uint32_t iPrev = indices[(idx + m - 1u) % m];
            const std::uint32_t iCurr = indices[idx];
            const std::uint32_t iNext = indices[(idx + 1u) % m];
            const auto& a = poly[iPrev];
            const auto& b = poly[iCurr];
            const auto& c = poly[iNext];
            // Require strictly convex CCW ear in XZ (signed area > 0).
            if (Cross2D(a, b, c) <= 1e-5f) continue;

            bool containsOther = false;
            for (std::size_t k = 0u; k < m; ++k) {
                const std::uint32_t ik = indices[k];
                if (ik == iPrev || ik == iCurr || ik == iNext) continue;
                if (PointInTriangleXZ(poly[ik], a, b, c)) {
                    containsOther = true;
                    break;
                }
            }
            if (containsOther) continue;

            outTris.push_back(iPrev);
            outTris.push_back(iCurr);
            outTris.push_back(iNext);
            indices.erase(indices.begin() + static_cast<std::ptrdiff_t>(idx));
            cur = idx % indices.size();
            clipped = true;
            break;
        }
        if (!clipped) break;
    }

    if (indices.size() == 3u) {
        outTris.push_back(indices[0]);
        outTris.push_back(indices[1]);
        outTris.push_back(indices[2]);
    }
    return !outTris.empty();
}

} // namespace

bool BuildLakeBasinMesh(const NativeLakeWater& lake,
                        const Kite::SDK::WorldQueryService* worldQuery,
                        std::uint64_t ownerId,
                        WaterBuiltMesh& outMesh) {
    outMesh = {};
    if (!lake.Valid() || lake.BoundaryPoints.size() < 3u) {
        return false;
    }

    // 1. Copy perimeter & enforce positive CCW winding in XZ.
    std::vector<PolyPoint2D> poly;
    double signedArea2 = 0.0;
    const std::size_t rawN = lake.BoundaryPoints.size();
    for (std::size_t i = 0u; i < rawN; ++i) {
        const auto& a = lake.BoundaryPoints[i];
        const auto& b = lake.BoundaryPoints[(i + 1u) % rawN];
        signedArea2 += static_cast<double>(a.LocalX) * b.LocalZ - static_cast<double>(b.LocalX) * a.LocalZ;
    }
    const bool reverseWinding = (signedArea2 < 0.0);

    // Resample perimeter segments at maxEdge ~ 3.0m so shoreline fade & wave motion curve cleanly.
    constexpr float kMaxBoundaryEdge = 3.0f;
    for (std::size_t k = 0u; k < rawN; ++k) {
        const std::size_t idxA = reverseWinding ? (rawN - 1u - k) : k;
        const std::size_t idxB = reverseWinding ? ((rawN * 2u - 2u - k) % rawN) : ((k + 1u) % rawN);
        const auto& a = lake.BoundaryPoints[idxA];
        const auto& b = lake.BoundaryPoints[idxB];
        const float edgeLen = std::hypot(b.LocalX - a.LocalX, b.LocalZ - a.LocalZ);
        const std::uint32_t segs = std::clamp(static_cast<std::uint32_t>(std::ceil(edgeLen / kMaxBoundaryEdge)), 1u, 32u);
        for (std::uint32_t s = 0u; s < segs; ++s) {
            const float t = static_cast<float>(s) / static_cast<float>(segs);
            poly.push_back({
                a.LocalX + (b.LocalX - a.LocalX) * t,
                a.LocalZ + (b.LocalZ - a.LocalZ) * t,
                a.ShoreSlopeWidth + (b.ShoreSlopeWidth - a.ShoreSlopeWidth) * t
            });
        }
    }

    // 2. Ear-clip resampled closed polygon into watertight triangles conforming to concave/convex lakes.
    std::vector<std::uint32_t> triIndices;
    if (!EarClipTriangulateCCW(poly, triIndices)) {
        return false;
    }

    // 3. Subdivide large interior triangles iteratively so Gerstner displacement stays smooth inside the basin.
    std::vector<PolyPoint2D> workVerts = poly;
    std::vector<std::uint32_t> workTris = std::move(triIndices);
    constexpr float kMaxInteriorEdge = 4.5f;
    for (int pass = 0; pass < 3; ++pass) {
        bool subdivided = false;
        std::vector<std::uint32_t> nextTris;
        nextTris.reserve(workTris.size() * 2u);
        std::unordered_map<std::uint64_t, std::uint32_t> edgeMidCache;

        auto splitEdge = [&](std::uint32_t ia, std::uint32_t ib) -> std::uint32_t {
            const std::uint32_t lo = std::min(ia, ib), hi = std::max(ia, ib);
            const std::uint64_t key = (static_cast<std::uint64_t>(lo) << 32u) | hi;
            if (const auto it = edgeMidCache.find(key); it != edgeMidCache.end()) {
                return it->second;
            }
            const auto& va = workVerts[ia];
            const auto& vb = workVerts[ib];
            const std::uint32_t m = static_cast<std::uint32_t>(workVerts.size());
            workVerts.push_back({(va.X + vb.X) * 0.5f, (va.Z + vb.Z) * 0.5f, (va.SlopeW + vb.SlopeW) * 0.5f});
            edgeMidCache.emplace(key, m);
            return m;
        };

        for (std::size_t t = 0u; t + 2u < workTris.size(); t += 3u) {
            const std::uint32_t i0 = workTris[t + 0u];
            const std::uint32_t i1 = workTris[t + 1u];
            const std::uint32_t i2 = workTris[t + 2u];
            const auto& p0 = workVerts[i0];
            const auto& p1 = workVerts[i1];
            const auto& p2 = workVerts[i2];
            const float d01 = std::hypot(p1.X - p0.X, p1.Z - p0.Z);
            const float d12 = std::hypot(p2.X - p1.X, p2.Z - p1.Z);
            const float d20 = std::hypot(p0.X - p2.X, p0.Z - p2.Z);
            if (std::max({d01, d12, d20}) <= kMaxInteriorEdge) {
                nextTris.push_back(i0);
                nextTris.push_back(i1);
                nextTris.push_back(i2);
                continue;
            }
            const std::uint32_t m01 = splitEdge(i0, i1);
            const std::uint32_t m12 = splitEdge(i1, i2);
            const std::uint32_t m20 = splitEdge(i2, i0);
            nextTris.insert(nextTris.end(), {i0, m01, m20});
            nextTris.insert(nextTris.end(), {i1, m12, m01});
            nextTris.insert(nextTris.end(), {i2, m20, m12});
            nextTris.insert(nextTris.end(), {m01, m12, m20});
            subdivided = true;
        }
        workTris = std::move(nextTris);
        if (!subdivided) break;
    }

    // 4. Populate ProceduralVertexPOD array with terrain-sampled water depth & shore blend attributes.
    outMesh.SnappedOriginD[0] = lake.WorldCenterXZ[0];
    outMesh.SnappedOriginD[1] = lake.WorldElevationY;
    outMesh.SnappedOriginD[2] = lake.WorldCenterXZ[1];

    float minX = std::numeric_limits<float>::max();
    float minZ = std::numeric_limits<float>::max();
    float maxX = std::numeric_limits<float>::lowest();
    float maxZ = std::numeric_limits<float>::lowest();
    for (const auto& v : workVerts) {
        minX = std::min(minX, v.X); maxX = std::max(maxX, v.X);
        minZ = std::min(minZ, v.Z); maxZ = std::max(maxZ, v.Z);
    }
    const float invSpanX = 1.0f / std::max(1.0f, maxX - minX);
    const float invSpanZ = 1.0f / std::max(1.0f, maxZ - minZ);

    outMesh.Vertices.reserve(workVerts.size());
    for (const auto& v : workVerts) {
        float edgeDist = 0.0f;
        (void)PointInPolygonXZ(v.X, v.Z, poly, edgeDist);
        const float shoreFade = std::clamp(edgeDist / std::max(0.25f, lake.ShorelineWidth), 0.0f, 1.0f);

        float normDepth = std::clamp(edgeDist / std::max(0.5f, v.SlopeW), 0.0f, 1.0f);
        if (worldQuery && worldQuery->SampleTerrainSurfaceD && ownerId != 0ull && lake.SceneId != 0ull) {
            Kite::SDK::WorldTerrainSamplePOD tSample{};
            tSample.StructSize = sizeof(tSample);
            tSample.Version = Kite::SDK::Version;
            const double wx = lake.WorldCenterXZ[0] + static_cast<double>(v.X);
            const double wz = lake.WorldCenterXZ[1] + static_cast<double>(v.Z);
            if (worldQuery->SampleTerrainSurfaceD(
                    worldQuery->User, ownerId, lake.SceneId, wx, wz, &tSample) == Kite::SDK::WorldQueryStatus::Ok &&
                tSample.Valid && !tSample.IsHole && std::isfinite(tSample.Height)) {
                const float localDepth = std::max(0.0f, static_cast<float>(lake.WorldElevationY) - tSample.Height);
                normDepth = std::clamp(localDepth / std::max(0.25f, lake.DepthMeters), 0.0f, 1.0f);
            }
        }

        Kite::SDK::ProceduralVertexPOD pv{};
        pv.Position[0] = v.X;
        pv.Position[1] = 0.0f;
        pv.Position[2] = v.Z;
        pv.Normal[0] = 0.0f;
        pv.Normal[1] = 1.0f;
        pv.Normal[2] = 0.0f;
        pv.Tangent[0] = 1.0f;
        pv.Tangent[1] = 0.0f;
        pv.Tangent[2] = 0.0f;
        pv.Tangent[3] = 1.0f;
        pv.TexCoord[0] = (v.X - minX) * invSpanX;
        pv.TexCoord[1] = (v.Z - minZ) * invSpanZ;
        pv.Color[0] = normDepth;
        pv.Color[1] = 0.5f;
        pv.Color[2] = 0.5f;
        pv.Color[3] = shoreFade;
        outMesh.Vertices.push_back(pv);
    }

    // Ensure CCW upward facing in engine right-handed Y-up convention (-Z forward: (uz*vx - ux*vz) >= 0).
    outMesh.Indices.reserve(workTris.size());
    for (std::size_t t = 0u; t + 2u < workTris.size(); t += 3u) {
        const std::uint32_t i0 = workTris[t + 0u];
        const std::uint32_t i1 = workTris[t + 1u];
        const std::uint32_t i2 = workTris[t + 2u];
        const auto& p0 = outMesh.Vertices[i0].Position;
        const auto& p1 = outMesh.Vertices[i1].Position;
        const auto& p2 = outMesh.Vertices[i2].Position;
        const float ux = p1[0] - p0[0], uz = p1[2] - p0[2];
        const float vx = p2[0] - p0[0], vz = p2[2] - p0[2];
        if ((uz * vx - ux * vz) >= 0.0f) {
            outMesh.Indices.push_back(i0);
            outMesh.Indices.push_back(i1);
            outMesh.Indices.push_back(i2);
        } else {
            outMesh.Indices.push_back(i0);
            outMesh.Indices.push_back(i2);
            outMesh.Indices.push_back(i1);
        }
    }

    const float wavePad = lake.WaveAmplitude * 1.5f + 1.0f;
    outMesh.LocalBoundsMin[0] = minX;
    outMesh.LocalBoundsMin[1] = -wavePad;
    outMesh.LocalBoundsMin[2] = minZ;
    outMesh.LocalBoundsMax[0] = maxX;
    outMesh.LocalBoundsMax[1] = wavePad;
    outMesh.LocalBoundsMax[2] = maxZ;
    return !outMesh.Vertices.empty() && !outMesh.Indices.empty();
}

bool CarveLakeBasinIntoTerrain(const NativeLakeWater& lake,
                               const Kite::SDK::PluginBusService* bus,
                               std::uint64_t ownerId,
                               bool forceRecarve) {
    if (!lake.CarveTerrainBasin || !lake.Valid() || lake.BoundaryPoints.size() < 3u ||
        !bus || !bus->QueryPluginInterface || ownerId == 0ull || lake.SceneId == 0ull) {
        return false;
    }

    const auto* carveApi = static_cast<const Kite::SDK::Contracts::TerrainBasinCarveInterfaceV1*>(
        bus->QueryPluginInterface(
            bus->User, ownerId,
            Kite::SDK::Contracts::kTerrainBasinCarveInterfaceV1,
            sizeof(Kite::SDK::Contracts::TerrainBasinCarveInterfaceV1)));
    if (!carveApi || !carveApi->CarveLakeBasin) {
        return false;
    }

    std::vector<Kite::SDK::Contracts::WaterBasinPolygonPointV1> pts(lake.BoundaryPoints.size());
    for (std::size_t i = 0u; i < lake.BoundaryPoints.size(); ++i) {
        pts[i].LocalX = lake.BoundaryPoints[i].LocalX;
        pts[i].LocalZ = lake.BoundaryPoints[i].LocalZ;
        pts[i].ShoreSlopeWidth = lake.BoundaryPoints[i].ShoreSlopeWidth;
    }

    Kite::SDK::Contracts::WaterBasinCarveRequestV1 req{};
    req.StructSize = sizeof(req);
    req.Version = Kite::SDK::Version;
    req.SceneId = lake.SceneId;
    req.WaterEntityId = lake.EntityId;
    req.WorldCenterXZ[0] = lake.WorldCenterXZ[0];
    req.WorldCenterXZ[1] = lake.WorldCenterXZ[1];
    req.WaterSurfaceY = lake.WorldElevationY;
    req.BasinDepthMeters = lake.BasinCarveDepth;
    req.DefaultBlendWidth = lake.BasinCarveBlendWidth;
    req.Points = pts.data();
    req.PointCount = static_cast<std::uint32_t>(pts.size());
    req.Flags = forceRecarve ? 1u : 0u;
    return carveApi->CarveLakeBasin(carveApi->User, &req);
}

} // namespace KiteWater
