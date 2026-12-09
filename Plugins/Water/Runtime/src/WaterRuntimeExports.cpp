#include <KiteWater/WaterEditorCAPI.hpp>
#include <KiteWater/NativeWater.hpp>
#include <KiteWater/WaterInternal.hpp>

#include <algorithm>
#include <cstring>
#include <string>

namespace {

void CopyOpticsOut(const KiteWater::WaterOpticalSettings& src, KiteWater::WaterOpticsPOD& dst) noexcept {
    dst.AbsorptionRGB[0] = src.AbsorptionRGB[0];
    dst.AbsorptionRGB[1] = src.AbsorptionRGB[1];
    dst.AbsorptionRGB[2] = src.AbsorptionRGB[2];
    dst.ScatterRGB[0] = src.ScatterRGB[0];
    dst.ScatterRGB[1] = src.ScatterRGB[1];
    dst.ScatterRGB[2] = src.ScatterRGB[2];
    dst.Turbidity = src.Turbidity;
    dst.SubsurfaceStrength = src.SubsurfaceStrength;
    dst.IndexOfRefraction = src.IndexOfRefraction;
    dst.RefractionDistortion = src.RefractionDistortion;
    dst.NormalStrength = src.NormalStrength;
    dst.Roughness = src.Roughness;
    dst.FoamDepthFadeMeters = src.FoamDepthFadeMeters;
    dst.FoamCrestThreshold = src.FoamCrestThreshold;
    dst.CausticsIntensity = src.CausticsIntensity;
    dst.ShorelineWetnessHeight = src.ShorelineWetnessHeight;
}

void CopyOpticsIn(const KiteWater::WaterOpticsPOD& src, KiteWater::WaterOpticalSettings& dst) noexcept {
    dst.AbsorptionRGB = {src.AbsorptionRGB[0], src.AbsorptionRGB[1], src.AbsorptionRGB[2]};
    dst.ScatterRGB = {src.ScatterRGB[0], src.ScatterRGB[1], src.ScatterRGB[2]};
    dst.Turbidity = std::clamp(src.Turbidity, 0.0f, 5.0f);
    dst.SubsurfaceStrength = std::clamp(src.SubsurfaceStrength, 0.0f, 3.0f);
    dst.IndexOfRefraction = std::clamp(src.IndexOfRefraction, 1.0f, 2.5f);
    dst.RefractionDistortion = std::clamp(src.RefractionDistortion, 0.0f, 2.0f);
    dst.NormalStrength = std::clamp(src.NormalStrength, 0.0f, 3.0f);
    dst.Roughness = std::clamp(src.Roughness, 0.005f, 1.0f);
    dst.FoamDepthFadeMeters = std::clamp(src.FoamDepthFadeMeters, 0.01f, 25.0f);
    dst.FoamCrestThreshold = std::clamp(src.FoamCrestThreshold, 0.0f, 2.0f);
    dst.CausticsIntensity = std::clamp(src.CausticsIntensity, 0.0f, 4.0f);
    dst.ShorelineWetnessHeight = std::clamp(src.ShorelineWetnessHeight, 0.0f, 5.0f);
}

void CopyBoundedString(const std::string& src, char* dst, std::size_t cap) noexcept {
    if (!dst || cap == 0u) return;
    const std::size_t n = (std::min)(src.size(), cap - 1u);
    if (n > 0u) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

std::string ReadBoundedString(const char* src, std::size_t cap) {
    if (!src || cap == 0u) return {};
    const std::size_t n = strnlen(src, cap);
    return std::string(src, n);
}

KiteWater::WaterOpticalSettings BuildOpticalPreset(std::uint32_t presetIdx) noexcept {
    KiteWater::WaterOpticalSettings o{};
    switch (presetIdx) {
        case KiteWater::kWaterPresetCalmLake:
            o.AbsorptionRGB = {0.28f, 0.08f, 0.05f};
            o.ScatterRGB = {0.02f, 0.16f, 0.19f};
            o.Turbidity = 0.10f;
            o.SubsurfaceStrength = 0.50f;
            o.NormalStrength = 0.75f;
            o.Roughness = 0.025f;
            o.FoamDepthFadeMeters = 0.85f;
            o.FoamCrestThreshold = 0.65f;
            o.CausticsIntensity = 1.15f;
            o.ShorelineWetnessHeight = 0.35f;
            break;
        case KiteWater::kWaterPresetOpenOcean:
            o.AbsorptionRGB = {0.42f, 0.09f, 0.04f};
            o.ScatterRGB = {0.015f, 0.13f, 0.19f};
            o.Turbidity = 0.14f;
            o.SubsurfaceStrength = 0.78f;
            o.NormalStrength = 1.10f;
            o.Roughness = 0.04f;
            o.FoamDepthFadeMeters = 1.40f;
            o.FoamCrestThreshold = 0.52f;
            o.CausticsIntensity = 1.00f;
            o.ShorelineWetnessHeight = 0.65f;
            break;
        case KiteWater::kWaterPresetRapidRiver:
            o.AbsorptionRGB = {0.30f, 0.11f, 0.07f};
            o.ScatterRGB = {0.04f, 0.19f, 0.21f};
            o.Turbidity = 0.32f;
            o.SubsurfaceStrength = 0.82f;
            o.NormalStrength = 1.25f;
            o.Roughness = 0.06f;
            o.FoamDepthFadeMeters = 1.10f;
            o.FoamCrestThreshold = 0.42f;
            o.CausticsIntensity = 0.90f;
            o.ShorelineWetnessHeight = 0.55f;
            break;
        case KiteWater::kWaterPresetSwamp:
        default:
            o.AbsorptionRGB = {0.55f, 0.42f, 0.18f};
            o.ScatterRGB = {0.08f, 0.12f, 0.04f};
            o.Turbidity = 0.78f;
            o.SubsurfaceStrength = 0.25f;
            o.NormalStrength = 0.60f;
            o.Roughness = 0.075f;
            o.FoamDepthFadeMeters = 0.45f;
            o.FoamCrestThreshold = 0.85f;
            o.CausticsIntensity = 0.20f;
            o.ShorelineWetnessHeight = 0.40f;
            break;
    }
    return o;
}

} // namespace

void kite_water_notify_modified(std::uint32_t kind, void* comp) noexcept {
    if (!comp) return;
    std::uint64_t sceneId = 0ull;
    switch (kind) {
        case KiteWater::kWaterCompOcean: {
            auto* c = static_cast<KiteWater::NativeOceanWater*>(comp);
            c->GeometryDirty = true;
            ++c->ContentRevision;
            sceneId = c->SceneId;
            break;
        }
        case KiteWater::kWaterCompLake: {
            auto* c = static_cast<KiteWater::NativeLakeWater*>(comp);
            c->GeometryDirty = true;
            ++c->ContentRevision;
            sceneId = c->SceneId;
            break;
        }
        case KiteWater::kWaterCompVolume: {
            auto* c = static_cast<KiteWater::NativeWaterVolume*>(comp);
            ++c->ContentRevision;
            sceneId = c->SceneId;
            break;
        }
        case KiteWater::kWaterCompBuoyancy: {
            auto* c = static_cast<KiteWater::NativeBuoyancyComponent*>(comp);
            ++c->ContentRevision;
            sceneId = c->SceneId;
            break;
        }
        case KiteWater::kWaterCompWakeEmitter: {
            auto* c = static_cast<KiteWater::NativeWakeEmitterComponent*>(comp);
            ++c->ContentRevision;
            sceneId = c->SceneId;
            break;
        }
        default:
            return;
    }
    if (sceneId != 0ull) {
        KiteWater::SyncOceanAndLakeBodiesToRenderer(sceneId);
    }
}

std::uint32_t kite_water_serialize_snapshot(std::uint32_t kind, const void* comp, char* outBuf, std::uint32_t cap) noexcept {
    if (!comp) return 0u;
    std::string text;
    switch (kind) {
        case KiteWater::kWaterCompOcean:       text = static_cast<const KiteWater::NativeOceanWater*>(comp)->Write(); break;
        case KiteWater::kWaterCompLake:        text = static_cast<const KiteWater::NativeLakeWater*>(comp)->Write(); break;
        case KiteWater::kWaterCompVolume:      text = static_cast<const KiteWater::NativeWaterVolume*>(comp)->Write(); break;
        case KiteWater::kWaterCompBuoyancy:    text = static_cast<const KiteWater::NativeBuoyancyComponent*>(comp)->Write(); break;
        case KiteWater::kWaterCompWakeEmitter: text = static_cast<const KiteWater::NativeWakeEmitterComponent*>(comp)->Write(); break;
        default: return 0u;
    }
    if (outBuf && cap > 0u) {
        const std::uint32_t n = static_cast<std::uint32_t>((std::min<std::size_t>)(text.size(), cap - 1u));
        if (n > 0u) std::memcpy(outBuf, text.data(), n);
        outBuf[n] = '\0';
    }
    return static_cast<std::uint32_t>(text.size());
}

bool kite_water_apply_snapshot(std::uint32_t kind, void* comp, const char* data, std::uint32_t len) noexcept {
    if (!comp || !data || len == 0u) return false;
    const std::string text(data, len);
    bool ok = false;
    switch (kind) {
        case KiteWater::kWaterCompOcean:       ok = static_cast<KiteWater::NativeOceanWater*>(comp)->Read(text); break;
        case KiteWater::kWaterCompLake:        ok = static_cast<KiteWater::NativeLakeWater*>(comp)->Read(text); break;
        case KiteWater::kWaterCompVolume:      ok = static_cast<KiteWater::NativeWaterVolume*>(comp)->Read(text); break;
        case KiteWater::kWaterCompBuoyancy:    ok = static_cast<KiteWater::NativeBuoyancyComponent*>(comp)->Read(text); break;
        case KiteWater::kWaterCompWakeEmitter: ok = static_cast<KiteWater::NativeWakeEmitterComponent*>(comp)->Read(text); break;
        default: return false;
    }
    if (ok) kite_water_notify_modified(kind, comp);
    return ok;
}

bool kite_water_apply_preset(std::uint32_t kind, void* comp, std::uint32_t presetIdx) noexcept {
    if (!comp) return false;
    const auto optics = BuildOpticalPreset(presetIdx);
    if (kind == KiteWater::kWaterCompOcean) {
        auto* o = static_cast<KiteWater::NativeOceanWater*>(comp);
        o->Optics = optics;
        if (presetIdx == KiteWater::kWaterPresetCalmLake) {
            o->SwellAmplitude = 0.18f; o->SwellWavelength = 9.0f; o->Choppiness = 0.25f;
        } else if (presetIdx == KiteWater::kWaterPresetOpenOcean) {
            o->SwellAmplitude = 0.95f; o->SwellWavelength = 44.0f; o->Choppiness = 0.72f;
        } else if (presetIdx == KiteWater::kWaterPresetRapidRiver) {
            o->SwellAmplitude = 0.28f; o->SwellWavelength = 6.5f; o->Choppiness = 0.55f;
        } else {
            o->SwellAmplitude = 0.06f; o->SwellWavelength = 4.0f; o->Choppiness = 0.15f;
        }
        kite_water_notify_modified(kind, comp);
        return true;
    }
    if (kind == KiteWater::kWaterCompLake) {
        auto* l = static_cast<KiteWater::NativeLakeWater*>(comp);
        l->Optics = optics;
        if (presetIdx == KiteWater::kWaterPresetCalmLake) {
            l->WaveAmplitude = 0.15f; l->WaveWavelength = 8.0f;
        } else if (presetIdx == KiteWater::kWaterPresetOpenOcean) {
            l->WaveAmplitude = 0.45f; l->WaveWavelength = 16.0f;
        } else if (presetIdx == KiteWater::kWaterPresetRapidRiver) {
            l->WaveAmplitude = 0.25f; l->WaveWavelength = 6.0f;
        } else {
            l->WaveAmplitude = 0.05f; l->WaveWavelength = 4.0f;
        }
        kite_water_notify_modified(kind, comp);
        return true;
    }
    return false;
}

bool kite_water_ocean_get(const void* comp, KiteWater::WaterOceanParamsPOD* outParams) noexcept {
    if (!comp || !outParams) return false;
    const auto* c = static_cast<const KiteWater::NativeOceanWater*>(comp);
    *outParams = {};
    outParams->SeaLevelY = c->SeaLevelY;
    outParams->SwellAmplitude = c->SwellAmplitude;
    outParams->SwellWavelength = c->SwellWavelength;
    outParams->SwellSteepness = c->SwellSteepness;
    outParams->Choppiness = c->Choppiness;
    outParams->WindCoupling = c->WindCoupling;
    outParams->WindDirectionDeg = c->WindDirectionDeg;
    outParams->WaveOctaves = c->WaveOctaves;
    outParams->ClipmapRadiusMeters = c->ClipmapRadiusMeters;
    outParams->ClipmapBaseCellMeters = c->ClipmapBaseCellMeters;
    outParams->ClipmapRingCount = c->ClipmapRingCount;
    outParams->Visible = c->Visible ? 1u : 0u;
    outParams->InfiniteHorizon = c->InfiniteHorizon ? 1u : 0u;
    outParams->EnableFFT = c->EnableFFT ? 1u : 0u;
    outParams->EnableReflections = c->EnableReflections ? 1u : 0u;
    outParams->EnableCaustics = c->EnableCaustics ? 1u : 0u;
    CopyOpticsOut(c->Optics, outParams->Optics);
    CopyBoundedString(c->MaterialPath, outParams->MaterialPath, sizeof(outParams->MaterialPath));
    return true;
}

bool kite_water_ocean_set(void* comp, const KiteWater::WaterOceanParamsPOD* params) noexcept {
    if (!comp || !params) return false;
    auto* c = static_cast<KiteWater::NativeOceanWater*>(comp);
    c->SeaLevelY = params->SeaLevelY;
    c->SwellAmplitude = std::clamp(params->SwellAmplitude, 0.0f, 15.0f);
    c->SwellWavelength = std::clamp(params->SwellWavelength, 0.5f, 300.0f);
    c->SwellSteepness = std::clamp(params->SwellSteepness, 0.0f, 1.0f);
    c->Choppiness = std::clamp(params->Choppiness, 0.0f, 2.0f);
    c->WindCoupling = std::clamp(params->WindCoupling, 0.0f, 3.0f);
    c->WindDirectionDeg = params->WindDirectionDeg;
    c->WaveOctaves = std::clamp(params->WaveOctaves, 1u, 8u);
    c->ClipmapRadiusMeters = std::clamp(params->ClipmapRadiusMeters, 32.0f, 100000.0f);
    c->ClipmapBaseCellMeters = std::clamp(params->ClipmapBaseCellMeters, 0.05f, 4.0f);
    c->ClipmapRingCount = std::clamp(params->ClipmapRingCount, 1u, 14u);
    c->Visible = params->Visible != 0u;
    c->InfiniteHorizon = params->InfiniteHorizon != 0u;
    c->EnableFFT = params->EnableFFT != 0u;
    c->EnableReflections = params->EnableReflections != 0u;
    c->EnableCaustics = params->EnableCaustics != 0u;
    CopyOpticsIn(params->Optics, c->Optics);
    c->MaterialPath = ReadBoundedString(params->MaterialPath, sizeof(params->MaterialPath));
    kite_water_notify_modified(KiteWater::kWaterCompOcean, comp);
    return true;
}

bool kite_water_lake_get(const void* comp, KiteWater::WaterLakeParamsPOD* outParams) noexcept {
    if (!comp || !outParams) return false;
    const auto* c = static_cast<const KiteWater::NativeLakeWater*>(comp);
    *outParams = {};
    outParams->ElevationY = c->ElevationY;
    outParams->DepthMeters = c->DepthMeters;
    outParams->WaveAmplitude = c->WaveAmplitude;
    outParams->WaveWavelength = c->WaveWavelength;
    outParams->WaveSteepness = c->WaveSteepness;
    outParams->ShorelineWidth = c->ShorelineWidth;
    outParams->BasinCarveDepth = c->BasinCarveDepth;
    outParams->BasinCarveBlendWidth = c->BasinCarveBlendWidth;
    outParams->CarveTerrainBasin = c->CarveTerrainBasin ? 1u : 0u;
    outParams->ExportNavWater = c->ExportNavWater ? 1u : 0u;
    outParams->EnableReflections = c->EnableReflections ? 1u : 0u;
    outParams->EnableCaustics = c->EnableCaustics ? 1u : 0u;
    outParams->Visible = c->Visible ? 1u : 0u;
    CopyOpticsOut(c->Optics, outParams->Optics);
    CopyBoundedString(c->MaterialPath, outParams->MaterialPath, sizeof(outParams->MaterialPath));
    return true;
}

bool kite_water_lake_set(void* comp, const KiteWater::WaterLakeParamsPOD* params) noexcept {
    if (!comp || !params) return false;
    auto* c = static_cast<KiteWater::NativeLakeWater*>(comp);
    c->ElevationY = params->ElevationY;
    c->DepthMeters = std::clamp(params->DepthMeters, 0.1f, 500.0f);
    c->WaveAmplitude = std::clamp(params->WaveAmplitude, 0.0f, 5.0f);
    c->WaveWavelength = std::clamp(params->WaveWavelength, 0.5f, 120.0f);
    c->WaveSteepness = std::clamp(params->WaveSteepness, 0.0f, 1.0f);
    c->ShorelineWidth = std::clamp(params->ShorelineWidth, 0.05f, 50.0f);
    c->BasinCarveDepth = std::clamp(params->BasinCarveDepth, 0.1f, 500.0f);
    c->BasinCarveBlendWidth = std::clamp(params->BasinCarveBlendWidth, 0.25f, 100.0f);
    c->CarveTerrainBasin = params->CarveTerrainBasin != 0u;
    c->ExportNavWater = params->ExportNavWater != 0u;
    c->EnableReflections = params->EnableReflections != 0u;
    c->EnableCaustics = params->EnableCaustics != 0u;
    c->Visible = params->Visible != 0u;
    CopyOpticsIn(params->Optics, c->Optics);
    c->MaterialPath = ReadBoundedString(params->MaterialPath, sizeof(params->MaterialPath));
    kite_water_notify_modified(KiteWater::kWaterCompLake, comp);
    return true;
}

std::uint32_t kite_water_lake_get_point_count(const void* comp) noexcept {
    return comp ? static_cast<std::uint32_t>(static_cast<const KiteWater::NativeLakeWater*>(comp)->BoundaryPoints.size()) : 0u;
}

bool kite_water_lake_get_point(const void* comp, std::uint32_t idx, float* outXZ2, float* outShoreWidth) noexcept {
    const auto* c = static_cast<const KiteWater::NativeLakeWater*>(comp);
    if (!c || idx >= c->BoundaryPoints.size()) return false;
    const auto& pt = c->BoundaryPoints[idx];
    if (outXZ2) { outXZ2[0] = pt.LocalX; outXZ2[1] = pt.LocalZ; }
    if (outShoreWidth) *outShoreWidth = pt.ShoreSlopeWidth;
    return true;
}

bool kite_water_lake_set_point(void* comp, std::uint32_t idx, const float* xz2, float shoreWidth) noexcept {
    auto* c = static_cast<KiteWater::NativeLakeWater*>(comp);
    if (!c || !xz2 || idx >= c->BoundaryPoints.size()) return false;
    c->BoundaryPoints[idx].LocalX = xz2[0];
    c->BoundaryPoints[idx].LocalZ = xz2[1];
    c->BoundaryPoints[idx].ShoreSlopeWidth = std::clamp(shoreWidth, 0.1f, 50.0f);
    kite_water_notify_modified(KiteWater::kWaterCompLake, comp);
    return true;
}

bool kite_water_lake_add_point(void* comp, float localX, float localZ, float shoreWidth) noexcept {
    auto* c = static_cast<KiteWater::NativeLakeWater*>(comp);
    if (!c) return false;
    c->BoundaryPoints.push_back({localX, localZ, std::clamp(shoreWidth, 0.1f, 50.0f)});
    kite_water_notify_modified(KiteWater::kWaterCompLake, comp);
    return true;
}

bool kite_water_lake_remove_point(void* comp, std::uint32_t idx) noexcept {
    auto* c = static_cast<KiteWater::NativeLakeWater*>(comp);
    if (!c || idx >= c->BoundaryPoints.size() || c->BoundaryPoints.size() <= 3u) return false;
    c->BoundaryPoints.erase(c->BoundaryPoints.begin() + idx);
    kite_water_notify_modified(KiteWater::kWaterCompLake, comp);
    return true;
}

bool kite_water_volume_get(const void* comp, KiteWater::WaterVolumeParamsPOD* outParams) noexcept {
    if (!comp || !outParams) return false;
    const auto* c = static_cast<const KiteWater::NativeWaterVolume*>(comp);
    *outParams = {};
    for (int i = 0; i < 3; ++i) {
        outParams->HalfExtents[i] = c->HalfExtents[i];
        outParams->FlowVelocity[i] = c->FlowVelocity[i];
    }
    outParams->FluidDensity = c->FluidDensity;
    outParams->LinearDrag = c->LinearDrag;
    outParams->AngularDrag = c->AngularDrag;
    outParams->TurbidityOverride = c->TurbidityOverride;
    outParams->Priority = c->Priority;
    outParams->AffectsBuoyancy = c->AffectsBuoyancy ? 1u : 0u;
    outParams->AffectsCameraUnderwater = c->AffectsCameraUnderwater ? 1u : 0u;
    outParams->EnableCurrentForce = c->EnableCurrentForce ? 1u : 0u;
    outParams->Active = c->Active ? 1u : 0u;
    CopyBoundedString(c->UnderwaterReverbPreset, outParams->UnderwaterReverbPreset, sizeof(outParams->UnderwaterReverbPreset));
    return true;
}

bool kite_water_volume_set(void* comp, const KiteWater::WaterVolumeParamsPOD* params) noexcept {
    if (!comp || !params) return false;
    auto* c = static_cast<KiteWater::NativeWaterVolume*>(comp);
    for (int i = 0; i < 3; ++i) {
        c->HalfExtents[i] = std::clamp(params->HalfExtents[i], 0.1f, 5000.0f);
        c->FlowVelocity[i] = params->FlowVelocity[i];
    }
    c->FluidDensity = std::clamp(params->FluidDensity, 100.0f, 5000.0f);
    c->LinearDrag = std::clamp(params->LinearDrag, 0.0f, 50.0f);
    c->AngularDrag = std::clamp(params->AngularDrag, 0.0f, 50.0f);
    c->TurbidityOverride = params->TurbidityOverride;
    c->Priority = params->Priority;
    c->AffectsBuoyancy = params->AffectsBuoyancy != 0u;
    c->AffectsCameraUnderwater = params->AffectsCameraUnderwater != 0u;
    c->EnableCurrentForce = params->EnableCurrentForce != 0u;
    c->Active = params->Active != 0u;
    c->UnderwaterReverbPreset = ReadBoundedString(params->UnderwaterReverbPreset, sizeof(params->UnderwaterReverbPreset));
    kite_water_notify_modified(KiteWater::kWaterCompVolume, comp);
    return true;
}

bool kite_water_buoyancy_get(const void* comp, KiteWater::WaterBuoyancyParamsPOD* outParams) noexcept {
    if (!comp || !outParams) return false;
    const auto* c = static_cast<const KiteWater::NativeBuoyancyComponent*>(comp);
    *outParams = {};
    outParams->TargetWaterEntityUUID = c->TargetWaterEntityUUID;
    outParams->FluidDensity = c->FluidDensity;
    outParams->BuoyancyMultiplier = c->BuoyancyMultiplier;
    outParams->LinearDragCoefficient = c->LinearDragCoefficient;
    outParams->AngularDragCoefficient = c->AngularDragCoefficient;
    outParams->KeelAlignmentStrength = c->KeelAlignmentStrength;
    outParams->MaxSubmersionForce = c->MaxSubmersionForce;
    outParams->SplashSpeedThreshold = c->SplashSpeedThreshold;
    outParams->EmitWakes = c->EmitWakes ? 1u : 0u;
    outParams->EnableCurrentDrag = c->EnableCurrentDrag ? 1u : 0u;
    outParams->WasSubmerged = c->WasSubmerged ? 1u : 0u;
    outParams->LastSubmergedFraction = c->LastSubmergedFraction;
    outParams->LastSubmergedPontoonCount = c->LastSubmergedPontoonCount;
    outParams->LastWaterHeight = c->LastWaterHeight;
    return true;
}

bool kite_water_buoyancy_set(void* comp, const KiteWater::WaterBuoyancyParamsPOD* params) noexcept {
    if (!comp || !params) return false;
    auto* c = static_cast<KiteWater::NativeBuoyancyComponent*>(comp);
    c->TargetWaterEntityUUID = params->TargetWaterEntityUUID;
    c->FluidDensity = std::clamp(params->FluidDensity, 100.0f, 5000.0f);
    c->BuoyancyMultiplier = std::clamp(params->BuoyancyMultiplier, 0.0f, 10.0f);
    c->LinearDragCoefficient = std::clamp(params->LinearDragCoefficient, 0.0f, 50.0f);
    c->AngularDragCoefficient = std::clamp(params->AngularDragCoefficient, 0.0f, 50.0f);
    c->KeelAlignmentStrength = std::clamp(params->KeelAlignmentStrength, 0.0f, 20.0f);
    c->MaxSubmersionForce = std::clamp(params->MaxSubmersionForce, 1.0f, 10000000.0f);
    c->SplashSpeedThreshold = std::clamp(params->SplashSpeedThreshold, 0.0f, 50.0f);
    c->EmitWakes = params->EmitWakes != 0u;
    c->EnableCurrentDrag = params->EnableCurrentDrag != 0u;
    kite_water_notify_modified(KiteWater::kWaterCompBuoyancy, comp);
    return true;
}

std::uint32_t kite_water_buoyancy_get_pontoon_count(const void* comp) noexcept {
    return comp ? static_cast<std::uint32_t>(static_cast<const KiteWater::NativeBuoyancyComponent*>(comp)->Pontoons.size()) : 0u;
}

bool kite_water_buoyancy_get_pontoon(const void* comp, std::uint32_t idx, float* outOffset3, float* outRadius, float* outBuoyScale, float* outDragScale) noexcept {
    const auto* c = static_cast<const KiteWater::NativeBuoyancyComponent*>(comp);
    if (!c || idx >= c->Pontoons.size()) return false;
    const auto& p = c->Pontoons[idx];
    if (outOffset3) { outOffset3[0] = p.LocalOffset[0]; outOffset3[1] = p.LocalOffset[1]; outOffset3[2] = p.LocalOffset[2]; }
    if (outRadius) *outRadius = p.Radius;
    if (outBuoyScale) *outBuoyScale = p.BuoyancyScale;
    if (outDragScale) *outDragScale = p.DragScale;
    return true;
}

bool kite_water_buoyancy_set_pontoon(void* comp, std::uint32_t idx, const float* offset3, float radius, float buoyScale, float dragScale) noexcept {
    auto* c = static_cast<KiteWater::NativeBuoyancyComponent*>(comp);
    if (!c || !offset3 || idx >= c->Pontoons.size()) return false;
    c->Pontoons[idx].LocalOffset = {offset3[0], offset3[1], offset3[2]};
    c->Pontoons[idx].Radius = std::clamp(radius, 0.05f, 10.0f);
    c->Pontoons[idx].BuoyancyScale = std::clamp(buoyScale, 0.0f, 10.0f);
    c->Pontoons[idx].DragScale = std::clamp(dragScale, 0.0f, 10.0f);
    kite_water_notify_modified(KiteWater::kWaterCompBuoyancy, comp);
    return true;
}

bool kite_water_buoyancy_add_pontoon(void* comp, const float* offset3, float radius) noexcept {
    auto* c = static_cast<KiteWater::NativeBuoyancyComponent*>(comp);
    if (!c || !offset3) return false;
    c->Pontoons.push_back({{offset3[0], offset3[1], offset3[2]}, std::clamp(radius, 0.05f, 10.0f), 1.0f, 1.0f});
    kite_water_notify_modified(KiteWater::kWaterCompBuoyancy, comp);
    return true;
}

bool kite_water_buoyancy_remove_pontoon(void* comp, std::uint32_t idx) noexcept {
    auto* c = static_cast<KiteWater::NativeBuoyancyComponent*>(comp);
    if (!c || idx >= c->Pontoons.size() || c->Pontoons.size() <= 1u) return false;
    c->Pontoons.erase(c->Pontoons.begin() + idx);
    kite_water_notify_modified(KiteWater::kWaterCompBuoyancy, comp);
    return true;
}

bool kite_water_wake_get(const void* comp, KiteWater::WaterWakeParamsPOD* outParams) noexcept {
    if (!comp || !outParams) return false;
    const auto* c = static_cast<const KiteWater::NativeWakeEmitterComponent*>(comp);
    *outParams = {};
    outParams->TargetWaterEntityUUID = c->TargetWaterEntityUUID;
    for (int i = 0; i < 3; ++i) outParams->LocalOffset[i] = c->LocalOffset[i];
    outParams->RadiusMeters = c->RadiusMeters;
    outParams->ImpulseStrength = c->ImpulseStrength;
    outParams->KelvinWakeFactor = c->KelvinWakeFactor;
    outParams->TurbidityDeposit = c->TurbidityDeposit;
    outParams->MinSpeedMetersPerSec = c->MinSpeedMetersPerSec;
    outParams->EmissionIntervalSeconds = c->EmissionIntervalSeconds;
    outParams->EmitContinuously = c->EmitContinuously ? 1u : 0u;
    outParams->EmitOnWaterEntry = c->EmitOnWaterEntry ? 1u : 0u;
    outParams->WasSubmerged = c->WasSubmerged ? 1u : 0u;
    return true;
}

bool kite_water_wake_set(void* comp, const KiteWater::WaterWakeParamsPOD* params) noexcept {
    if (!comp || !params) return false;
    auto* c = static_cast<KiteWater::NativeWakeEmitterComponent*>(comp);
    c->TargetWaterEntityUUID = params->TargetWaterEntityUUID;
    for (int i = 0; i < 3; ++i) c->LocalOffset[i] = params->LocalOffset[i];
    c->RadiusMeters = std::clamp(params->RadiusMeters, 0.05f, 25.0f);
    c->ImpulseStrength = std::clamp(params->ImpulseStrength, 0.0f, 25.0f);
    c->KelvinWakeFactor = std::clamp(params->KelvinWakeFactor, 0.0f, 5.0f);
    c->TurbidityDeposit = std::clamp(params->TurbidityDeposit, 0.0f, 5.0f);
    c->MinSpeedMetersPerSec = std::clamp(params->MinSpeedMetersPerSec, 0.0f, 50.0f);
    c->EmissionIntervalSeconds = std::clamp(params->EmissionIntervalSeconds, 0.004f, 2.0f);
    c->EmitContinuously = params->EmitContinuously != 0u;
    c->EmitOnWaterEntry = params->EmitOnWaterEntry != 0u;
    kite_water_notify_modified(KiteWater::kWaterCompWakeEmitter, comp);
    return true;
}

bool kite_water_emit_wake_pulse(std::uint64_t sceneId, double worldX, double worldY, double worldZ, float radiusMeters, float strength) noexcept {
    const auto& host = KiteWater::GetWaterHostContext();
    if (!host.ProcGeo || !host.ProcGeo->SetWaterWakeStamps || host.OwnerId == 0ull || sceneId == 0ull) {
        return false;
    }
    Kite::SDK::WaterWakeStampPOD stamp{};
    stamp.StructSize = sizeof(stamp);
    stamp.Version = Kite::SDK::Version;
    stamp.WorldPositionD[0] = worldX;
    stamp.WorldPositionD[1] = worldY;
    stamp.WorldPositionD[2] = worldZ;
    stamp.RadiusMeters = std::clamp(radiusMeters, 0.25f, 15.0f);
    stamp.Strength = std::clamp(strength, 0.05f, 10.0f);
    stamp.TurbidityDeposit = 0.25f;
    stamp.Flags = 1u;
    return host.ProcGeo->SetWaterWakeStamps(host.ProcGeo->User, host.OwnerId, sceneId, &stamp, 1u) == Kite::SDK::ProceduralGeometryStatus::Ok;
}
