#include <KiteSpline/SplineScatter.hpp>
#include <algorithm>
#include <cmath>
#include <iomanip>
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

struct ScatterPrng {
    std::uint32_t State = 1u;
    explicit ScatterPrng(std::uint32_t seed) noexcept : State(seed ? seed : 0x9E3779B9u) {}
    std::uint32_t NextU32() noexcept {
        std::uint32_t x = State;
        x ^= x << 13u;
        x ^= x >> 17u;
        x ^= x << 5u;
        State = x ? x : 0x9E3779B9u;
        return State;
    }
    float Next01() noexcept {
        return static_cast<float>(NextU32() & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
    }
    float Range(float lo, float hi) noexcept {
        return lo + (hi - lo) * Next01();
    }
};

void EmitInstance(BuiltSplineScatterBatch& outBatch,
                  float x, float y, float z,
                  const float right[3],
                  const float up[3],
                  const float fwd[3],
                  float yawDeg,
                  float scale,
                  std::uint32_t seed) {
    const float rad = yawDeg * (kPi / 180.0f);
    const float c = std::cos(rad);
    const float s = std::sin(rad);

    // Rotate Right & Forward around local Up keeping right-handedness
    const float rx = right[0] * c + fwd[0] * s;
    const float ry = right[1] * c + fwd[1] * s;
    const float rz = right[2] * c + fwd[2] * s;

    const float fx = -right[0] * s + fwd[0] * c;
    const float fy = -right[1] * s + fwd[1] * c;
    const float fz = -right[2] * s + fwd[2] * c;

    Kite::SDK::FoliageInstancePOD pod{};
    pod.TransformRow0[0] = rx * scale; pod.TransformRow0[1] = up[0] * scale; pod.TransformRow0[2] = fx * scale; pod.TransformRow0[3] = x;
    pod.TransformRow1[0] = ry * scale; pod.TransformRow1[1] = up[1] * scale; pod.TransformRow1[2] = fy * scale; pod.TransformRow1[3] = y;
    pod.TransformRow2[0] = rz * scale; pod.TransformRow2[1] = up[2] * scale; pod.TransformRow2[2] = fz * scale; pod.TransformRow2[3] = z;
    pod.Seed = seed;
    pod.GroundColorTintRGBA8 = 0xFFFFFFFFu;
    pod.ScaleBias = scale;
    pod.DensityAndMaskFlags = 1u;
    outBatch.Instances.push_back(pod);

    const float pad = std::max(0.5f, scale * 1.5f);
    outBatch.BoundsMin[0] = std::min(outBatch.BoundsMin[0], x - pad);
    outBatch.BoundsMin[1] = std::min(outBatch.BoundsMin[1], y - pad);
    outBatch.BoundsMin[2] = std::min(outBatch.BoundsMin[2], z - pad);
    outBatch.BoundsMax[0] = std::max(outBatch.BoundsMax[0], x + pad);
    outBatch.BoundsMax[1] = std::max(outBatch.BoundsMax[1], y + pad);
    outBatch.BoundsMax[2] = std::max(outBatch.BoundsMax[2], z + pad);
}

bool PointInPolygonXZ(float x, float z, const std::vector<std::array<float, 2>>& poly) noexcept {
    bool inside = false;
    const std::size_t n = poly.size();
    for (std::size_t i = 0u, j = n - 1u; i < n; j = i++) {
        const float xi = poly[i][0], zi = poly[i][1];
        const float xj = poly[j][0], zj = poly[j][1];
        const bool straddle = ((zi > z) != (zj > z));
        if (straddle && (x < (xj - xi) * (z - zi) / ((zj - zi) + 1e-12f) + xi)) {
            inside = !inside;
        }
    }
    return inside;
}

float ResolveSurfaceY(const NativeSplineScatter& scatter,
                      const Kite::SDK::WorldQueryService* worldQuery,
                      std::uint64_t owner,
                      float wx,
                      float fallbackY,
                      float wz) {
    if (scatter.SnapToTerrain && worldQuery && worldQuery->SampleTerrainSurface &&
        owner != 0u && scatter.SceneId != 0u) {
        Kite::SDK::WorldTerrainSamplePOD sample{};
        sample.StructSize = sizeof(sample);
        sample.Version = Kite::SDK::Version;
        if (worldQuery->SampleTerrainSurface(worldQuery->User, owner, scatter.SceneId, wx, wz, &sample) ==
                Kite::SDK::WorldQueryStatus::Ok &&
            sample.Valid && !sample.IsHole && std::isfinite(sample.Height)) {
            return sample.Height + scatter.VerticalOffset;
        }
    }
    return fallbackY + scatter.VerticalOffset;
}

} // namespace

bool NativeSplineScatter::Valid() const noexcept {
    if (DistributionMode > static_cast<std::uint32_t>(SplineScatterMode::ClosedAreaFill)) return false;
    if (!std::isfinite(Spacing) || Spacing < 0.25f || Spacing > 10000.0f) return false;
    if (!std::isfinite(Density) || Density < 0.0001f || Density > 100.0f) return false;
    if (MaxInstances == 0u || MaxInstances > 65536u) return false;
    if (!std::isfinite(LateralOffsetMin) || !std::isfinite(LateralOffsetMax) ||
        LateralOffsetMin > LateralOffsetMax) return false;
    if (!std::isfinite(VerticalOffset) || std::abs(VerticalOffset) > 1000.0f) return false;
    if (!std::isfinite(PositionJitter) || PositionJitter < 0.0f || PositionJitter > 500.0f) return false;
    if (!std::isfinite(ScaleMin) || !std::isfinite(ScaleMax) ||
        ScaleMin <= 0.0f || ScaleMax < ScaleMin || ScaleMax > 100.0f) return false;
    if (!std::isfinite(YawRandomDeg) || YawRandomDeg < 0.0f || YawRandomDeg > 720.0f) return false;
    if (!std::isfinite(CullDistance) || CullDistance < 5.0f || CullDistance > 50000.0f) return false;
    return true;
}

bool NativeSplineScatter::Read(const std::string& text) {
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    std::string tag;
    if (!(in >> tag) || tag != "spline-scatter-v1") return false;

    NativeSplineScatter parsed{};
    std::uint32_t alignU32 = 1u, snapU32 = 0u, visU32 = 1u;
    std::string meshTok, matTok;
    if (!(in >> parsed.TargetSplineEntityUUID >> parsed.DistributionMode >> parsed.Spacing >> parsed.Density >>
          parsed.Seed >> parsed.MaxInstances >> parsed.LateralOffsetMin >> parsed.LateralOffsetMax >>
          parsed.VerticalOffset >> parsed.PositionJitter >> parsed.ScaleMin >> parsed.ScaleMax >>
          parsed.YawRandomDeg >> alignU32 >> snapU32 >> visU32 >> parsed.CullDistance >> meshTok >> matTok) ||
        !DecodeHexTok(meshTok, parsed.MeshPath) ||
        !DecodeHexTok(matTok, parsed.MaterialPath)) {
        return false;
    }
    in >> std::ws;
    if (!in.eof()) return false;
    parsed.AlignToSpline = (alignU32 != 0u);
    parsed.SnapToTerrain = (snapU32 != 0u);
    parsed.Visible = (visU32 != 0u);
    if (!parsed.Valid()) return false;
    *this = std::move(parsed);
    return true;
}

std::string NativeSplineScatter::Write() const {
    if (!Valid()) return {};
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(9)
        << "spline-scatter-v1 "
        << TargetSplineEntityUUID << ' '
        << DistributionMode << ' '
        << Spacing << ' '
        << Density << ' '
        << Seed << ' '
        << MaxInstances << ' '
        << LateralOffsetMin << ' '
        << LateralOffsetMax << ' '
        << VerticalOffset << ' '
        << PositionJitter << ' '
        << ScaleMin << ' '
        << ScaleMax << ' '
        << YawRandomDeg << ' '
        << (AlignToSpline ? 1u : 0u) << ' '
        << (SnapToTerrain ? 1u : 0u) << ' '
        << (Visible ? 1u : 0u) << ' '
        << CullDistance << ' '
        << EncodeHexTok(MeshPath) << ' '
        << EncodeHexTok(MaterialPath);
    return out.str();
}

void NativeSplineScatter::RemapEntities(const Kite::SDK::EntityRemap* remaps, std::uint32_t count) noexcept {
    if (!remaps || count == 0u || TargetSplineEntityUUID == 0u) return;
    for (std::uint32_t i = 0u; i < count; ++i) {
        if (remaps[i].Source == TargetSplineEntityUUID) {
            TargetSplineEntityUUID = remaps[i].Destination;
            break;
        }
    }
}

bool SplineScatterBuilder::Build(const NativeSplineScatter& scatter,
                                 const SplineArcLengthTable& worldTable,
                                 const Kite::SDK::WorldQueryService* worldQuery,
                                 std::uint64_t owner,
                                 BuiltSplineScatterBatch& outBatch) {
    outBatch = {};
    const float totalLen = worldTable.TotalLength();
    if (!scatter.Valid() || totalLen <= 1e-4f) return false;

    outBatch.BoundsMin[0] = outBatch.BoundsMin[1] = outBatch.BoundsMin[2] = 1e20f;
    outBatch.BoundsMax[0] = outBatch.BoundsMax[1] = outBatch.BoundsMax[2] = -1e20f;

    ScatterPrng rng(scatter.Seed);
    static constexpr float kUpWorld[3]{0.0f, 1.0f, 0.0f};
    static constexpr float kRightWorld[3]{1.0f, 0.0f, 0.0f};
    static constexpr float kFwdWorld[3]{0.0f, 0.0f, 1.0f};

    if (static_cast<SplineScatterMode>(scatter.DistributionMode) == SplineScatterMode::ClosedAreaFill) {
        const std::uint32_t polySamples = std::clamp<std::uint32_t>(
            static_cast<std::uint32_t>(std::ceil(totalLen / 1.5f)), 4u, 512u);
        std::vector<std::array<float, 2>> polyXZ;
        polyXZ.reserve(polySamples);
        float minX = 1e20f, minZ = 1e20f, maxX = -1e20f, maxZ = -1e20f, sumY = 0.0f;
        for (std::uint32_t i = 0u; i < polySamples; ++i) {
            const float d = (static_cast<float>(i) / static_cast<float>(polySamples)) * totalLen;
            const SplineFrameSample s = worldTable.SampleAtDistance(d);
            polyXZ.push_back({s.Position[0], s.Position[2]});
            minX = std::min(minX, s.Position[0]);
            maxX = std::max(maxX, s.Position[0]);
            minZ = std::min(minZ, s.Position[2]);
            maxZ = std::max(maxZ, s.Position[2]);
            sumY += s.Position[1];
        }
        if (polyXZ.size() < 3u) return false;
        const float meanY = sumY / static_cast<float>(polyXZ.size());

        const float cellSize = std::clamp(1.0f / std::sqrt(std::max(0.0005f, scatter.Density)), 0.5f, 50.0f);
        const std::uint32_t nx = std::clamp<std::uint32_t>(
            static_cast<std::uint32_t>(std::ceil((maxX - minX) / cellSize)), 1u, 256u);
        const std::uint32_t nz = std::clamp<std::uint32_t>(
            static_cast<std::uint32_t>(std::ceil((maxZ - minZ) / cellSize)), 1u, 256u);
        const float jitterFrac = std::clamp(scatter.PositionJitter, 0.0f, 0.9f);

        for (std::uint32_t gz = 0u; gz < nz && outBatch.Instances.size() < scatter.MaxInstances; ++gz) {
            for (std::uint32_t gx = 0u; gx < nx && outBatch.Instances.size() < scatter.MaxInstances; ++gx) {
                const float ox = 0.5f + rng.Range(-0.45f, 0.45f) * jitterFrac;
                const float oz = 0.5f + rng.Range(-0.45f, 0.45f) * jitterFrac;
                const float wx = minX + (static_cast<float>(gx) + ox) * cellSize;
                const float wz = minZ + (static_cast<float>(gz) + oz) * cellSize;
                if (!PointInPolygonXZ(wx, wz, polyXZ)) continue;

                const float wy = ResolveSurfaceY(scatter, worldQuery, owner, wx, meanY, wz);
                const float yaw = rng.Range(-0.5f * scatter.YawRandomDeg, 0.5f * scatter.YawRandomDeg);
                const float sc = rng.Range(scatter.ScaleMin, scatter.ScaleMax);
                EmitInstance(outBatch, wx, wy, wz, kRightWorld, kUpWorld, kFwdWorld, yaw, sc, rng.NextU32());
            }
        }
    } else {
        const float step = std::max(0.25f, scatter.Spacing);
        const std::uint32_t count = std::clamp<std::uint32_t>(
            static_cast<std::uint32_t>(std::floor(totalLen / step)) + 1u, 1u, scatter.MaxInstances);

        for (std::uint32_t i = 0u; i < count; ++i) {
            const float baseD = std::min(totalLen, static_cast<float>(i) * step);
            const float jitterFwd = rng.Range(-scatter.PositionJitter, scatter.PositionJitter);
            const float sampleD = std::clamp(baseD + jitterFwd, 0.0f, totalLen);
            const SplineFrameSample s = worldTable.SampleAtDistance(sampleD);

            const float lat = rng.Range(scatter.LateralOffsetMin, scatter.LateralOffsetMax) +
                              rng.Range(-scatter.PositionJitter, scatter.PositionJitter);
            const float wx = s.Position[0] + s.Right[0] * lat;
            const float wz = s.Position[2] + s.Right[2] * lat;
            const float fallbackY = s.Position[1] + s.Right[1] * lat;
            const float wy = ResolveSurfaceY(scatter, worldQuery, owner, wx, fallbackY, wz);

            const float yaw = rng.Range(-0.5f * scatter.YawRandomDeg, 0.5f * scatter.YawRandomDeg);
            const float sc = rng.Range(scatter.ScaleMin, scatter.ScaleMax);
            if (scatter.AlignToSpline) {
                EmitInstance(outBatch, wx, wy, wz, s.Right, s.Up, s.Tangent, yaw, sc, rng.NextU32());
            } else {
                EmitInstance(outBatch, wx, wy, wz, kRightWorld, kUpWorld, kFwdWorld, yaw, sc, rng.NextU32());
            }
        }
    }

    if (outBatch.Instances.empty()) {
        outBatch.BoundsMin[0] = outBatch.BoundsMin[1] = outBatch.BoundsMin[2] = -0.5f;
        outBatch.BoundsMax[0] = outBatch.BoundsMax[1] = outBatch.BoundsMax[2] = 0.5f;
    }
    return !outBatch.Instances.empty();
}

} // namespace KiteSpline
