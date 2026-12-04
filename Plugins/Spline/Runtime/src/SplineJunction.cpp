#include <KiteSpline/SplineJunction.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

namespace KiteSpline {
namespace {

constexpr float kPi = 3.14159265359f;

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

Kite::SDK::ProceduralVertexPOD MakeVertex(float x, float y, float z,
                                          float nx, float ny, float nz,
                                          float tx, float ty, float tz,
                                          float u, float v) noexcept {
    Kite::SDK::ProceduralVertexPOD pv{};
    pv.Position[0] = x; pv.Position[1] = y; pv.Position[2] = z;
    pv.Normal[0] = nx; pv.Normal[1] = ny; pv.Normal[2] = nz;
    pv.Tangent[0] = tx; pv.Tangent[1] = ty; pv.Tangent[2] = tz; pv.Tangent[3] = 1.0f;
    pv.TexCoord[0] = u; pv.TexCoord[1] = v;
    pv.Color[0] = pv.Color[1] = pv.Color[2] = pv.Color[3] = 1.0f;
    return pv;
}

void PushTriangleCCWUp(std::vector<Kite::SDK::ProceduralVertexPOD>& verts,
                       std::vector<std::uint32_t>& inds,
                       std::uint32_t i0,
                       std::uint32_t i1,
                       std::uint32_t i2) {
    const auto& p0 = verts[i0].Position;
    const auto& p1 = verts[i1].Position;
    const auto& p2 = verts[i2].Position;
    const float ux = p1[0] - p0[0], uz = p1[2] - p0[2];
    const float vx = p2[0] - p0[0], vz = p2[2] - p0[2];
    // Right-handed Y-up: (u x v).y = uz * vx - ux * vz
    const float crossY = uz * vx - ux * vz;
    if (crossY >= 0.0f) {
        inds.push_back(i0);
        inds.push_back(i1);
        inds.push_back(i2);
    } else {
        inds.push_back(i0);
        inds.push_back(i2);
        inds.push_back(i1);
    }
}

void RecomputeFlatOrSmoothNormalsAndBounds(BuiltJunctionMesh& mesh) {
    const std::size_t vCount = mesh.Vertices.size();
    std::vector<float> accum(vCount * 3u, 0.0f);
    for (std::size_t i = 0u; i + 2u < mesh.Indices.size(); i += 3u) {
        const std::uint32_t i0 = mesh.Indices[i + 0u];
        const std::uint32_t i1 = mesh.Indices[i + 1u];
        const std::uint32_t i2 = mesh.Indices[i + 2u];
        const auto& a = mesh.Vertices[i0].Position;
        const auto& b = mesh.Vertices[i1].Position;
        const auto& c = mesh.Vertices[i2].Position;
        const float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
        const float vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        const float nx = uy * vz - uz * vy;
        const float ny = uz * vx - ux * vz;
        const float nz = ux * vy - uy * vx;
        for (std::uint32_t idx : {i0, i1, i2}) {
            accum[idx * 3u + 0u] += nx;
            accum[idx * 3u + 1u] += ny;
            accum[idx * 3u + 2u] += nz;
        }
    }

    float bmin[3]{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float bmax[3]{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
    mesh.PhysicsVerticesXYZ.resize(vCount * 3u);
    for (std::size_t v = 0u; v < vCount; ++v) {
        float nx = accum[v * 3u + 0u];
        float ny = accum[v * 3u + 1u];
        float nz = accum[v * 3u + 2u];
        const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (len > 1e-6f) {
            nx /= len; ny /= len; nz /= len;
        } else {
            nx = 0.0f; ny = 1.0f; nz = 0.0f;
        }
        mesh.Vertices[v].Normal[0] = nx;
        mesh.Vertices[v].Normal[1] = ny;
        mesh.Vertices[v].Normal[2] = nz;
        const auto& p = mesh.Vertices[v].Position;
        mesh.PhysicsVerticesXYZ[v * 3u + 0u] = p[0];
        mesh.PhysicsVerticesXYZ[v * 3u + 1u] = p[1];
        mesh.PhysicsVerticesXYZ[v * 3u + 2u] = p[2];
        for (int a = 0; a < 3; ++a) {
            bmin[a] = std::min(bmin[a], p[a]);
            bmax[a] = std::max(bmax[a], p[a]);
        }
    }
    std::memcpy(mesh.LocalBoundsMin, bmin, sizeof(bmin));
    std::memcpy(mesh.LocalBoundsMax, bmax, sizeof(bmax));
}

} // namespace

bool NativeSplineJunction::Valid() const noexcept {
    if (!std::isfinite(FilletRadius) || FilletRadius < 0.1f || FilletRadius > 200.0f) return false;
    if (!std::isfinite(InnerIslandRadius) || InnerIslandRadius < 0.0f || InnerIslandRadius > 200.0f) return false;
    if (!std::isfinite(DefaultWidth) || DefaultWidth < 0.5f || DefaultWidth > 200.0f) return false;
    for (const auto& arm : Arms) {
        if (!std::isfinite(arm.Width) || arm.Width < 0.25f || arm.Width > 200.0f) return false;
        if (!std::isfinite(arm.FallbackAngleDeg) || !std::isfinite(arm.RollDeg)) return false;
    }
    return true;
}

bool NativeSplineJunction::Read(const std::string& text) {
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    std::string tag;
    if (!(in >> tag) || tag != "junction-native-v1") return false;

    NativeSplineJunction parsed{};
    std::uint32_t topo = 0u, genCol = 1u, navRoad = 1u, armCount = 0u;
    std::string matTok, tagTok;
    if (!(in >> topo >> parsed.FilletRadius >> parsed.InnerIslandRadius >> parsed.DefaultWidth >>
          genCol >> navRoad >> matTok >> tagTok >> armCount) ||
        topo > 3u || armCount > 8u ||
        !DecodeHexTok(matTok, parsed.MaterialPath) ||
        !DecodeHexTok(tagTok, parsed.SurfaceTag)) {
        return false;
    }
    parsed.Topology = static_cast<JunctionTopology>(topo);
    parsed.GenerateCollider = (genCol != 0u);
    parsed.ExportNavRoad = (navRoad != 0u);
    if (parsed.SurfaceTag.empty()) parsed.SurfaceTag = "Asphalt";

    parsed.Arms.resize(armCount);
    for (std::uint32_t i = 0u; i < armCount; ++i) {
        auto& a = parsed.Arms[i];
        std::uint32_t attachEnd = 1u, crosswalk = 1u;
        if (!(in >> a.SplineEntityUUID >> attachEnd >> a.Width >> a.FallbackAngleDeg >> a.RollDeg >> crosswalk)) {
            return false;
        }
        a.AttachEnd = attachEnd ? 1u : 0u;
        a.Crosswalk = (crosswalk != 0u);
    }
    in >> std::ws;
    if (!in.eof() || !parsed.Valid()) return false;
    *this = std::move(parsed);
    return true;
}

std::string NativeSplineJunction::Write() const {
    if (!Valid()) return {};
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(9)
        << "junction-native-v1 "
        << static_cast<std::uint32_t>(Topology) << ' '
        << FilletRadius << ' '
        << InnerIslandRadius << ' '
        << DefaultWidth << ' '
        << (GenerateCollider ? 1u : 0u) << ' '
        << (ExportNavRoad ? 1u : 0u) << ' '
        << EncodeHexTok(MaterialPath) << ' '
        << EncodeHexTok(SurfaceTag.empty() ? "Asphalt" : SurfaceTag) << ' '
        << Arms.size();
    for (const auto& a : Arms) {
        out << ' ' << a.SplineEntityUUID
            << ' ' << static_cast<std::uint32_t>(a.AttachEnd ? 1u : 0u)
            << ' ' << a.Width
            << ' ' << a.FallbackAngleDeg
            << ' ' << a.RollDeg
            << ' ' << (a.Crosswalk ? 1u : 0u);
    }
    return out.str();
}

void NativeSplineJunction::RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count) noexcept {
    if (!remaps || count == 0u) return;
    for (auto& a : Arms) {
        if (a.SplineEntityUUID == 0u) continue;
        for (std::uint32_t i = 0u; i < count; ++i) {
            if (remaps[i].Source == a.SplineEntityUUID) {
                a.SplineEntityUUID = remaps[i].Destination;
                break;
            }
        }
    }
}

bool NativeSplineJunction::ReferencesSpline(std::uint64_t splineEntityId) const noexcept {
    if (splineEntityId == 0u) return false;
    for (const auto& a : Arms) {
        if (a.SplineEntityUUID == splineEntityId) return true;
    }
    return false;
}

std::vector<ResolvedJunctionArm> SplineJunctionBuilder::BuildDefaultOrSortedArms(
    const NativeSplineJunction& junction,
    const std::vector<ResolvedJunctionArm>& connectedOverrides) {
    std::vector<ResolvedJunctionArm> arms = connectedOverrides;
    if (arms.empty()) {
        std::vector<float> defaultAngles;
        switch (junction.Topology) {
        case JunctionTopology::T:
            defaultAngles = {0.0f, 90.0f, 180.0f};
            break;
        case JunctionTopology::X:
        case JunctionTopology::Roundabout:
            defaultAngles = {0.0f, 90.0f, 180.0f, 270.0f};
            break;
        case JunctionTopology::Y:
            defaultAngles = {0.0f, 120.0f, 240.0f};
            break;
        }
        for (std::size_t i = 0u; i < std::max(defaultAngles.size(), junction.Arms.size()); ++i) {
            const float deg = (i < junction.Arms.size()) ? junction.Arms[i].FallbackAngleDeg
                                                         : defaultAngles[i % defaultAngles.size()];
            const float rad = deg * (kPi / 180.0f);
            ResolvedJunctionArm ra{};
            if (i < junction.Arms.size()) {
                ra.SplineEntityUUID = junction.Arms[i].SplineEntityUUID;
                ra.Width = junction.Arms[i].Width > 0.0f ? junction.Arms[i].Width : junction.DefaultWidth;
                ra.RollDeg = junction.Arms[i].RollDeg;
                ra.Crosswalk = junction.Arms[i].Crosswalk;
            } else {
                ra.Width = junction.DefaultWidth;
            }
            ra.OutDirXZ[0] = std::cos(rad);
            ra.OutDirXZ[1] = std::sin(rad);
            arms.push_back(ra);
        }
    }

    for (auto& a : arms) {
        const float len = std::hypot(a.OutDirXZ[0], a.OutDirXZ[1]);
        if (len > 1e-5f) {
            a.OutDirXZ[0] /= len;
            a.OutDirXZ[1] /= len;
        } else {
            a.OutDirXZ[0] = 1.0f;
            a.OutDirXZ[1] = 0.0f;
        }
        a.Width = std::max(0.5f, a.Width);
    }

    std::sort(arms.begin(), arms.end(), [](const ResolvedJunctionArm& a, const ResolvedJunctionArm& b) {
        const float angA = std::atan2(a.OutDirXZ[1], a.OutDirXZ[0]);
        const float angB = std::atan2(b.OutDirXZ[1], b.OutDirXZ[0]);
        return angA < angB;
    });
    return arms;
}

bool SplineJunctionBuilder::Build(const NativeSplineJunction& junction,
                                  const std::vector<ResolvedJunctionArm>& sortedArms,
                                  std::uint32_t surfaceTagId,
                                  BuiltJunctionMesh& outMesh) {
    outMesh = {};
    if (!junction.Valid() || sortedArms.size() < 2u) return false;

    float maxW = junction.DefaultWidth;
    for (const auto& a : sortedArms) maxW = std::max(maxW, a.Width);

    const float hubRadius = (junction.Topology == JunctionTopology::Roundabout)
        ? std::max(junction.InnerIslandRadius + maxW, maxW * 0.9f + junction.FilletRadius)
        : std::max(maxW * 0.65f + junction.FilletRadius, 3.0f);
    const float apronReach = hubRadius + maxW * 0.45f;
    outMesh.ComputedOuterRadius = apronReach;

    if (junction.Topology == JunctionTopology::Roundabout) {
        const float innerR = std::clamp(junction.InnerIslandRadius, 0.5f, hubRadius - 1.5f);
        const std::uint32_t sectors = 32u;
        const std::uint32_t baseV = static_cast<std::uint32_t>(outMesh.Vertices.size());
        for (std::uint32_t i = 0u; i <= sectors; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(sectors);
            const float theta = t * 2.0f * kPi;
            const float cx = std::cos(theta);
            const float sz = std::sin(theta);
            outMesh.Vertices.push_back(MakeVertex(cx * innerR, 0.02f, sz * innerR, 0.0f, 1.0f, 0.0f, -sz, 0.0f, cx, 0.0f, t * 4.0f));
            outMesh.Vertices.push_back(MakeVertex(cx * hubRadius, 0.02f, sz * hubRadius, 0.0f, 1.0f, 0.0f, -sz, 0.0f, cx, 1.0f, t * 4.0f));
        }
        for (std::uint32_t i = 0u; i < sectors; ++i) {
            const std::uint32_t i0 = baseV + i * 2u;
            const std::uint32_t i1 = i0 + 1u;
            const std::uint32_t i2 = i0 + 2u;
            const std::uint32_t i3 = i0 + 3u;
            PushTriangleCCWUp(outMesh.Vertices, outMesh.Indices, i0, i2, i1);
            PushTriangleCCWUp(outMesh.Vertices, outMesh.Indices, i1, i2, i3);
        }
    } else {
        // Build mitered fillet & center hub polygon fan sorted radially
        const std::uint32_t centerIdx = 0u;
        outMesh.Vertices.push_back(MakeVertex(0.0f, 0.02f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.5f, 0.5f));

        std::vector<std::uint32_t> perimeterIndices;
        const std::size_t n = sortedArms.size();
        constexpr std::uint32_t kFilletSteps = 4u;

        for (std::size_t i = 0u; i < n; ++i) {
            const auto& arm = sortedArms[i];
            const auto& nextArm = sortedArms[(i + 1u) % n];
            const float dirX = arm.OutDirXZ[0], dirZ = arm.OutDirXZ[1];
            const float rightX = -dirZ, rightZ = dirX;
            const float hw = arm.Width * 0.5f;
            const float rollSlope = std::tan(std::clamp(arm.RollDeg, -45.0f, 45.0f) * (kPi / 180.0f));
            const float bankLeftY = -hw * rollSlope * 0.5f + arm.EndPosOffsetY * 0.5f;
            const float bankRightY = hw * rollSlope * 0.5f + arm.EndPosOffsetY * 0.5f;

            // Left outer edge at approach
            const float lx = dirX * apronReach - rightX * hw;
            const float lz = dirZ * apronReach - rightZ * hw;
            const float rx = dirX * apronReach + rightX * hw;
            const float rz = dirZ * apronReach + rightZ * hw;

            const std::uint32_t idxL = static_cast<std::uint32_t>(outMesh.Vertices.size());
            outMesh.Vertices.push_back(MakeVertex(lx, 0.02f + bankLeftY, lz, 0, 1, 0, dirX, 0, dirZ, 0.0f, 1.0f));
            const std::uint32_t idxR = static_cast<std::uint32_t>(outMesh.Vertices.size());
            outMesh.Vertices.push_back(MakeVertex(rx, 0.02f + bankRightY, rz, 0, 1, 0, dirX, 0, dirZ, 1.0f, 1.0f));

            perimeterIndices.push_back(idxL);
            perimeterIndices.push_back(idxR);

            // Curved mitered fillet arc between this arm's right shoulder and next arm's left shoulder
            const float shoulderAx = dirX * hubRadius + rightX * hw;
            const float shoulderAz = dirZ * hubRadius + rightZ * hw;

            const float nDirX = nextArm.OutDirXZ[0], nDirZ = nextArm.OutDirXZ[1];
            const float nRightX = -nDirZ, nRightZ = nDirX;
            const float nHw = nextArm.Width * 0.5f;
            const float shoulderBx = nDirX * hubRadius - nRightX * nHw;
            const float shoulderBz = nDirZ * hubRadius - nRightZ * nHw;

            float bisX = dirX + nDirX, bisZ = dirZ + nDirZ;
            const float bLen = std::hypot(bisX, bisZ);
            if (bLen > 1e-4f) {
                bisX /= bLen; bisZ /= bLen;
            } else {
                bisX = rightX; bisZ = rightZ;
            }
            const float ctrlR = std::max(1.0f, hubRadius - junction.FilletRadius * 0.45f);
            const float ctrlX = bisX * ctrlR;
            const float ctrlZ = bisZ * ctrlR;

            for (std::uint32_t s = 0u; s <= kFilletSteps; ++s) {
                const float t = static_cast<float>(s) / static_cast<float>(kFilletSteps);
                const float omt = 1.0f - t;
                const float px = omt * omt * shoulderAx + 2.0f * omt * t * ctrlX + t * t * shoulderBx;
                const float pz = omt * omt * shoulderAz + 2.0f * omt * t * ctrlZ + t * t * shoulderBz;
                const std::uint32_t fIdx = static_cast<std::uint32_t>(outMesh.Vertices.size());
                outMesh.Vertices.push_back(MakeVertex(
                    px, 0.02f, pz, 0, 1, 0, 1, 0, 0,
                    0.5f + px / (2.0f * apronReach), 0.5f + pz / (2.0f * apronReach)));
                perimeterIndices.push_back(fIdx);
            }
        }

        for (std::size_t i = 0u; i < perimeterIndices.size(); ++i) {
            const std::uint32_t i1 = perimeterIndices[i];
            const std::uint32_t i2 = perimeterIndices[(i + 1u) % perimeterIndices.size()];
            PushTriangleCCWUp(outMesh.Vertices, outMesh.Indices, centerIdx, i1, i2);
        }
    }

    // Add arm connector flares + crosswalk decks so both Roundabout and T/X/Y arms connect smoothly
    for (const auto& arm : sortedArms) {
        const float dx = arm.OutDirXZ[0], dz = arm.OutDirXZ[1];
        const float rx = -dz, rz = dx;
        const float hw = arm.Width * 0.5f;
        const float rollSlope = std::tan(std::clamp(arm.RollDeg, -45.0f, 45.0f) * (kPi / 180.0f));
        const float bL = -hw * rollSlope + arm.EndPosOffsetY;
        const float bR = hw * rollSlope + arm.EndPosOffsetY;

        const float rInner = (junction.Topology == JunctionTopology::Roundabout) ? (hubRadius * 0.92f) : (hubRadius * 0.9f);
        const float rOuter = apronReach + (arm.Crosswalk ? 1.5f : 0.0f);

        const std::uint32_t v0 = static_cast<std::uint32_t>(outMesh.Vertices.size());
        outMesh.Vertices.push_back(MakeVertex(dx * rInner - rx * hw, 0.025f, dz * rInner - rz * hw, 0, 1, 0, dx, 0, dz, 0.0f, 0.0f));
        outMesh.Vertices.push_back(MakeVertex(dx * rInner + rx * hw, 0.025f, dz * rInner + rz * hw, 0, 1, 0, dx, 0, dz, 1.0f, 0.0f));
        outMesh.Vertices.push_back(MakeVertex(dx * rOuter - rx * hw, 0.025f + bL, dz * rOuter - rz * hw, 0, 1, 0, dx, 0, dz, 0.0f, arm.Crosswalk ? 1.0f : 0.5f));
        outMesh.Vertices.push_back(MakeVertex(dx * rOuter + rx * hw, 0.025f + bR, dz * rOuter + rz * hw, 0, 1, 0, dx, 0, dz, 1.0f, arm.Crosswalk ? 1.0f : 0.5f));
        PushTriangleCCWUp(outMesh.Vertices, outMesh.Indices, v0, v0 + 2u, v0 + 1u);
        PushTriangleCCWUp(outMesh.Vertices, outMesh.Indices, v0 + 1u, v0 + 2u, v0 + 3u);
    }

    if (outMesh.Vertices.empty() || outMesh.Indices.size() < 3u) return false;
    outMesh.PhysicsIndices = outMesh.Indices;
    outMesh.PhysicsSurfaceTagIds.assign(outMesh.Indices.size() / 3u, surfaceTagId);
    RecomputeFlatOrSmoothNormalsAndBounds(outMesh);
    return true;
}

} // namespace KiteSpline
