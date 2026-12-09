#include "WaterEditorInternal.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

namespace KiteWater::Editor {
namespace {

bool DrawOpticsControls(std::uint32_t kind, void* value, WaterOpticsPOD& opt) {
    bool changed = false;
    if (PanelSvc && PanelSvc->SectionHeader &&
        PanelSvc->SectionHeader(PanelSvc->User, EditorOwner, "Water Presets", true)) {
        static const char* const kPresetLabels[] = {"Calm Lake", "Open Ocean", "Rapid River", "Swamp"};
        for (std::uint32_t i = 0u; i < 4u; ++i) {
            if (i > 0u && PanelSvc->SameLine) PanelSvc->SameLine(PanelSvc->User, EditorOwner, 4.0f);
            if (EditorSvc->Button && EditorSvc->Button(EditorSvc->User, kPresetLabels[i])) {
                if (kite_water_apply_preset(kind, value, i)) {
                    changed = true;
                }
            }
        }
        if (PanelSvc->Spacing) PanelSvc->Spacing(PanelSvc->User, EditorOwner);
    }

    if (!PanelSvc || !PanelSvc->SectionHeader ||
        PanelSvc->SectionHeader(PanelSvc->User, EditorOwner, "Physical Optics & Shading", false)) {
        float abs4[4]{opt.AbsorptionRGB[0], opt.AbsorptionRGB[1], opt.AbsorptionRGB[2], 1.0f};
        if (PanelSvc && PanelSvc->ColorEdit4 &&
            PanelSvc->ColorEdit4(PanelSvc->User, EditorOwner, "Absorption RGB", abs4)) {
            opt.AbsorptionRGB[0] = std::max(0.0f, abs4[0]);
            opt.AbsorptionRGB[1] = std::max(0.0f, abs4[1]);
            opt.AbsorptionRGB[2] = std::max(0.0f, abs4[2]);
            changed = true;
        }
        float scat4[4]{opt.ScatterRGB[0], opt.ScatterRGB[1], opt.ScatterRGB[2], 1.0f};
        if (PanelSvc && PanelSvc->ColorEdit4 &&
            PanelSvc->ColorEdit4(PanelSvc->User, EditorOwner, "Scatter RGB", scat4)) {
            opt.ScatterRGB[0] = std::max(0.0f, scat4[0]);
            opt.ScatterRGB[1] = std::max(0.0f, scat4[1]);
            opt.ScatterRGB[2] = std::max(0.0f, scat4[2]);
            changed = true;
        }
        if (ViewportToolsSvc && ViewportToolsSvc->SliderFloat) {
            changed |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Turbidity", &opt.Turbidity, 0.0f, 1.5f);
            changed |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Subsurface Scatter", &opt.SubsurfaceStrength, 0.0f, 2.0f);
            changed |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Index Of Refraction", &opt.IndexOfRefraction, 1.0f, 1.8f);
            changed |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Refraction Distortion", &opt.RefractionDistortion, 0.0f, 1.5f);
            changed |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Normal Strength", &opt.NormalStrength, 0.0f, 2.5f);
            changed |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Roughness", &opt.Roughness, 0.005f, 0.65f);
            changed |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Foam Depth Fade (m)", &opt.FoamDepthFadeMeters, 0.05f, 6.0f);
            changed |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Foam Crest Threshold", &opt.FoamCrestThreshold, 0.1f, 1.2f);
            changed |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Caustics Intensity", &opt.CausticsIntensity, 0.0f, 3.0f);
            changed |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Shoreline Wetness (m)", &opt.ShorelineWetnessHeight, 0.0f, 2.5f);
        }
    }
    return changed;
}

bool DrawCheck(const char* label, std::uint8_t* val) {
    return (ViewportToolsSvc && ViewportToolsSvc->Checkbox)
        ? ViewportToolsSvc->Checkbox(ViewportToolsSvc->User, EditorOwner, label, val)
        : false;
}

bool DrawFloat(const char* label, float* val, float speed) {
    return (EditorSvc && EditorSvc->DragFloat) ? EditorSvc->DragFloat(EditorSvc->User, label, val, speed) : false;
}

} // namespace

void DrawOceanInspector(void*, Kite::SDK::EntityRef entity, void* value) {
    if (!EditorSvc || !value) return;
    EditorSvc->Text(EditorSvc->User, "Ocean Body (Clipmap + FFT Swell)");
    const std::string before = EnsureWaterUndoAnchor(kWaterCompOcean, entity.Scene, entity.Entity, value);

    WaterOceanParamsPOD p{};
    if (!kite_water_ocean_get(value, &p)) return;
    bool modified = false;

    float seaLevelF = static_cast<float>(p.SeaLevelY);
    if (DrawFloat("Sea Level Y (m)", &seaLevelF, 0.05f)) {
        p.SeaLevelY = static_cast<double>(seaLevelF);
        modified = true;
    }
    modified |= DrawFloat("Swell Amplitude (m)", &p.SwellAmplitude, 0.02f);
    modified |= DrawFloat("Swell Wavelength (m)", &p.SwellWavelength, 0.25f);
    if (ViewportToolsSvc && ViewportToolsSvc->SliderFloat) {
        modified |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Swell Steepness", &p.SwellSteepness, 0.0f, 1.0f);
        modified |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Choppiness", &p.Choppiness, 0.0f, 1.5f);
        modified |= ViewportToolsSvc->SliderFloat(ViewportToolsSvc->User, EditorOwner, "Wind Coupling", &p.WindCoupling, 0.0f, 2.0f);
    }
    modified |= DrawFloat("Wind Direction (deg)", &p.WindDirectionDeg, 0.5f);
    if (PanelSvc && PanelSvc->SliderInt) {
        std::int32_t oct = static_cast<std::int32_t>(p.WaveOctaves);
        if (PanelSvc->SliderInt(PanelSvc->User, EditorOwner, "Wave Octaves", &oct, 1, 8)) {
            p.WaveOctaves = static_cast<std::uint32_t>(oct);
            modified = true;
        }
    }
    modified |= DrawFloat("Clipmap Radius (m)", &p.ClipmapRadiusMeters, 10.0f);
    modified |= DrawFloat("Base Cell Size (m)", &p.ClipmapBaseCellMeters, 0.02f);

    modified |= DrawCheck("Visible", &p.Visible);
    modified |= DrawCheck("Infinite Horizon", &p.InfiniteHorizon);
    modified |= DrawCheck("Enable FFT Spectrum", &p.EnableFFT);
    modified |= DrawCheck("Enable Reflections", &p.EnableReflections);
    modified |= DrawCheck("Enable Caustics", &p.EnableCaustics);

    if (ViewportToolsSvc && ViewportToolsSvc->AssetPicker) {
        if (ViewportToolsSvc->AssetPicker(ViewportToolsSvc->User, EditorOwner, "Material Override", p.MaterialPath, sizeof(p.MaterialPath), ".kiteasset")) {
            modified = true;
        }
    }

    const bool presetOrOptics = DrawOpticsControls(kWaterCompOcean, value, p.Optics);
    if (presetOrOptics) {
        // Re-fetch in case a preset button updated native state inside WaterRuntime.
        if (EditorSvc->Button) {
            WaterOceanParamsPOD fresh{};
            if (kite_water_ocean_get(value, &fresh) && !modified) {
                p = fresh;
            }
        }
        modified = true;
    }

    if (modified && kite_water_ocean_set(value, &p)) {
        const std::string after = CaptureWaterSnapshot(kWaterCompOcean, value);
        PushWaterUndoSnapshot(kWaterCompOcean, entity.Scene, entity.Entity, "Edit Ocean Water", before, after);
    }
}

void DrawLakeInspector(void*, Kite::SDK::EntityRef entity, void* value) {
    if (!EditorSvc || !value) return;
    EditorSvc->Text(EditorSvc->User, "Lake Body (Basin Carving + NavExport)");
    const std::string before = EnsureWaterUndoAnchor(kWaterCompLake, entity.Scene, entity.Entity, value);

    WaterLakeParamsPOD p{};
    if (!kite_water_lake_get(value, &p)) return;
    bool modified = false;

    float elevF = static_cast<float>(p.ElevationY);
    if (DrawFloat("Elevation Y (m)", &elevF, 0.05f)) {
        p.ElevationY = static_cast<double>(elevF);
        modified = true;
    }
    modified |= DrawFloat("Depth (m)", &p.DepthMeters, 0.1f);
    modified |= DrawFloat("Wave Amplitude (m)", &p.WaveAmplitude, 0.01f);
    modified |= DrawFloat("Wave Wavelength (m)", &p.WaveWavelength, 0.1f);
    modified |= DrawFloat("Shoreline Width (m)", &p.ShorelineWidth, 0.05f);
    modified |= DrawCheck("Carve Terrain Basin", &p.CarveTerrainBasin);
    if (p.CarveTerrainBasin) {
        modified |= DrawFloat("Basin Carve Depth (m)", &p.BasinCarveDepth, 0.1f);
        modified |= DrawFloat("Basin Blend Width (m)", &p.BasinCarveBlendWidth, 0.1f);
    }
    modified |= DrawCheck("Export Nav Water", &p.ExportNavWater);
    modified |= DrawCheck("Enable Reflections", &p.EnableReflections);
    modified |= DrawCheck("Enable Caustics", &p.EnableCaustics);
    modified |= DrawCheck("Visible", &p.Visible);

    if (ViewportToolsSvc && ViewportToolsSvc->AssetPicker) {
        if (ViewportToolsSvc->AssetPicker(ViewportToolsSvc->User, EditorOwner, "Material Override", p.MaterialPath, sizeof(p.MaterialPath), ".kiteasset")) {
            modified = true;
        }
    }

    if (PanelSvc && PanelSvc->SetActiveMode && EditorSvc->Button &&
        EditorSvc->Button(EditorSvc->User, "Edit Lake Boundary in Viewport")) {
        PanelSvc->SetActiveMode(PanelSvc->User, EditorOwner, kWaterPanelId);
    }

    const std::uint32_t ptCount = kite_water_lake_get_point_count(value);
    char ptHeader[64]{};
    std::snprintf(ptHeader, sizeof(ptHeader), "Boundary Points (%u)", ptCount);
    if (PanelSvc && PanelSvc->SectionHeader &&
        PanelSvc->SectionHeader(PanelSvc->User, EditorOwner, ptHeader, false)) {
        for (std::uint32_t i = 0u; i < ptCount; ++i) {
            float xz[2]{};
            float sw = 2.0f;
            if (!kite_water_lake_get_point(value, i, xz, &sw)) continue;
            char lblX[48]{}, lblZ[48]{}, lblRem[48]{};
            std::snprintf(lblX, sizeof(lblX), "Pt %u X", i);
            std::snprintf(lblZ, sizeof(lblZ), "Pt %u Z", i);
            std::snprintf(lblRem, sizeof(lblRem), "Remove##LkPt%u", i);
            bool ptMod = DrawFloat(lblX, &xz[0], 0.1f);
            ptMod |= DrawFloat(lblZ, &xz[1], 0.1f);
            if (ptMod) {
                kite_water_lake_set_point(value, i, xz, sw);
                modified = true;
            }
            if (ptCount > 3u && EditorSvc->Button && EditorSvc->Button(EditorSvc->User, lblRem)) {
                kite_water_lake_remove_point(value, i);
                modified = true;
                break;
            }
        }
        if (EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Add Boundary Point")) {
            float prevXZ[2]{0.0f, 0.0f}, prevSw = 2.0f;
            if (ptCount > 0u) (void)kite_water_lake_get_point(value, ptCount - 1u, prevXZ, &prevSw);
            kite_water_lake_add_point(value, prevXZ[0] + 6.0f, prevXZ[1], prevSw);
            modified = true;
        }
    }

    if (DrawOpticsControls(kWaterCompLake, value, p.Optics)) {
        modified = true;
    }

    if (modified) {
        (void)kite_water_lake_set(value, &p);
        const std::string after = CaptureWaterSnapshot(kWaterCompLake, value);
        PushWaterUndoSnapshot(kWaterCompLake, entity.Scene, entity.Entity, "Edit Lake Water", before, after);
    }
}

void DrawWaterVolumeInspector(void*, Kite::SDK::EntityRef entity, void* value) {
    if (!EditorSvc || !value) return;
    EditorSvc->Text(EditorSvc->User, "Water Volume (Buoyancy / Current / Underwater Reverb)");
    const std::string before = EnsureWaterUndoAnchor(kWaterCompVolume, entity.Scene, entity.Entity, value);

    WaterVolumeParamsPOD p{};
    if (!kite_water_volume_get(value, &p)) return;
    bool modified = false;

    if (ViewportToolsSvc && ViewportToolsSvc->DragVec3) {
        modified |= ViewportToolsSvc->DragVec3(ViewportToolsSvc->User, EditorOwner, "Half Extents (m)", p.HalfExtents, 0.1f);
        modified |= ViewportToolsSvc->DragVec3(ViewportToolsSvc->User, EditorOwner, "Flow Velocity (m/s)", p.FlowVelocity, 0.05f);
    }
    modified |= DrawFloat("Fluid Density (kg/m^3)", &p.FluidDensity, 5.0f);
    modified |= DrawFloat("Linear Drag", &p.LinearDrag, 0.05f);
    modified |= DrawFloat("Angular Drag", &p.AngularDrag, 0.05f);
    modified |= DrawFloat("Turbidity Override (<0=auto)", &p.TurbidityOverride, 0.02f);
    if (PanelSvc && PanelSvc->DragInt) {
        std::int32_t prio = static_cast<std::int32_t>(p.Priority);
        if (PanelSvc->DragInt(PanelSvc->User, EditorOwner, "Priority", &prio, 1.0f, 0, 100)) {
            p.Priority = static_cast<std::uint32_t>(std::max(0, prio));
            modified = true;
        }
    }
    modified |= DrawCheck("Active", &p.Active);
    modified |= DrawCheck("Affects Buoyancy", &p.AffectsBuoyancy);
    modified |= DrawCheck("Affects Camera Underwater", &p.AffectsCameraUnderwater);
    modified |= DrawCheck("Enable Current Force", &p.EnableCurrentForce);
    if (PanelSvc && PanelSvc->InputText) {
        modified |= PanelSvc->InputText(PanelSvc->User, EditorOwner, "Reverb Preset", p.UnderwaterReverbPreset, sizeof(p.UnderwaterReverbPreset));
    }

    if (modified && kite_water_volume_set(value, &p)) {
        const std::string after = CaptureWaterSnapshot(kWaterCompVolume, value);
        PushWaterUndoSnapshot(kWaterCompVolume, entity.Scene, entity.Entity, "Edit Water Volume", before, after);
    }
}

void DrawBuoyancyInspector(void*, Kite::SDK::EntityRef entity, void* value) {
    if (!EditorSvc || !value) return;
    EditorSvc->Text(EditorSvc->User, "Multi-Pontoon Physical Buoyancy");
    const std::string before = EnsureWaterUndoAnchor(kWaterCompBuoyancy, entity.Scene, entity.Entity, value);

    WaterBuoyancyParamsPOD p{};
    if (!kite_water_buoyancy_get(value, &p)) return;
    bool modified = false;

    char statusBuf[128]{};
    std::snprintf(statusBuf, sizeof(statusBuf), "Submerged: %.0f%% | Pontoons: %u | SurfaceY: %.2f",
                  p.LastSubmergedFraction * 100.0f, p.LastSubmergedPontoonCount, p.LastWaterHeight);
    EditorSvc->Text(EditorSvc->User, statusBuf);

    modified |= DrawFloat("Fluid Density (kg/m^3)", &p.FluidDensity, 5.0f);
    modified |= DrawFloat("Buoyancy Multiplier", &p.BuoyancyMultiplier, 0.02f);
    modified |= DrawFloat("Linear Drag", &p.LinearDragCoefficient, 0.05f);
    modified |= DrawFloat("Angular Drag", &p.AngularDragCoefficient, 0.05f);
    modified |= DrawFloat("Keel Alignment", &p.KeelAlignmentStrength, 0.05f);
    modified |= DrawFloat("Max Submersion Force", &p.MaxSubmersionForce, 100.0f);
    modified |= DrawFloat("Splash Speed Thresh", &p.SplashSpeedThreshold, 0.05f);
    modified |= DrawCheck("Emit Wakes", &p.EmitWakes);
    modified |= DrawCheck("Enable Current Drag", &p.EnableCurrentDrag);

    const std::uint32_t pc = kite_water_buoyancy_get_pontoon_count(value);
    char ptHeader[64]{};
    std::snprintf(ptHeader, sizeof(ptHeader), "Pontoons (%u)", pc);
    if (PanelSvc && PanelSvc->SectionHeader &&
        PanelSvc->SectionHeader(PanelSvc->User, EditorOwner, ptHeader, true)) {
        for (std::uint32_t i = 0u; i < pc; ++i) {
            float off[3]{}, r = 0.45f, bs = 1.0f, ds = 1.0f;
            if (!kite_water_buoyancy_get_pontoon(value, i, off, &r, &bs, &ds)) continue;
            char lblOff[48]{}, lblRad[48]{}, lblRem[48]{};
            std::snprintf(lblOff, sizeof(lblOff), "Pontoon %u Pos", i);
            std::snprintf(lblRad, sizeof(lblRad), "Pontoon %u Radius", i);
            std::snprintf(lblRem, sizeof(lblRem), "Remove##Pont%u", i);
            bool pm = false;
            if (ViewportToolsSvc && ViewportToolsSvc->DragVec3) {
                pm |= ViewportToolsSvc->DragVec3(ViewportToolsSvc->User, EditorOwner, lblOff, off, 0.05f);
            }
            pm |= DrawFloat(lblRad, &r, 0.02f);
            if (pm) {
                kite_water_buoyancy_set_pontoon(value, i, off, r, bs, ds);
                modified = true;
            }
            if (pc > 1u && EditorSvc->Button && EditorSvc->Button(EditorSvc->User, lblRem)) {
                kite_water_buoyancy_remove_pontoon(value, i);
                modified = true;
                break;
            }
        }
        if (EditorSvc->Button && EditorSvc->Button(EditorSvc->User, "Add Pontoon")) {
            const float newOff[3]{0.0f, -0.25f, 0.0f};
            kite_water_buoyancy_add_pontoon(value, newOff, 0.45f);
            modified = true;
        }
    }

    if (modified && kite_water_buoyancy_set(value, &p)) {
        const std::string after = CaptureWaterSnapshot(kWaterCompBuoyancy, value);
        PushWaterUndoSnapshot(kWaterCompBuoyancy, entity.Scene, entity.Entity, "Edit Buoyancy", before, after);
    }
}

void DrawWakeEmitterInspector(void*, Kite::SDK::EntityRef entity, void* value) {
    if (!EditorSvc || !value) return;
    EditorSvc->Text(EditorSvc->User, "Shallow-Water Wake & Kelvin V-Wake Emitter");
    const std::string before = EnsureWaterUndoAnchor(kWaterCompWakeEmitter, entity.Scene, entity.Entity, value);

    WaterWakeParamsPOD p{};
    if (!kite_water_wake_get(value, &p)) return;
    bool modified = false;

    if (ViewportToolsSvc && ViewportToolsSvc->DragVec3) {
        modified |= ViewportToolsSvc->DragVec3(ViewportToolsSvc->User, EditorOwner, "Local Offset", p.LocalOffset, 0.05f);
    }
    modified |= DrawFloat("Radius (m)", &p.RadiusMeters, 0.05f);
    modified |= DrawFloat("Impulse Strength", &p.ImpulseStrength, 0.05f);
    modified |= DrawFloat("Kelvin V-Wake Factor", &p.KelvinWakeFactor, 0.05f);
    modified |= DrawFloat("Turbidity Deposit", &p.TurbidityDeposit, 0.02f);
    modified |= DrawFloat("Min Speed (m/s)", &p.MinSpeedMetersPerSec, 0.05f);
    modified |= DrawFloat("Emission Interval (s)", &p.EmissionIntervalSeconds, 0.004f);
    modified |= DrawCheck("Emit Continuously", &p.EmitContinuously);
    modified |= DrawCheck("Emit On Water Entry", &p.EmitOnWaterEntry);

    if (modified && kite_water_wake_set(value, &p)) {
        const std::string after = CaptureWaterSnapshot(kWaterCompWakeEmitter, value);
        PushWaterUndoSnapshot(kWaterCompWakeEmitter, entity.Scene, entity.Entity, "Edit Wake Emitter", before, after);
    }
}

} // namespace KiteWater::Editor
