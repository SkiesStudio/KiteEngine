#include <KiteSpline/SplineWaterRibbon.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

namespace KiteSpline {
namespace {

std::string EncodeHexTok(const std::string& s) {
    if (s.empty()) return "-";
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out = "h:";
    out.reserve(2u + s.size() * 2u);
    for (unsigned char c : s) {
        out.push_back(kHex[(c >> 4u) & 0xFu]);
        out.push_back(kHex[c & 0xFu]);
    }
    return out;
}

bool DecodeHexTok(const std::string& tok, std::string& out) {
    out.clear();
    if (tok == "-") return true;
    if (tok.size() < 2u || tok[0] != 'h' || tok[1] != ':' || ((tok.size() - 2u) % 2u) != 0u) return false;
    auto nib = [](char c, std::uint8_t& v) -> bool {
        if (c >= '0' && c <= '9') { v = static_cast<std::uint8_t>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { v = static_cast<std::uint8_t>(10 + c - 'a'); return true; }
        if (c >= 'A' && c <= 'F') { v = static_cast<std::uint8_t>(10 + c - 'A'); return true; }
        return false;
    };
    for (std::size_t i = 2u; i < tok.size(); i += 2u) {
        std::uint8_t hi = 0u, lo = 0u;
        if (!nib(tok[i], hi) || !nib(tok[i + 1u], lo)) return false;
        out.push_back(static_cast<char>((hi << 4u) | lo));
    }
    return true;
}

void WorldToLocalPoint(const Kite::SDK::Transform& t, const float world3[3], float local3[3]) noexcept {
    const float v[3]{world3[0] - t.Position[0], world3[1] - t.Position[1], world3[2] - t.Position[2]};
    const float qw = t.Rotation[0], qx = -t.Rotation[1], qy = -t.Rotation[2], qz = -t.Rotation[3];
    const float cross[3]{2.0f * (qy * v[2] - qz * v[1]),
                         2.0f * (qz * v[0] - qx * v[2]),
                         2.0f * (qx * v[1] - qy * v[0])};
    const float unrot[3]{
        v[0] + qw * cross[0] + qy * cross[2] - qz * cross[1],
        v[1] + qw * cross[1] + qz * cross[0] - qx * cross[2],
        v[2] + qw * cross[2] + qx * cross[1] - qy * cross[0]
    };
    local3[0] = (std::abs(t.Scale[0]) > 1e-5f) ? (unrot[0] / t.Scale[0]) : unrot[0];
    local3[1] = (std::abs(t.Scale[1]) > 1e-5f) ? (unrot[1] / t.Scale[1]) : unrot[1];
    local3[2] = (std::abs(t.Scale[2]) > 1e-5f) ? (unrot[2] / t.Scale[2]) : unrot[2];
}

} // namespace

bool NativeWaterRibbon::Valid() const noexcept {
    if (!std::isfinite(Width) || Width < 0.0f || Width > 1000.0f) return false;
    if (!std::isfinite(Depth) || Depth < 0.1f || Depth > 500.0f) return false;
    if (!std::isfinite(FlowSpeed) || std::abs(FlowSpeed) > 200.0f) return false;
    if (!std::isfinite(BuoyancyDensity) || BuoyancyDensity < 0.0f || BuoyancyDensity > 50000.0f) return false;
    if (!std::isfinite(DragCoefficient) || DragCoefficient < 0.0f || DragCoefficient > 100.0f) return false;
    if (!std::isfinite(ShorelineBlendWidth) || ShorelineBlendWidth < 0.0f || ShorelineBlendWidth > 100.0f) return false;
    if (!std::isfinite(SurfaceOffsetY) || std::abs(SurfaceOffsetY) > 1000.0f) return false;
    return true;
}

bool NativeWaterRibbon::Read(const std::string& text) {
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    std::string tag;
    if (!(in >> tag) || tag != "waterribbon-native-v1") return false;

    NativeWaterRibbon parsed{};
    std::string matTok, tagTok;
    std::uint32_t sensorU32 = 1u, navU32 = 1u;
    if (!(in >> parsed.TargetSplineEntityUUID >> parsed.Width >> parsed.Depth >> parsed.FlowSpeed >>
          parsed.BuoyancyDensity >> parsed.DragCoefficient >> parsed.ShorelineBlendWidth >>
          parsed.SurfaceOffsetY >> matTok >> tagTok >> sensorU32 >> navU32) ||
        !DecodeHexTok(matTok, parsed.MaterialPath) ||
        !DecodeHexTok(tagTok, parsed.SurfaceTag)) {
        return false;
    }
    in >> std::ws;
    if (!in.eof()) return false;
    parsed.EnableSensor = (sensorU32 != 0u);
    parsed.ExportNavWater = (navU32 != 0u);
    if (parsed.SurfaceTag.empty()) parsed.SurfaceTag = "Water";
    if (!parsed.Valid()) return false;
    *this = std::move(parsed);
    return true;
}

std::string NativeWaterRibbon::Write() const {
    if (!Valid()) return {};
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(9)
        << "waterribbon-native-v1 "
        << TargetSplineEntityUUID << ' '
        << Width << ' '
        << Depth << ' '
        << FlowSpeed << ' '
        << BuoyancyDensity << ' '
        << DragCoefficient << ' '
        << ShorelineBlendWidth << ' '
        << SurfaceOffsetY << ' '
        << EncodeHexTok(MaterialPath) << ' '
        << EncodeHexTok(SurfaceTag.empty() ? "Water" : SurfaceTag) << ' '
        << (EnableSensor ? 1u : 0u) << ' '
        << (ExportNavWater ? 1u : 0u);
    return out.str();
}

void NativeWaterRibbon::RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count) noexcept {
    if (!remaps || count == 0u || TargetSplineEntityUUID == 0u) return;
    for (std::uint32_t i = 0u; i < count; ++i) {
        if (remaps[i].Source == TargetSplineEntityUUID) {
            TargetSplineEntityUUID = remaps[i].Destination;
            break;
        }
    }
}

bool SplineWaterRibbonBuilder::Build(const NativeWaterRibbon& ribbon,
                                     const NativeSpline& sourceSpline,
                                     const Kite::SDK::Transform& ribbonEntityWorldXf,
                                     const Kite::SDK::Transform& splineEntityWorldXf,
                                     const Kite::SDK::WorldQueryService* worldQuery,
                                     std::uint64_t owner,
                                     std::uint32_t waterSurfaceTagId,
                                     BuiltWaterRibbonMesh& outMesh) {
    outMesh = {};
    if (!ribbon.Valid() || !sourceSpline.Valid()) return false;

    SplineArcLengthTable worldTable;
    worldTable.Build(sourceSpline, splineEntityWorldXf, 16u);
    const float totalLen = worldTable.TotalLength();
    if (totalLen <= 1e-4f) return false;

    const float segStep = std::clamp(sourceSpline.Step > 0.1f ? sourceSpline.Step : 1.0f, 0.5f, 4.0f);
    const std::uint32_t baseRows = std::clamp(
        static_cast<std::uint32_t>(std::ceil(totalLen / segStep)) + 1u, 2u, 1024u);

    // M48-B1.1: Build curvature-adaptive longitudinal station distances so river bends get smooth subdivision.
    std::vector<float> stationDistances;
    stationDistances.reserve(static_cast<std::size_t>(baseRows) * 2u);
    auto sampleTangentXZ = [&](float d) noexcept -> std::array<float, 2> {
        const float queryD = (sourceSpline.ClosedLoop && d >= totalLen - 1e-4f) ? 0.0f : std::clamp(d, 0.0f, totalLen);
        const SplineFrameSample sp = worldTable.SampleAtDistance(queryD);
        const float len = std::hypot(sp.Tangent[0], sp.Tangent[2]);
        return (len > 1e-5f) ? std::array<float, 2>{sp.Tangent[0] / len, sp.Tangent[2] / len}
                             : std::array<float, 2>{0.0f, 1.0f};
    };

    auto appendAdaptive = [&](auto& self, float d0, float d1, std::uint32_t depth) -> void {
        if (depth >= 4u || (d1 - d0) <= 0.35f || stationDistances.size() >= 2046u) {
            stationDistances.push_back(d1);
            return;
        }
        const float mid = 0.5f * (d0 + d1);
        const auto t0 = sampleTangentXZ(d0);
        const auto tm = sampleTangentXZ(mid);
        const auto t1 = sampleTangentXZ(d1);
        const float dot0m = std::clamp(t0[0] * tm[0] + t0[1] * tm[1], -1.0f, 1.0f);
        const float dotm1 = std::clamp(tm[0] * t1[0] + tm[1] * t1[1], -1.0f, 1.0f);
        const float turn = std::acos(dot0m) + std::acos(dotm1);
        if (turn > 0.035f) { // > ~2 degrees horizontal bend triggers refinement
            ++outMesh.CurvatureSubdividedCount;
            self(self, d0, mid, depth + 1u);
            self(self, mid, d1, depth + 1u);
            return;
        }
        stationDistances.push_back(d1);
    };

    stationDistances.push_back(0.0f);
    for (std::uint32_t r = 0u; r + 1u < baseRows; ++r) {
        const float d0 = (static_cast<float>(r) / static_cast<float>(baseRows - 1u)) * totalLen;
        const float d1 = (r + 2u == baseRows)
            ? totalLen
            : (static_cast<float>(r + 1u) / static_cast<float>(baseRows - 1u)) * totalLen;
        appendAdaptive(appendAdaptive, d0, d1, 0u);
    }
    const std::uint32_t rows = static_cast<std::uint32_t>(stationDistances.size());
    constexpr std::uint32_t cols = 5u; // Across ribbon: left bank, left mid, center, right mid, right bank

    const float rawVTile = std::max(1.0f, (ribbon.Width > 0.05f) ? ribbon.Width : sourceSpline.Width);
    const float vTileLen = sourceSpline.ClosedLoop
        ? (totalLen / std::max(1.0f, std::round(totalLen / rawVTile)))
        : rawVTile;

    outMesh.Vertices.reserve(static_cast<std::size_t>(rows) * cols);
    outMesh.WorldSegments.reserve(rows);

    float bmin[3]{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float bmax[3]{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};

    // Also store top left/right and bottom left/right points for closed sensor collider volume
    std::vector<std::array<float, 3>> leftTopLocal(rows), rightTopLocal(rows), leftBotLocal(rows), rightBotLocal(rows);

    for (std::uint32_t r = 0u; r < rows; ++r) {
        const float dist = stationDistances[r];
        const float sampleDist = (sourceSpline.ClosedLoop && r + 1u == rows) ? 0.0f : dist;
        const SplineFrameSample s = worldTable.SampleAtDistance(sampleDist);
        const float w = (ribbon.Width > 0.05f) ? ribbon.Width : std::max(1.0f, s.Width);
        const float hw = w * 0.5f;

        float rX = s.Right[0], rZ = s.Right[2];
        const float rLen = std::hypot(rX, rZ);
        if (rLen > 1e-5f) { rX /= rLen; rZ /= rLen; }
        else { rX = 1.0f; rZ = 0.0f; }

        float tX = s.Tangent[0], tZ = s.Tangent[2];
        const float tLen = std::hypot(tX, tZ);
        if (tLen > 1e-5f) { tX /= tLen; tZ /= tLen; }
        else { tX = 0.0f; tZ = 1.0f; }

        WaterRibbonSegmentCache seg{};
        seg.WorldCenter[0] = s.Position[0];
        seg.WorldCenter[1] = s.Position[1] + ribbon.SurfaceOffsetY;
        seg.WorldCenter[2] = s.Position[2];
        seg.TangentXZ[0] = tX;
        seg.TangentXZ[1] = tZ;
        seg.HalfWidth = hw;
        seg.Depth = ribbon.Depth;
        outMesh.WorldSegments.push_back(seg);

        const float waterY = s.Position[1] + ribbon.SurfaceOffsetY;

        for (std::uint32_t c = 0u; c < cols; ++c) {
            const float u = static_cast<float>(c) / static_cast<float>(cols - 1u);
            const float lat = (u * 2.0f - 1.0f) * hw;
            const float worldPt[3]{
                s.Position[0] + rX * lat,
                waterY,
                s.Position[2] + rZ * lat
            };

            // Sample underlying terrain depth via WorldQueryServiceId = 9
            float normDepth = std::sin(u * 3.14159265f);
            if (worldQuery && worldQuery->SampleTerrainSurface && owner != 0u && ribbon.SceneId != 0u) {
                Kite::SDK::WorldTerrainSamplePOD tSample{};
                tSample.StructSize = sizeof(tSample);
                tSample.Version = Kite::SDK::Version;
                if (worldQuery->SampleTerrainSurface(
                        worldQuery->User, owner, ribbon.SceneId, worldPt[0], worldPt[2], &tSample) ==
                        Kite::SDK::WorldQueryStatus::Ok &&
                    tSample.Valid && !tSample.IsHole && std::isfinite(tSample.Height)) {
                    const float localD = std::max(0.0f, waterY - tSample.Height);
                    normDepth = std::clamp(localD / std::max(0.25f, ribbon.Depth), 0.0f, 1.0f);
                }
            }

            const float edgeDist = (0.5f - std::abs(u - 0.5f)) * w;
            const float shoreAlpha = (ribbon.ShorelineBlendWidth > 1e-4f)
                ? std::clamp(edgeDist / ribbon.ShorelineBlendWidth, 0.0f, 1.0f)
                : 1.0f;

            float localPt[3]{};
            WorldToLocalPoint(ribbonEntityWorldXf, worldPt, localPt);
            Kite::SDK::ProceduralVertexPOD pv{};
            std::memcpy(pv.Position, localPt, sizeof(localPt));
            pv.Normal[0] = 0.0f; pv.Normal[1] = 1.0f; pv.Normal[2] = 0.0f;
            pv.Tangent[0] = tX; pv.Tangent[1] = 0.0f; pv.Tangent[2] = tZ; pv.Tangent[3] = 1.0f;
            pv.TexCoord[0] = u;
            pv.TexCoord[1] = dist / vTileLen;
            pv.Color[0] = normDepth;
            pv.Color[1] = 0.5f + 0.5f * tX;
            pv.Color[2] = 0.5f + 0.5f * tZ;
            pv.Color[3] = shoreAlpha;
            outMesh.Vertices.push_back(pv);

            for (int a = 0; a < 3; ++a) {
                bmin[a] = std::min(bmin[a], localPt[a]);
                bmax[a] = std::max(bmax[a], localPt[a]);
            }

            if (c == 0u) {
                leftTopLocal[r] = {localPt[0], localPt[1], localPt[2]};
                const float botW[3]{worldPt[0], waterY - ribbon.Depth, worldPt[2]};
                float botL[3]{};
                WorldToLocalPoint(ribbonEntityWorldXf, botW, botL);
                leftBotLocal[r] = {botL[0], botL[1], botL[2]};
            } else if (c + 1u == cols) {
                rightTopLocal[r] = {localPt[0], localPt[1], localPt[2]};
                const float botW[3]{worldPt[0], waterY - ribbon.Depth, worldPt[2]};
                float botL[3]{};
                WorldToLocalPoint(ribbonEntityWorldXf, botW, botL);
                rightBotLocal[r] = {botL[0], botL[1], botL[2]};
            }
        }
    }

    auto pushCCWUp = [&](std::uint32_t i0, std::uint32_t i1, std::uint32_t i2) {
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
    };

    for (std::uint32_t r = 0u; r + 1u < rows; ++r) {
        for (std::uint32_t c = 0u; c + 1u < cols; ++c) {
            const std::uint32_t i00 = r * cols + c;
            const std::uint32_t i10 = i00 + 1u;
            const std::uint32_t i01 = i00 + cols;
            const std::uint32_t i11 = i01 + 1u;
            pushCCWUp(i00, i01, i10);
            pushCCWUp(i10, i01, i11);
        }
    }

    // Closed watertight sensor volume mesh with guaranteed outward-facing CCW normals
    auto pushOutwardTri = [&](std::uint32_t i0, std::uint32_t i1, std::uint32_t i2, const float refCenter[3]) {
        const float* p0 = &outMesh.SensorVerticesXYZ[i0 * 3u];
        const float* p1 = &outMesh.SensorVerticesXYZ[i1 * 3u];
        const float* p2 = &outMesh.SensorVerticesXYZ[i2 * 3u];
        const float ux = p1[0] - p0[0], uy = p1[1] - p0[1], uz = p1[2] - p0[2];
        const float vx = p2[0] - p0[0], vy = p2[1] - p0[1], vz = p2[2] - p0[2];
        const float nx = uy * vz - uz * vy;
        const float ny = uz * vx - ux * vz;
        const float nz = ux * vy - uy * vx;
        const float cx = (p0[0] + p1[0] + p2[0]) / 3.0f - refCenter[0];
        const float cy = (p0[1] + p1[1] + p2[1]) / 3.0f - refCenter[1];
        const float cz = (p0[2] + p1[2] + p2[2]) / 3.0f - refCenter[2];
        if ((nx * cx + ny * cy + nz * cz) >= 0.0f) {
            outMesh.SensorIndices.push_back(i0);
            outMesh.SensorIndices.push_back(i1);
            outMesh.SensorIndices.push_back(i2);
        } else {
            outMesh.SensorIndices.push_back(i0);
            outMesh.SensorIndices.push_back(i2);
            outMesh.SensorIndices.push_back(i1);
        }
    };

    outMesh.SensorVerticesXYZ.reserve(static_cast<std::size_t>(rows) * 4u * 3u);
    for (std::uint32_t r = 0u; r < rows; ++r) {
        const std::array<std::array<float, 3>, 4> ring{leftTopLocal[r], rightTopLocal[r], rightBotLocal[r], leftBotLocal[r]};
        for (const auto& p : ring) {
            outMesh.SensorVerticesXYZ.push_back(p[0]);
            outMesh.SensorVerticesXYZ.push_back(p[1]);
            outMesh.SensorVerticesXYZ.push_back(p[2]);
        }
    }
    auto computeSliceBoxCenter = [&](std::uint32_t rA, std::uint32_t rB, float outCenter[3]) {
        outCenter[0] = outCenter[1] = outCenter[2] = 0.0f;
        for (std::uint32_t r : {rA, rB}) {
            for (std::uint32_t k = 0u; k < 4u; ++k) {
                const float* p = &outMesh.SensorVerticesXYZ[(r * 4u + k) * 3u];
                outCenter[0] += p[0];
                outCenter[1] += p[1];
                outCenter[2] += p[2];
            }
        }
        outCenter[0] *= 0.125f;
        outCenter[1] *= 0.125f;
        outCenter[2] *= 0.125f;
    };
    for (std::uint32_t r = 0u; r + 1u < rows; ++r) {
        const std::uint32_t b0 = r * 4u;
        const std::uint32_t b1 = (r + 1u) * 4u;
        float center[3]{};
        computeSliceBoxCenter(r, r + 1u, center);
        for (std::uint32_t side = 0u; side < 4u; ++side) {
            const std::uint32_t next = (side + 1u) % 4u;
            const std::uint32_t v00 = b0 + side, v10 = b0 + next, v01 = b1 + side, v11 = b1 + next;
            pushOutwardTri(v00, v01, v10, center);
            pushOutwardTri(v10, v01, v11, center);
        }
    }
    // End caps (omitted for closed loops so canals remain continuous without blocking walls)
    if (rows >= 2u && !sourceSpline.ClosedLoop) {
        float startCenter[3]{};
        computeSliceBoxCenter(0u, 1u, startCenter);
        pushOutwardTri(0u, 1u, 2u, startCenter);
        pushOutwardTri(0u, 2u, 3u, startCenter);
        float endCenter[3]{};
        computeSliceBoxCenter(rows - 2u, rows - 1u, endCenter);
        const std::uint32_t last = (rows - 1u) * 4u;
        pushOutwardTri(last + 0u, last + 2u, last + 1u, endCenter);
        pushOutwardTri(last + 0u, last + 3u, last + 2u, endCenter);
    }
    outMesh.SensorSurfaceTagIds.assign(outMesh.SensorIndices.size() / 3u, waterSurfaceTagId);
    std::memcpy(outMesh.LocalBoundsMin, bmin, sizeof(bmin));
    std::memcpy(outMesh.LocalBoundsMax, bmax, sizeof(bmax));
    outMesh.LocalBoundsMin[1] -= 0.05f;
    outMesh.LocalBoundsMax[1] += 0.05f;
    return !outMesh.Vertices.empty() && !outMesh.Indices.empty();
}

} // namespace KiteSpline
