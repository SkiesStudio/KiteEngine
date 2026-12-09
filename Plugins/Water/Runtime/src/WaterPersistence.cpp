#include <KiteWater/NativeWater.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <istream>
#include <locale>
#include <ostream>
#include <sstream>
#include <string>

namespace KiteWater {
namespace {

bool IsFinite3(const std::array<float, 3>& v) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool InRange(float v, float lo, float hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
}

bool InRangeD(double v, double lo, double hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
}

void WriteQuotedToken(std::ostream& out, const std::string& s) {
    out << '"';
    for (const char ch : s) {
        if (ch == '"' || ch == '\\') {
            out << '\\';
        }
        out << ch;
    }
    out << '"';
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

bool ReadBoolFlag(std::istream& in, bool& out) {
    std::uint32_t v = 0u;
    if (!(in >> v) || v > 1u) return false;
    out = (v != 0u);
    return true;
}

std::uint64_t RemapSingleUuid(std::uint64_t id,
                              const Kite::SDK::EntityRemap* remaps,
                              std::uint32_t count) noexcept {
    if (!remaps || id == 0ull) return id;
    for (std::uint32_t i = 0u; i < count; ++i) {
        if (remaps[i].Source == id) {
            return remaps[i].Destination;
        }
    }
    return id;
}

void WriteOptics(std::ostream& out, const WaterOpticalSettings& o) {
    out << o.AbsorptionRGB[0] << ' ' << o.AbsorptionRGB[1] << ' ' << o.AbsorptionRGB[2] << ' '
        << o.ScatterRGB[0] << ' ' << o.ScatterRGB[1] << ' ' << o.ScatterRGB[2] << ' '
        << o.Turbidity << ' ' << o.SubsurfaceStrength << ' '
        << o.IndexOfRefraction << ' ' << o.RefractionDistortion << ' '
        << o.NormalStrength << ' ' << o.Roughness << ' '
        << o.FoamDepthFadeMeters << ' ' << o.FoamCrestThreshold << ' '
        << o.CausticsIntensity << ' ' << o.ShorelineWetnessHeight;
}

bool ReadOptics(std::istream& in, WaterOpticalSettings& o) {
    if (!(in >> o.AbsorptionRGB[0] >> o.AbsorptionRGB[1] >> o.AbsorptionRGB[2] >>
          o.ScatterRGB[0] >> o.ScatterRGB[1] >> o.ScatterRGB[2] >>
          o.Turbidity >> o.SubsurfaceStrength >>
          o.IndexOfRefraction >> o.RefractionDistortion >>
          o.NormalStrength >> o.Roughness >>
          o.FoamDepthFadeMeters >> o.FoamCrestThreshold >>
          o.CausticsIntensity >> o.ShorelineWetnessHeight)) {
        return false;
    }
    return o.Valid();
}

bool ConsumeEof(std::istream& in) {
    in >> std::ws;
    return in.eof();
}

} // namespace

bool WaterOpticalSettings::Valid() const noexcept {
    return IsFinite3(AbsorptionRGB) &&
           AbsorptionRGB[0] >= 0.0f && AbsorptionRGB[1] >= 0.0f && AbsorptionRGB[2] >= 0.0f &&
           AbsorptionRGB[0] <= 25.0f && AbsorptionRGB[1] <= 25.0f && AbsorptionRGB[2] <= 25.0f &&
           IsFinite3(ScatterRGB) &&
           ScatterRGB[0] >= 0.0f && ScatterRGB[1] >= 0.0f && ScatterRGB[2] >= 0.0f &&
           ScatterRGB[0] <= 10.0f && ScatterRGB[1] <= 10.0f && ScatterRGB[2] <= 10.0f &&
           InRange(Turbidity, 0.0f, 1.0f) &&
           InRange(SubsurfaceStrength, 0.0f, 8.0f) &&
           InRange(IndexOfRefraction, 1.0f, 2.5f) &&
           InRange(RefractionDistortion, 0.0f, 4.0f) &&
           InRange(NormalStrength, 0.0f, 8.0f) &&
           InRange(Roughness, 0.002f, 1.0f) &&
           InRange(FoamDepthFadeMeters, 0.01f, 50.0f) &&
           InRange(FoamCrestThreshold, 0.0f, 4.0f) &&
           InRange(CausticsIntensity, 0.0f, 10.0f) &&
           InRange(ShorelineWetnessHeight, 0.0f, 10.0f);
}

bool NativeOceanWater::Valid() const noexcept {
    return InRangeD(SeaLevelY, -100000.0, 100000.0) &&
           InRange(SwellAmplitude, 0.0f, 25.0f) &&
           InRange(SwellWavelength, 0.5f, 1000.0f) &&
           InRange(SwellSteepness, 0.0f, 1.0f) &&
           InRange(Choppiness, 0.0f, 4.0f) &&
           InRange(WindCoupling, 0.0f, 8.0f) &&
           InRange(WindDirectionDeg, -360.0f, 360.0f) &&
           WaveOctaves >= 1u && WaveOctaves <= 8u &&
           InRange(ClipmapRadiusMeters, 256.0f, 262144.0f) &&
           InRange(ClipmapBaseCellMeters, 0.02f, 8.0f) &&
           ClipmapRingCount >= 1u && ClipmapRingCount <= 16u &&
           Optics.Valid();
}

bool NativeOceanWater::Read(const std::string& text) {
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    std::string magic, kind;
    if (!(in >> magic >> kind) || magic != "water-native-v1" || kind != "ocean") {
        return false;
    }
    NativeOceanWater parsed{};
    if (!(in >> parsed.SeaLevelY >> parsed.SwellAmplitude >> parsed.SwellWavelength >>
          parsed.SwellSteepness >> parsed.Choppiness >> parsed.WindCoupling >>
          parsed.WindDirectionDeg >> parsed.WaveOctaves >> parsed.ClipmapRadiusMeters >>
          parsed.ClipmapBaseCellMeters >> parsed.ClipmapRingCount)) {
        return false;
    }
    if (!ReadBoolFlag(in, parsed.Visible) ||
        !ReadBoolFlag(in, parsed.InfiniteHorizon) ||
        !ReadBoolFlag(in, parsed.EnableFFT) ||
        !ReadBoolFlag(in, parsed.EnableReflections) ||
        !ReadBoolFlag(in, parsed.EnableCaustics) ||
        !ReadQuotedToken(in, parsed.MaterialPath) ||
        !ReadOptics(in, parsed.Optics) ||
        !ConsumeEof(in) ||
        !parsed.Valid()) {
        return false;
    }
    parsed.SceneId = SceneId;
    parsed.EntityId = EntityId;
    parsed.Running = Running;
    parsed.ContentRevision = ContentRevision + 1ull;
    *this = std::move(parsed);
    return true;
}

std::string NativeOceanWater::Write() const {
    if (!Valid()) return {};
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "water-native-v1 ocean "
        << std::setprecision(17) << SeaLevelY << ' '
        << std::setprecision(9)
        << SwellAmplitude << ' ' << SwellWavelength << ' '
        << SwellSteepness << ' ' << Choppiness << ' ' << WindCoupling << ' '
        << WindDirectionDeg << ' ' << WaveOctaves << ' '
        << ClipmapRadiusMeters << ' ' << ClipmapBaseCellMeters << ' ' << ClipmapRingCount << ' '
        << (Visible ? 1u : 0u) << ' '
        << (InfiniteHorizon ? 1u : 0u) << ' '
        << (EnableFFT ? 1u : 0u) << ' '
        << (EnableReflections ? 1u : 0u) << ' '
        << (EnableCaustics ? 1u : 0u) << ' ';
    WriteQuotedToken(out, MaterialPath);
    out << ' ';
    WriteOptics(out, Optics);
    return out.str();
}

void NativeOceanWater::RemapEntities(const Kite::SDK::EntityRemap*, std::uint32_t) noexcept {}

bool NativeLakeWater::Valid() const noexcept {
    if (!InRangeD(ElevationY, -100000.0, 100000.0) ||
        !InRange(DepthMeters, 0.05f, 1000.0f) ||
        !InRange(WaveAmplitude, 0.0f, 10.0f) ||
        !InRange(WaveWavelength, 0.2f, 250.0f) ||
        !InRange(WaveSteepness, 0.0f, 1.0f) ||
        !InRange(ShorelineWidth, 0.0f, 50.0f) ||
        !InRange(BasinCarveDepth, 0.0f, 1000.0f) ||
        !InRange(BasinCarveBlendWidth, 0.05f, 250.0f) ||
        !Optics.Valid() ||
        BoundaryPoints.size() < 3u || BoundaryPoints.size() > 1024u) {
        return false;
    }
    for (const auto& pt : BoundaryPoints) {
        if (!InRange(pt.LocalX, -50000.0f, 50000.0f) ||
            !InRange(pt.LocalZ, -50000.0f, 50000.0f) ||
            !InRange(pt.ShoreSlopeWidth, 0.0f, 250.0f)) {
            return false;
        }
    }
    return true;
}

bool NativeLakeWater::Read(const std::string& text) {
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    std::string magic, kind;
    if (!(in >> magic >> kind) || magic != "water-native-v1" || kind != "lake") {
        return false;
    }
    NativeLakeWater parsed{};
    parsed.BoundaryPoints.clear();
    if (!(in >> parsed.ElevationY >> parsed.DepthMeters >> parsed.WaveAmplitude >>
          parsed.WaveWavelength >> parsed.WaveSteepness >> parsed.ShorelineWidth)) {
        return false;
    }
    if (!ReadBoolFlag(in, parsed.CarveTerrainBasin)) return false;
    if (!(in >> parsed.BasinCarveDepth >> parsed.BasinCarveBlendWidth)) return false;
    if (!ReadBoolFlag(in, parsed.ExportNavWater) ||
        !ReadBoolFlag(in, parsed.EnableReflections) ||
        !ReadBoolFlag(in, parsed.EnableCaustics) ||
        !ReadBoolFlag(in, parsed.Visible) ||
        !ReadQuotedToken(in, parsed.MaterialPath) ||
        !ReadQuotedToken(in, parsed.SurfaceTag) ||
        !ReadOptics(in, parsed.Optics)) {
        return false;
    }
    if (parsed.SurfaceTag.empty()) {
        parsed.SurfaceTag = "Water";
    }
    std::uint32_t pointCount = 0u;
    if (!(in >> pointCount) || pointCount < 3u || pointCount > 1024u) {
        return false;
    }
    parsed.BoundaryPoints.resize(pointCount);
    for (std::uint32_t i = 0u; i < pointCount; ++i) {
        if (!(in >> parsed.BoundaryPoints[i].LocalX >>
              parsed.BoundaryPoints[i].LocalZ >>
              parsed.BoundaryPoints[i].ShoreSlopeWidth)) {
            return false;
        }
    }
    if (!ConsumeEof(in) || !parsed.Valid()) {
        return false;
    }
    parsed.SceneId = SceneId;
    parsed.EntityId = EntityId;
    parsed.Running = Running;
    parsed.ContentRevision = ContentRevision + 1ull;
    *this = std::move(parsed);
    return true;
}

std::string NativeLakeWater::Write() const {
    if (!Valid()) return {};
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "water-native-v1 lake "
        << std::setprecision(17) << ElevationY << ' '
        << std::setprecision(9)
        << DepthMeters << ' ' << WaveAmplitude << ' '
        << WaveWavelength << ' ' << WaveSteepness << ' ' << ShorelineWidth << ' '
        << (CarveTerrainBasin ? 1u : 0u) << ' '
        << BasinCarveDepth << ' ' << BasinCarveBlendWidth << ' '
        << (ExportNavWater ? 1u : 0u) << ' '
        << (EnableReflections ? 1u : 0u) << ' '
        << (EnableCaustics ? 1u : 0u) << ' '
        << (Visible ? 1u : 0u) << ' ';
    WriteQuotedToken(out, MaterialPath);
    out << ' ';
    WriteQuotedToken(out, SurfaceTag.empty() ? "Water" : SurfaceTag);
    out << ' ';
    WriteOptics(out, Optics);
    out << ' ' << static_cast<std::uint32_t>(BoundaryPoints.size());
    for (const auto& pt : BoundaryPoints) {
        out << ' ' << pt.LocalX << ' ' << pt.LocalZ << ' ' << pt.ShoreSlopeWidth;
    }
    return out.str();
}

void NativeLakeWater::RemapEntities(const Kite::SDK::EntityRemap*, std::uint32_t) noexcept {}

bool NativeWaterVolume::Valid() const noexcept {
    return IsFinite3(HalfExtents) &&
           HalfExtents[0] >= 0.1f && HalfExtents[1] >= 0.1f && HalfExtents[2] >= 0.1f &&
           HalfExtents[0] <= 50000.0f && HalfExtents[1] <= 5000.0f && HalfExtents[2] <= 50000.0f &&
           IsFinite3(FlowVelocity) &&
           std::abs(FlowVelocity[0]) <= 100.0f &&
           std::abs(FlowVelocity[1]) <= 100.0f &&
           std::abs(FlowVelocity[2]) <= 100.0f &&
           InRange(FluidDensity, 10.0f, 10000.0f) &&
           InRange(LinearDrag, 0.0f, 100.0f) &&
           InRange(AngularDrag, 0.0f, 100.0f) &&
           std::isfinite(TurbidityOverride) && TurbidityOverride >= -1.0f && TurbidityOverride <= 1.0f &&
           Priority <= 1000u;
}

bool NativeWaterVolume::Read(const std::string& text) {
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    std::string magic, kind;
    if (!(in >> magic >> kind) || magic != "water-native-v1" || kind != "volume") {
        return false;
    }
    NativeWaterVolume parsed{};
    if (!(in >> parsed.HalfExtents[0] >> parsed.HalfExtents[1] >> parsed.HalfExtents[2] >>
          parsed.FlowVelocity[0] >> parsed.FlowVelocity[1] >> parsed.FlowVelocity[2] >>
          parsed.FluidDensity >> parsed.LinearDrag >> parsed.AngularDrag >>
          parsed.TurbidityOverride >> parsed.Priority) ||
        !ReadQuotedToken(in, parsed.UnderwaterReverbPreset) ||
        !ReadBoolFlag(in, parsed.AffectsBuoyancy) ||
        !ReadBoolFlag(in, parsed.AffectsCameraUnderwater) ||
        !ReadBoolFlag(in, parsed.EnableCurrentForce) ||
        !ReadBoolFlag(in, parsed.Active) ||
        !ConsumeEof(in) ||
        !parsed.Valid()) {
        return false;
    }
    parsed.SceneId = SceneId;
    parsed.EntityId = EntityId;
    parsed.Running = Running;
    parsed.ContentRevision = ContentRevision + 1ull;
    *this = std::move(parsed);
    return true;
}

std::string NativeWaterVolume::Write() const {
    if (!Valid()) return {};
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(9)
        << "water-native-v1 volume "
        << HalfExtents[0] << ' ' << HalfExtents[1] << ' ' << HalfExtents[2] << ' '
        << FlowVelocity[0] << ' ' << FlowVelocity[1] << ' ' << FlowVelocity[2] << ' '
        << FluidDensity << ' ' << LinearDrag << ' ' << AngularDrag << ' '
        << TurbidityOverride << ' ' << Priority << ' ';
    WriteQuotedToken(out, UnderwaterReverbPreset);
    out << ' ' << (AffectsBuoyancy ? 1u : 0u) << ' '
        << (AffectsCameraUnderwater ? 1u : 0u) << ' '
        << (EnableCurrentForce ? 1u : 0u) << ' '
        << (Active ? 1u : 0u);
    return out.str();
}

void NativeWaterVolume::RemapEntities(const Kite::SDK::EntityRemap*, std::uint32_t) noexcept {}

bool NativeBuoyancyComponent::Valid() const noexcept {
    if (!InRange(FluidDensity, 10.0f, 10000.0f) ||
        !InRange(BuoyancyMultiplier, 0.0f, 20.0f) ||
        !InRange(LinearDragCoefficient, 0.0f, 100.0f) ||
        !InRange(AngularDragCoefficient, 0.0f, 100.0f) ||
        !InRange(KeelAlignmentStrength, 0.0f, 20.0f) ||
        !InRange(MaxSubmersionForce, 0.0f, 100000000.0f) ||
        !InRange(SplashSpeedThreshold, 0.0f, 100.0f) ||
        Pontoons.empty() || Pontoons.size() > 32u) {
        return false;
    }
    for (const auto& p : Pontoons) {
        if (!IsFinite3(p.LocalOffset) ||
            std::abs(p.LocalOffset[0]) > 500.0f ||
            std::abs(p.LocalOffset[1]) > 500.0f ||
            std::abs(p.LocalOffset[2]) > 500.0f ||
            !InRange(p.Radius, 0.02f, 50.0f) ||
            !InRange(p.BuoyancyScale, 0.0f, 20.0f) ||
            !InRange(p.DragScale, 0.0f, 20.0f)) {
            return false;
        }
    }
    return true;
}

bool NativeBuoyancyComponent::Read(const std::string& text) {
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    std::string magic, kind;
    if (!(in >> magic >> kind) || magic != "water-native-v1" || kind != "buoyancy") {
        return false;
    }
    NativeBuoyancyComponent parsed{};
    parsed.Pontoons.clear();
    if (!(in >> parsed.TargetWaterEntityUUID >> parsed.FluidDensity >>
          parsed.BuoyancyMultiplier >> parsed.LinearDragCoefficient >>
          parsed.AngularDragCoefficient >> parsed.KeelAlignmentStrength >>
          parsed.MaxSubmersionForce >> parsed.SplashSpeedThreshold) ||
        !ReadBoolFlag(in, parsed.EmitWakes) ||
        !ReadBoolFlag(in, parsed.EnableCurrentDrag)) {
        return false;
    }
    std::uint32_t pontoonCount = 0u;
    if (!(in >> pontoonCount) || pontoonCount == 0u || pontoonCount > 32u) {
        return false;
    }
    parsed.Pontoons.resize(pontoonCount);
    for (std::uint32_t i = 0u; i < pontoonCount; ++i) {
        auto& p = parsed.Pontoons[i];
        if (!(in >> p.LocalOffset[0] >> p.LocalOffset[1] >> p.LocalOffset[2] >>
              p.Radius >> p.BuoyancyScale >> p.DragScale)) {
            return false;
        }
    }
    if (!ConsumeEof(in) || !parsed.Valid()) {
        return false;
    }
    parsed.SceneId = SceneId;
    parsed.EntityId = EntityId;
    parsed.Running = Running;
    parsed.ContentRevision = ContentRevision + 1ull;
    *this = std::move(parsed);
    return true;
}

std::string NativeBuoyancyComponent::Write() const {
    if (!Valid()) return {};
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(9)
        << "water-native-v1 buoyancy "
        << TargetWaterEntityUUID << ' '
        << FluidDensity << ' '
        << BuoyancyMultiplier << ' '
        << LinearDragCoefficient << ' '
        << AngularDragCoefficient << ' '
        << KeelAlignmentStrength << ' '
        << MaxSubmersionForce << ' '
        << SplashSpeedThreshold << ' '
        << (EmitWakes ? 1u : 0u) << ' '
        << (EnableCurrentDrag ? 1u : 0u) << ' '
        << static_cast<std::uint32_t>(Pontoons.size());
    for (const auto& p : Pontoons) {
        out << ' ' << p.LocalOffset[0] << ' ' << p.LocalOffset[1] << ' ' << p.LocalOffset[2]
            << ' ' << p.Radius << ' ' << p.BuoyancyScale << ' ' << p.DragScale;
    }
    return out.str();
}

void NativeBuoyancyComponent::RemapEntities(const Kite::SDK::EntityRemap* remaps,
                                            std::uint32_t count) noexcept {
    TargetWaterEntityUUID = RemapSingleUuid(TargetWaterEntityUUID, remaps, count);
}

bool NativeWakeEmitterComponent::Valid() const noexcept {
    return IsFinite3(LocalOffset) &&
           std::abs(LocalOffset[0]) <= 500.0f &&
           std::abs(LocalOffset[1]) <= 500.0f &&
           std::abs(LocalOffset[2]) <= 500.0f &&
           InRange(RadiusMeters, 0.05f, 50.0f) &&
           InRange(ImpulseStrength, -25.0f, 25.0f) &&
           InRange(KelvinWakeFactor, 0.0f, 10.0f) &&
           InRange(TurbidityDeposit, 0.0f, 10.0f) &&
           InRange(MinSpeedMetersPerSec, 0.0f, 100.0f) &&
           InRange(EmissionIntervalSeconds, 0.0f, 10.0f);
}

bool NativeWakeEmitterComponent::Read(const std::string& text) {
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    std::string magic, kind;
    if (!(in >> magic >> kind) || magic != "water-native-v1" || kind != "wake") {
        return false;
    }
    NativeWakeEmitterComponent parsed{};
    if (!(in >> parsed.TargetWaterEntityUUID >>
          parsed.LocalOffset[0] >> parsed.LocalOffset[1] >> parsed.LocalOffset[2] >>
          parsed.RadiusMeters >> parsed.ImpulseStrength >> parsed.KelvinWakeFactor >>
          parsed.TurbidityDeposit >> parsed.MinSpeedMetersPerSec >> parsed.EmissionIntervalSeconds) ||
        !ReadBoolFlag(in, parsed.EmitContinuously) ||
        !ReadBoolFlag(in, parsed.EmitOnWaterEntry) ||
        !ConsumeEof(in) ||
        !parsed.Valid()) {
        return false;
    }
    parsed.SceneId = SceneId;
    parsed.EntityId = EntityId;
    parsed.Running = Running;
    parsed.ContentRevision = ContentRevision + 1ull;
    *this = std::move(parsed);
    return true;
}

std::string NativeWakeEmitterComponent::Write() const {
    if (!Valid()) return {};
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(9)
        << "water-native-v1 wake "
        << TargetWaterEntityUUID << ' '
        << LocalOffset[0] << ' ' << LocalOffset[1] << ' ' << LocalOffset[2] << ' '
        << RadiusMeters << ' '
        << ImpulseStrength << ' '
        << KelvinWakeFactor << ' '
        << TurbidityDeposit << ' '
        << MinSpeedMetersPerSec << ' '
        << EmissionIntervalSeconds << ' '
        << (EmitContinuously ? 1u : 0u) << ' '
        << (EmitOnWaterEntry ? 1u : 0u);
    return out.str();
}

void NativeWakeEmitterComponent::RemapEntities(const Kite::SDK::EntityRemap* remaps,
                                               std::uint32_t count) noexcept {
    TargetWaterEntityUUID = RemapSingleUuid(TargetWaterEntityUUID, remaps, count);
}

} // namespace KiteWater
