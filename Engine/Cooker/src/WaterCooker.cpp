#include <Kite/WaterCooker.hpp>

#include <Kite/DerivedCacheStore.hpp>
#include <Kite/SectionedBinaryContainer.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <istream>
#include <locale>
#include <sstream>
#include <string>

namespace Kite {
namespace {

bool IsFinite3(const std::array<float, 3>& v) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool InRange(float v, float lo, float hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
}

bool ReadBoolFlag(std::istream& in, bool& out) {
    uint32_t v = 0u;
    if (!(in >> v) || v > 1u) return false;
    out = (v != 0u);
    return true;
}

bool ReadQuotedToken(std::istream& in, std::string& out) {
    in >> std::ws;
    if (in.peek() != '"') {
        return static_cast<bool>(in >> out);
    }
    in.get();
    out.clear();
    char ch = '\0';
    while (in.get(ch)) {
        if (ch == '\\') {
            char next = '\0';
            if (!in.get(next)) return false;
            out.push_back(next);
        } else if (ch == '"') {
            return true;
        } else {
            out.push_back(ch);
        }
        if (out.size() > 4096u) return false;
    }
    return false;
}

bool ConsumeEof(std::istream& in) {
    in >> std::ws;
    return in.eof();
}

bool ReadOptics(std::istream& in, ParsedWaterOptics& o) {
    return static_cast<bool>(
        in >> o.AbsorptionRGB[0] >> o.AbsorptionRGB[1] >> o.AbsorptionRGB[2]
           >> o.ScatterRGB[0] >> o.ScatterRGB[1] >> o.ScatterRGB[2]
           >> o.Turbidity >> o.SubsurfaceStrength
           >> o.IndexOfRefraction >> o.RefractionDistortion
           >> o.NormalStrength >> o.Roughness
           >> o.FoamDepthFadeMeters >> o.FoamCrestThreshold
           >> o.CausticsIntensity >> o.ShorelineWetnessHeight);
}

void AppendF32(std::vector<uint8_t>& buf, float v) {
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    buf.push_back(static_cast<uint8_t>(bits & 0xFFu));
    buf.push_back(static_cast<uint8_t>((bits >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((bits >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((bits >> 24) & 0xFFu));
}

void AppendU32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

double Orient2D(double ax, double az, double bx, double bz, double cx, double cz) noexcept {
    return (bx - ax) * (cz - az) - (bz - az) * (cx - ax);
}

bool SegmentsProperlyIntersect(double ax, double az, double bx, double bz,
                               double cx, double cz, double dx, double dz) noexcept {
    const double d1 = Orient2D(cx, cz, dx, dz, ax, az);
    const double d2 = Orient2D(cx, cz, dx, dz, bx, bz);
    const double d3 = Orient2D(ax, az, bx, bz, cx, cz);
    const double d4 = Orient2D(ax, az, bx, bz, dx, dz);
    return ((d1 > 1e-6 && d2 < -1e-6) || (d1 < -1e-6 && d2 > 1e-6)) &&
           ((d3 > 1e-6 && d4 < -1e-6) || (d3 < -1e-6 && d4 > 1e-6));
}

} // namespace

bool WaterCooker::ValidateOptics(const ParsedWaterOptics& o, std::string* outReason) {
    auto fail = [&](std::string msg) {
        if (outReason) *outReason = std::move(msg);
        return false;
    };
    if (!IsFinite3(o.AbsorptionRGB) || o.AbsorptionRGB[0] < 0.0f || o.AbsorptionRGB[1] < 0.0f || o.AbsorptionRGB[2] < 0.0f ||
        o.AbsorptionRGB[0] > 25.0f || o.AbsorptionRGB[1] > 25.0f || o.AbsorptionRGB[2] > 25.0f) {
        return fail("Water AbsorptionRGB components must be finite and in [0, 25]");
    }
    if (!IsFinite3(o.ScatterRGB) || o.ScatterRGB[0] < 0.0f || o.ScatterRGB[1] < 0.0f || o.ScatterRGB[2] < 0.0f ||
        o.ScatterRGB[0] > 10.0f || o.ScatterRGB[1] > 10.0f || o.ScatterRGB[2] > 10.0f) {
        return fail("Water ScatterRGB components must be finite and in [0, 10]");
    }
    if (!InRange(o.Turbidity, 0.0f, 1.0f)) return fail("Water Turbidity must be in [0, 1]");
    if (!InRange(o.SubsurfaceStrength, 0.0f, 8.0f)) return fail("Water SubsurfaceStrength must be in [0, 8]");
    if (!InRange(o.IndexOfRefraction, 1.0f, 2.5f)) return fail("Water IndexOfRefraction must be in [1.0, 2.5]");
    if (!InRange(o.RefractionDistortion, 0.0f, 4.0f)) return fail("Water RefractionDistortion must be in [0, 4]");
    if (!InRange(o.NormalStrength, 0.0f, 8.0f)) return fail("Water NormalStrength must be in [0, 8]");
    if (!InRange(o.Roughness, 0.002f, 1.0f)) return fail("Water Roughness must be in [0.002, 1.0]");
    if (!InRange(o.FoamDepthFadeMeters, 0.01f, 50.0f)) return fail("Water FoamDepthFadeMeters must be in [0.01, 50]");
    if (!InRange(o.FoamCrestThreshold, 0.0f, 4.0f)) return fail("Water FoamCrestThreshold must be in [0, 4]");
    if (!InRange(o.CausticsIntensity, 0.0f, 10.0f)) return fail("Water CausticsIntensity must be in [0, 10]");
    if (!InRange(o.ShorelineWetnessHeight, 0.0f, 10.0f)) return fail("Water ShorelineWetnessHeight must be in [0, 10]");
    return true;
}

bool WaterCooker::ParsePassiveOceanPayload(std::string_view payloadText, ParsedPassiveOceanWater& out) {
    std::istringstream in{ std::string(payloadText) };
    in.imbue(std::locale::classic());
    std::string magic, kind;
    if (!(in >> magic >> kind) || magic != "water-native-v1" || kind != "ocean") return false;
    ParsedPassiveOceanWater p{};
    if (!(in >> p.SeaLevelY >> p.SwellAmplitude >> p.SwellWavelength
             >> p.SwellSteepness >> p.Choppiness >> p.WindCoupling
             >> p.WindDirectionDeg >> p.WaveOctaves >> p.ClipmapRadiusMeters
             >> p.ClipmapBaseCellMeters >> p.ClipmapRingCount)) {
        return false;
    }
    if (!ReadBoolFlag(in, p.Visible) ||
        !ReadBoolFlag(in, p.InfiniteHorizon) ||
        !ReadBoolFlag(in, p.EnableFFT) ||
        !ReadBoolFlag(in, p.EnableReflections) ||
        !ReadBoolFlag(in, p.EnableCaustics) ||
        !ReadQuotedToken(in, p.MaterialPath) ||
        !ReadOptics(in, p.Optics) ||
        !ConsumeEof(in)) {
        return false;
    }
    out = std::move(p);
    return true;
}

bool WaterCooker::ParsePassiveLakePayload(std::string_view payloadText, ParsedPassiveLakeWater& out) {
    std::istringstream in{ std::string(payloadText) };
    in.imbue(std::locale::classic());
    std::string magic, kind;
    if (!(in >> magic >> kind) || magic != "water-native-v1" || kind != "lake") return false;
    ParsedPassiveLakeWater p{};
    if (!(in >> p.ElevationY >> p.DepthMeters >> p.WaveAmplitude
             >> p.WaveWavelength >> p.WaveSteepness >> p.ShorelineWidth) ||
        !ReadBoolFlag(in, p.CarveTerrainBasin) ||
        !(in >> p.BasinCarveDepth >> p.BasinCarveBlendWidth) ||
        !ReadBoolFlag(in, p.ExportNavWater) ||
        !ReadBoolFlag(in, p.EnableReflections) ||
        !ReadBoolFlag(in, p.EnableCaustics) ||
        !ReadBoolFlag(in, p.Visible) ||
        !ReadQuotedToken(in, p.MaterialPath) ||
        !ReadQuotedToken(in, p.SurfaceTag) ||
        !ReadOptics(in, p.Optics)) {
        return false;
    }
    uint32_t ptCount = 0u;
    if (!(in >> ptCount) || ptCount > 4096u) return false;
    p.BoundaryPoints.resize(ptCount);
    for (uint32_t i = 0u; i < ptCount; ++i) {
        if (!(in >> p.BoundaryPoints[i].LocalX >> p.BoundaryPoints[i].LocalZ >> p.BoundaryPoints[i].ShoreSlopeWidth)) {
            return false;
        }
    }
    if (!ConsumeEof(in)) return false;
    out = std::move(p);
    return true;
}

bool WaterCooker::ParsePassiveWaterVolumePayload(std::string_view payloadText, ParsedPassiveWaterVolume& out) {
    std::istringstream in{ std::string(payloadText) };
    in.imbue(std::locale::classic());
    std::string magic, kind;
    if (!(in >> magic >> kind) || magic != "water-native-v1" || kind != "volume") return false;
    ParsedPassiveWaterVolume p{};
    if (!(in >> p.HalfExtents[0] >> p.HalfExtents[1] >> p.HalfExtents[2]
             >> p.FlowVelocity[0] >> p.FlowVelocity[1] >> p.FlowVelocity[2]
             >> p.FluidDensity >> p.LinearDrag >> p.AngularDrag
             >> p.TurbidityOverride >> p.Priority) ||
        !ReadQuotedToken(in, p.UnderwaterReverbPreset) ||
        !ReadBoolFlag(in, p.AffectsBuoyancy) ||
        !ReadBoolFlag(in, p.AffectsCameraUnderwater) ||
        !ReadBoolFlag(in, p.EnableCurrentForce) ||
        !ReadBoolFlag(in, p.Active) ||
        !ConsumeEof(in)) {
        return false;
    }
    out = std::move(p);
    return true;
}

bool WaterCooker::ParsePassiveBuoyancyPayload(std::string_view payloadText, ParsedPassiveBuoyancy& out) {
    std::istringstream in{ std::string(payloadText) };
    in.imbue(std::locale::classic());
    std::string magic, kind;
    if (!(in >> magic >> kind) || magic != "water-native-v1" || kind != "buoyancy") return false;
    ParsedPassiveBuoyancy p{};
    if (!(in >> p.TargetWaterEntityUUID >> p.FluidDensity >> p.BuoyancyMultiplier
             >> p.LinearDragCoefficient >> p.AngularDragCoefficient
             >> p.KeelAlignmentStrength >> p.MaxSubmersionForce >> p.SplashSpeedThreshold) ||
        !ReadBoolFlag(in, p.EmitWakes) ||
        !ReadBoolFlag(in, p.EnableCurrentDrag)) {
        return false;
    }
    uint32_t pc = 0u;
    if (!(in >> pc) || pc > 128u) return false;
    p.Pontoons.resize(pc);
    for (uint32_t i = 0u; i < pc; ++i) {
        auto& pt = p.Pontoons[i];
        if (!(in >> pt.LocalOffset[0] >> pt.LocalOffset[1] >> pt.LocalOffset[2]
                 >> pt.Radius >> pt.BuoyancyScale >> pt.DragScale)) {
            return false;
        }
    }
    if (!ConsumeEof(in)) return false;
    out = std::move(p);
    return true;
}

bool WaterCooker::ParsePassiveWakeEmitterPayload(std::string_view payloadText, ParsedPassiveWakeEmitter& out) {
    std::istringstream in{ std::string(payloadText) };
    in.imbue(std::locale::classic());
    std::string magic, kind;
    if (!(in >> magic >> kind) || magic != "water-native-v1" || kind != "wake") return false;
    ParsedPassiveWakeEmitter p{};
    if (!(in >> p.TargetWaterEntityUUID
             >> p.LocalOffset[0] >> p.LocalOffset[1] >> p.LocalOffset[2]
             >> p.RadiusMeters >> p.ImpulseStrength >> p.KelvinWakeFactor
             >> p.TurbidityDeposit >> p.MinSpeedMetersPerSec >> p.EmissionIntervalSeconds) ||
        !ReadBoolFlag(in, p.EmitContinuously) ||
        !ReadBoolFlag(in, p.EmitOnWaterEntry) ||
        !ConsumeEof(in)) {
        return false;
    }
    out = std::move(p);
    return true;
}

bool WaterCooker::ValidateLakePolygon(const ParsedPassiveLakeWater& lake, std::string* outReason) {
    auto fail = [&](std::string msg) {
        if (outReason) *outReason = std::move(msg);
        return false;
    };
    const size_t n = lake.BoundaryPoints.size();
    if (n < 3u || n > 1024u) {
        return fail("Lake BoundaryPoints must contain [3, 1024] vertices");
    }
    double area2 = 0.0;
    for (size_t i = 0u; i < n; ++i) {
        const auto& a = lake.BoundaryPoints[i];
        const auto& b = lake.BoundaryPoints[(i + 1u) % n];
        if (!std::isfinite(a.LocalX) || !std::isfinite(a.LocalZ) || !std::isfinite(a.ShoreSlopeWidth)) {
            return fail("Lake boundary vertex contains non-finite coordinate");
        }
        const double edgeLen = std::hypot(b.LocalX - a.LocalX, b.LocalZ - a.LocalZ);
        if (edgeLen < 0.05) {
            return fail("Lake boundary contains degenerate zero-length segment");
        }
        area2 += static_cast<double>(a.LocalX) * b.LocalZ - static_cast<double>(b.LocalX) * a.LocalZ;
    }
    if (std::abs(area2) * 0.5 < 0.25) {
        return fail("Lake polygon encloses near-zero surface area");
    }
    for (size_t i = 0u; i < n; ++i) {
        const auto& a = lake.BoundaryPoints[i];
        const auto& b = lake.BoundaryPoints[(i + 1u) % n];
        for (size_t j = i + 2u; j < n; ++j) {
            if (i == 0u && j + 1u == n) continue;
            const auto& c = lake.BoundaryPoints[j];
            const auto& d = lake.BoundaryPoints[(j + 1u) % n];
            if (SegmentsProperlyIntersect(a.LocalX, a.LocalZ, b.LocalX, b.LocalZ,
                                          c.LocalX, c.LocalZ, d.LocalX, d.LocalZ)) {
                return fail("Lake boundary polygon is self-intersecting");
            }
        }
    }
    return true;
}

SHA256Digest WaterCooker::ComputeLakeWaterProductKey(uint64_t sceneUUID,
                                                     uint64_t entityUUID,
                                                     const ParsedPassiveLakeWater& lake,
                                                     const SHA256Digest& cookProfileHash) {
    SHA256Hasher h;
    h.Update("KITE_WATER_LAKE_WATR_V1");
    h.UpdateU64(sceneUUID);
    h.UpdateU64(entityUUID);
    h.Update(&lake.ElevationY, sizeof(lake.ElevationY));
    h.Update(&lake.DepthMeters, sizeof(lake.DepthMeters));
    h.Update(&lake.BasinCarveDepth, sizeof(lake.BasinCarveDepth));
    h.Update(&lake.BasinCarveBlendWidth, sizeof(lake.BasinCarveBlendWidth));
    h.UpdateU32(static_cast<uint32_t>(lake.BoundaryPoints.size()));
    for (const auto& pt : lake.BoundaryPoints) {
        h.Update(&pt.LocalX, sizeof(pt.LocalX));
        h.Update(&pt.LocalZ, sizeof(pt.LocalZ));
        h.Update(&pt.ShoreSlopeWidth, sizeof(pt.ShoreSlopeWidth));
    }

    DerivedProductKeyInput in{};
    in.CanonicalAssetUUID = entityUUID;
    in.NormalizedPath = "water/lake_" + std::to_string(sceneUUID) + "_" + std::to_string(entityUUID);
    in.SourceContentHash = h.Finalize();
    in.TransitiveDepsHash = in.SourceContentHash;
    in.CookProfileHash = cookProfileHash;
    in.ProducerTag = "WaterCooker_WATR_V1";
    in.ProducerSchemaVersion = ProducerSchemaVersion;
    in.ProducerToolVersion = 1u;
    return DerivedCacheStore::ComputeProductKey(in);
}

SHA256Digest WaterCooker::ComputeOceanWaterProductKey(uint64_t sceneUUID,
                                                      uint64_t entityUUID,
                                                      const ParsedPassiveOceanWater& ocean,
                                                      const SHA256Digest& cookProfileHash) {
    SHA256Hasher h;
    h.Update("KITE_WATER_OCEAN_WATR_V1");
    h.UpdateU64(sceneUUID);
    h.UpdateU64(entityUUID);
    h.Update(&ocean.SeaLevelY, sizeof(ocean.SeaLevelY));
    h.Update(&ocean.SwellAmplitude, sizeof(ocean.SwellAmplitude));
    h.Update(&ocean.SwellWavelength, sizeof(ocean.SwellWavelength));
    h.Update(&ocean.ClipmapRadiusMeters, sizeof(ocean.ClipmapRadiusMeters));
    h.Update(&ocean.ClipmapBaseCellMeters, sizeof(ocean.ClipmapBaseCellMeters));
    h.UpdateU32(ocean.ClipmapRingCount);

    DerivedProductKeyInput in{};
    in.CanonicalAssetUUID = entityUUID;
    in.NormalizedPath = "water/ocean_" + std::to_string(sceneUUID) + "_" + std::to_string(entityUUID);
    in.SourceContentHash = h.Finalize();
    in.TransitiveDepsHash = in.SourceContentHash;
    in.CookProfileHash = cookProfileHash;
    in.ProducerTag = "WaterCooker_WATR_V1";
    in.ProducerSchemaVersion = ProducerSchemaVersion;
    in.ProducerToolVersion = 1u;
    return DerivedCacheStore::ComputeProductKey(in);
}

bool WaterCooker::CookLakeWaterBinary(const ParsedPassiveLakeWater& lake,
                                      const SHA256Digest& productKey,
                                      WaterCookResult& outResult) {
    outResult = {};
    if (!ValidateLakePolygon(lake, &outResult.ErrorMessage)) {
        return false;
    }

    std::vector<uint8_t> payload;
    AppendU32(payload, 1u); // BodyKind = Lake
    AppendF32(payload, static_cast<float>(lake.ElevationY));
    AppendF32(payload, lake.DepthMeters);
    AppendF32(payload, lake.Optics.AbsorptionRGB[0]);
    AppendF32(payload, lake.Optics.AbsorptionRGB[1]);
    AppendF32(payload, lake.Optics.AbsorptionRGB[2]);
    AppendF32(payload, lake.Optics.ScatterRGB[0]);
    AppendF32(payload, lake.Optics.ScatterRGB[1]);
    AppendF32(payload, lake.Optics.ScatterRGB[2]);
    AppendF32(payload, lake.Optics.Turbidity);
    const uint32_t vCount = static_cast<uint32_t>(lake.BoundaryPoints.size());
    AppendU32(payload, vCount);
    for (const auto& pt : lake.BoundaryPoints) {
        AppendF32(payload, pt.LocalX);
        AppendF32(payload, pt.LocalZ);
        AppendF32(payload, pt.ShoreSlopeWidth);
    }

    SectionedBinaryWriter::SectionInput sec{};
    std::memcpy(sec.FourCC, "WATR", 4);
    sec.SchemaVersion = kWaterKtdcSchemaVersion;
    sec.Data = std::move(payload);

    if (!SectionedBinaryWriter::Serialize(
            "WATR", productKey, { std::move(sec) }, outResult.CookedBytes, 0u, &outResult.ErrorMessage)) {
        return false;
    }
    outResult.ProductKey = productKey;
    outResult.BoundaryVertexCount = vCount;
    outResult.TriangleCount = (vCount >= 3u) ? (vCount - 2u) : 0u;
    outResult.Success = true;
    return true;
}

bool WaterCooker::CookOceanWaterBinary(const ParsedPassiveOceanWater& ocean,
                                       const SHA256Digest& productKey,
                                       WaterCookResult& outResult) {
    outResult = {};
    std::vector<uint8_t> payload;
    AppendU32(payload, 0u); // BodyKind = Ocean
    AppendF32(payload, static_cast<float>(ocean.SeaLevelY));
    AppendF32(payload, ocean.ClipmapRadiusMeters);
    AppendF32(payload, ocean.Optics.AbsorptionRGB[0]);
    AppendF32(payload, ocean.Optics.AbsorptionRGB[1]);
    AppendF32(payload, ocean.Optics.AbsorptionRGB[2]);
    AppendF32(payload, ocean.Optics.ScatterRGB[0]);
    AppendF32(payload, ocean.Optics.ScatterRGB[1]);
    AppendF32(payload, ocean.Optics.ScatterRGB[2]);
    AppendF32(payload, ocean.Optics.Turbidity);
    AppendU32(payload, ocean.ClipmapRingCount);

    SectionedBinaryWriter::SectionInput sec{};
    std::memcpy(sec.FourCC, "WATR", 4);
    sec.SchemaVersion = kWaterKtdcSchemaVersion;
    sec.Data = std::move(payload);

    if (!SectionedBinaryWriter::Serialize(
            "WATR", productKey, { std::move(sec) }, outResult.CookedBytes, 0u, &outResult.ErrorMessage)) {
        return false;
    }
    outResult.ProductKey = productKey;
    outResult.BoundaryVertexCount = ocean.ClipmapRingCount * 4u;
    outResult.TriangleCount = ocean.ClipmapRingCount * 64u;
    outResult.Success = true;
    return true;
}

bool WaterCooker::ValidateCookedWaterBinary(std::span<const uint8_t> ktdcBytes,
                                            const SHA256Digest& expectedKey,
                                            std::string* outError) {
    SectionedBinaryReader reader;
    if (!reader.Parse(ktdcBytes, "WATR", outError)) return false;
    if (reader.ProductKey() != expectedKey) {
        if (outError) *outError = "Cooked water WATR ProductKey mismatch";
        return false;
    }
    std::span<const uint8_t> sec;
    if (reader.ReadSection("WATR", kWaterKtdcSchemaVersion, sec, outError) !=
        SectionedBinaryReader::SectionReadStatus::Ok || sec.size() < 44u) {
        if (outError && outError->empty()) *outError = "Missing or truncated WATR section";
        return false;
    }
    return true;
}

} // namespace Kite
