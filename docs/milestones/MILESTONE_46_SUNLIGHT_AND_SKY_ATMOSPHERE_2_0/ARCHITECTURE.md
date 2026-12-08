# Milestone 46 — Sunlight & SkyAtmosphere 2.0 Architecture

- **Status:** **Completed & Verified** (`Phase 75.0`–`75.3` — `4` Release Waves / `8` Batches `M46-A0`..`M46-D2` / `16` Atomic Checkpoints `M46-A0.1`..`M46-D2.2`, covering `12` Canonical Requirements `C46-01`..`C46-12`).
- **Baseline:** Builds directly atop [**M37 Open-World Lighting, Atmosphere & Color Pipeline 2.0**](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md) (`SkyboxType::PhysicalAtmosphere`, 4-LUT Hillaire 2020 pipeline, `DynamicSkyIBL`, `VolumetricCloudPass` + `CloudShadowMap`), [**M36B Reversed-Z & RDG Blackboard**](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/ARCHITECTURE.md), [**M37B Render Polish**](../MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/ARCHITECTURE.md) (`VisDeferredTileClassify`, `RenderWorker`), [**M40 Editor UI Architecture**](../MILESTONE_40_EDITOR_UI_ARCHITECTURE_AND_REDESIGN/ARCHITECTURE.md) (`Editor/UI`), and [**M43/M44 Open-World Terrain & Nanite 2.0**](../MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/ARCHITECTURE.md) (`4km–16km+` vistas & `VirtualShadowMapManager`).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Source-Grounded Gap & Bug Audit (7 Verified Deficiencies)

Auditing KiteEngine's directional sunlight, Hillaire 2020 `PhysicalAtmosphere`, `DynamicSkyIBL`, `FroxelFogPass`, and Editor inspectors against Unreal Engine 5 (`DirectionalLight` + `SkyAtmosphere` + `SkyLight`) and Unity HDRP (`PhysicallyBasedSky` + Directional Light) reveals **3 active rendering bugs** and **4 structural feature gaps**:

### Active Visual & RHI Bugs (Root Causes Verified)

1. **Inverted `horizonLat` Trigonometry Compresses the Visible Sky Into ~16 LUT Rows (`C46-01`):**
   - [`PhysicalAtmosphere.hlsl`](../../../Engine/Resources/Shaders/PhysicalAtmosphere.hlsl#L369-L379) (`CSSkyViewLUT`), [`AtmosphericSkybox.hlsl`](../../../Engine/Resources/Shaders/AtmosphericSkybox.hlsl#L125-L135), and [`DynamicSkyIBL.hlsl`](../../../Engine/Resources/Shaders/DynamicSkyIBL.hlsl#L103-L113) compute:
     ```hlsl
     float cosHorizon = sqrt(max(r * r - groundR * groundR, 0.0)) / r;
     float horizonLat = -acos(clamp(cosHorizon, -1.0, 1.0));
     ```
   - `sqrt(r² - groundR²) / r` equals **`sin(horizonDip)`**, not `cos(horizonDip)` (`groundR / r`). At `groundR = 6360 km` and sea-level camera altitude, `cosHorizon ≈ 0.00177`, yielding `horizonLat ≈ -89.8°` (nearly straight down at nadir) instead of `-0.23°`.
   - As a result, rows `0..91` of the `192 × 108` `AtmoSkyViewLUT` map the downward planet sphere, squeezing the entire `0°..+90°` visible sky into the top **~16 texel rows (`~5°` per row)**.
   - *Resolution:* Fix `horizonLat = -acos(clamp(groundR / r, 0.0, 1.0))` uniformly across all 3 shaders so `v ∈ [0.5, 1.0]` (`54` rows) maps `[horizonLat, +π/2]` continuously as intended by Hillaire 2020.

2. **D3D12 Static Root Sampler `(s0, space0)` Collision With `ImGui_ImplDX12` Triggers Hard `POINT` Sampling (`C46-02`):**
   - [`SkyboxAndResolvePass.cpp`](../../../Engine/SceneRendering/src/Passes/SkyboxAndResolvePass.cpp#L144-L158) binds `u_EnvironmentSampler : register(s0, space0)` ([`AtmosphericSkybox.hlsl`](../../../Engine/Resources/Shaders/AtmosphericSkybox.hlsl#L99)) as a D3D12 pixel-visible static root sampler (`registerIndex = 0`, `rootRegisterSpace = 0`).
   - Meanwhile, [`imgui_impl_dx12.cpp`](../../../ThirdParty/imgui/backends/imgui_impl_dx12.cpp#L695-L760) (`ImGui_ImplDX12_CreateDeviceObjects()`) creates `pRootSignatureLinear` and immediately creates `pRootSignatureNearest` (`D3D12_FILTER_MIN_MAG_MIP_POINT`) at the exact same `(ShaderRegister = 0, RegisterSpace = 0, PIXEL)` slot.
   - Controlled C++ D3D12 isolation on RTX 3070 verified that Vulkan (`KiteEditor`) and headless D3D12 (without `ImGuiLayer`) sample smoothly, whereas merely creating those two root signatures (`LINEAR` then `POINT` at `s0, space0`) on `ID3D12Device` before `RenderService::Init()` flips `u_AtmoSkyViewLUT.SampleLevel(u_EnvironmentSampler, ...)` onto **`POINT`** filtering—turning the 16 compressed sky rows into ~4–5 razor-sharp ~46 px horizontal/concentric bands.
   - *Resolution:* Move `SkyboxAndResolvePass`'s sampler (and audit `PhysicalAtmospherePass` / `DynamicSkyIBL` / `VolumetricCloudPass` / `FroxelFogPass`) off conflicting `(s0, space0)` static root samplers onto explicit descriptor-set/table samplers (`0` driver static-sampler aliasing across root signatures) while preserving `<= 64` D3D12 Root Signature DWORDs.

3. **Shared `0.045 rad` Procedural Sun Disk Default, Un-Dithered HDR Output & Legacy Persistence Desync (`C46-03`):**
   - [`LightingComponents.hpp`](../../../Engine/Scene/include/Kite/LightingComponents.hpp#L227) exposes a single `SkyboxComponent::SunSize = 0.045f` (~`5.16°` diameter) used by both Procedural and `PhysicalAtmosphere` skyboxes, inflating the physical sun disk ~10× beyond the true `0.53°` solar diameter (`0.00462512 rad` radius already used in [`SurfaceLightingCommon.hlsli`](../../../Engine/Resources/Shaders/SurfaceLightingCommon.hlsli#L44)).
   - [`ToneMapping.hlsl`](../../../Engine/Resources/Shaders/ToneMapping.hlsl) has zero sky/output dithering, allowing 8-bit SDR quantization contours in clean twilight skies. Additionally, legacy [`LightingComponentPersistence.hpp`](../../../Engine/Scene/src/LightingComponentPersistence.hpp#L91-L154) omits `PlanetRadiusKm..AtmosphericWeatherTurbidity` fields (unlike [`SceneComponentCodecs.cpp`](../../../Engine/Scene/src/SceneComponentCodecs.cpp#L1324-L1351)).
   - *Resolution:* Separate/auto-align physical solar angular radius defaults (`0.00462512 rad` radius) with `DirectionalLightComponent`, add blue-noise/IGN output dithering in `ToneMapping.hlsl` & skybox resolve, and synchronize `LightingComponentPersistence.hpp`.

### Structural Sunlight & Atmosphere Feature Gaps

4. **Decoupled Directional Sunlight (Missing Atmospheric Transmittance, Kelvin Temperature & Single-Source `SourceAngle`) (`C46-04`, `C46-05`):**
   - [`LightingService.cpp`](../../../Engine/Renderer/src/LightingService.cpp#L40-L54) multiplies `DirectionalLightComponent::Color * Intensity * 100,000 lx` statically without sampling `TransmittanceLUT(r, sunDir.y)`: sunset skies turn orange/crimson while sunlit terrain and shadows remain flat midday white.
   - `DirectionalLightComponent` ([`LightingComponents.hpp`](../../../Engine/Scene/include/Kite/LightingComponents.hpp#L14-L58)) lacks `UseTemperature`/`Temperature` (Kelvin blackbody chromaticity), explicit `SolarAngularRadius` / `SourceAngleDeg` Inspector authoring (despite `SurfaceLightingCommon.hlsli` L847 & `VSMCommon.hlsli` L35 already consuming `SolarAngularRadius`), and secondary Moon/Night directional light support when `sunDir.y < 0`.

5. **Confusing Sun Direction Ownership (`Transform.Rotation` × `Azimuth/Elevation`) & Missing Viewport Direct Sun Orbit (`C46-06`):**
   - [`SceneExtraction.cpp`](../../../Engine/SceneRendering/src/SceneExtraction.cpp#L400-L405) compounds `glm::mat3(worldMat) * dl.GetDirection()`, mixing `TransformComponent` rotation with `Azimuth`/`Elevation` while Viewport `Translate`/`Scale` gizmos produce no visible sunlight position/size feedback and `ViewportController.cpp` lacks a UE-style `Ctrl + L` interactive sun-drag shortcut.
   - *Resolution:* Introduce explicit `SunDirectionMode` (`AzimuthElevation` vs `TransformForward`), clean Viewport gizmo hints, and `Ctrl + L` drag manipulation with Undo/Redo coalescing.

6. **Atmosphere Quality, Hard Brown Planet Wall, Scalar `meanT` Aerial Perspective & Missing Transparent Integration (`C46-07`–`C46-09`):**
   - [`PhysicalAtmosphere.hlsl`](../../../Engine/Resources/Shaders/PhysicalAtmosphere.hlsl#L89-L94) uses scalar `MieScattering` / `MieExtinction` (no colored dust/pollution Mie absorption tint), simplified 1-band Ozone, fixed `192 × 108` `SkyViewLUT` sampling around sharp Mie sun halos (faceting at narrow FOVs), and a hard flat brown `GroundAlbedo` sphere wall ([`L174-L229`](../../../Engine/Resources/Shaders/PhysicalAtmosphere.hlsl#L174-L229)) around small scenes.
   - [`CSAerialPerspectiveLUT`](../../../Engine/Resources/Shaders/PhysicalAtmosphere.hlsl#L416) collapses RGB transmittance to `meanT` in `.a` (losing Rayleigh wavelength shift on distant mountains), lacks `AerialPerspectiveStartDistanceKm`, omits long-range cloud/terrain light shafts, and [`TransparentAndRefractionPass.cpp`](../../../Engine/SceneRendering/src/Passes/TransparentAndRefractionPass.cpp#L96-L130) never applies `AerialPerspectiveLUT` to transparent meshes/water.
   - [`AtmosphericSkybox.hlsl`](../../../Engine/Resources/Shaders/AtmosphericSkybox.hlsl#L151-L159) generates stars via `atan2(dir.z, dir.x)` polar coordinates (stretching/pinching toward the zenith `+Y` pole) and lacks a Moon disk.

7. **Incomplete Editor Rig UX, Hidden Hillaire Controls, Missing LUT Debug Views & Sanity Lint (`C46-10`–`C46-12`):**
   - [`CustomComponentInspectors_Rendering.cpp`](../../../Editor/UI/src/CustomComponentInspectors_Rendering.cpp#L404-L413) hides `RayleighScattering`, `MieExtinction`, `MieScaleHeightKm`, `OzoneAbsorption`, `OzoneCenterKm`, `OzoneWidthKm`, and `GroundAlbedo`; Time-of-Day preset buttons only exist on the legacy Procedural panel; [`SceneHierarchyPanel.cpp`](../../../Editor/UI/src/SceneHierarchyPanel.cpp#L482-L495) lacks a 1-click **Physical Sky & Sun Rig** creator; and `AssetLinter` (`L001`–`L004`) lacks atmosphere physical-bounds & coupling checks (`L005`–`L006`).

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json` v3.0.0)

| Layer | Module(s) | Owns in M46 | Must Exclude |
|---|---|---|---|
| **Level 2** | `Renderer`, `Asset` | Extend `RenderDirectionalLight`, `LightingDirectionalFrame`, `SceneLighting`, `RenderSkyboxData`, and `SceneRenderSettings` (`SunDirectionMode`, `UseTemperature`, `TemperatureK`, `AtmosphereSunLight`, `AtmosphereSunIndex`, `SolarAngularRadius`, `MieAbsorption`, `AerialPerspectiveStartDistanceKm`, `LowerHemisphereColor`, `SkyAtmosphereQuality`, `AtmoDebugViewMode`, D3D12/Vulkan parity contracts). | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor` |
| **Level 3** | `Scene` | Update `DirectionalLightComponent` & `SkyboxComponent` (`LightingComponents.hpp`), `SceneComponentCodecs.cpp`, and `LightingComponentPersistence.hpp` fallback codecs with backward-compatible scene defaults. | `SceneRendering`, `<imgui.h>`, `Editor`, `Plugins/*` |
| **Level 4** | `SceneRendering`, `Engine/Resources/Shaders` | Fix `horizonLat` in `PhysicalAtmosphere.hlsl` / `AtmosphericSkybox.hlsl` / `DynamicSkyIBL.hlsl`; eliminate D3D12 `(s0, space0)` root static-sampler conflict in `SkyboxAndResolvePass` + sibling passes; add CPU/GPU `TransmittanceLUT` sun coupling, `ToneMapping.hlsl` dithering, per-pixel Mie corona + `256×144` Ultra SkyView LUT, `vec3` Mie scattering/absorption + Bruneton Ozone, RGB spectral Aerial Perspective + `StartDistance` + Crepuscular Rays + `TransparentAndRefractionPass` integration, 3D starfield + Moon disk, and LUT viewport debug overlay. | Direct `<imgui.h>` / `Editor` headers |
| **Level 5** | `Cooker`, `EditorUI`, `Editor`, `Tests` | **`EditorUI` (`<= 1,000`L/TU):** Expanded `DirectionalLight` & `PhysicalAtmosphere` Inspectors, Time-of-Day presets, and **Create → Environment → Physical Sky & Sun Rig**. **`Editor`:** Viewport `Ctrl + L` sun rotation tool w/ Undo coalescing & sun compass HUD. **`Cooker`:** `ShaderPrewarmer` variant coverage & `AssetLinter` `L005`–`L006`. **`Tests`:** `KiteM46*Tests` CPU + D3D12/Vulkan GPU suites incl. `ImGui_ImplDX12`-style D3D12 sampler regression. | `Cooker` excludes `Scene`, `SceneRendering`, `Editor` |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph Authoring ["Editor UX & Authoring (Wave 1 & Wave 3)"]
        RIG["Create -> Physical Sky & Sun Rig + TimeOfDay Presets"]
        CTRLL["Viewport Ctrl+L Sun Orbit + Coalesced Undo"]
        INSP["DirectionalLight (Kelvin, Lux, SourceAngle) & Full Hillaire Inspector"]
    end

    subgraph Atmosphere ["SkyAtmosphere 2.0 Compute & Skybox (Wave 0 & Wave 2)"]
        LUT["Transmittance (256x64), MultiScatter (32x32), Fixed horizonLat SkyView (192x108 / 256x144)"]
        AERO["RGB Spectral AerialPerspective 3D LUT (+ StartDist & Coarse Light Shafts)"]
        IBL["Fixed horizonLat DynamicSkyIBL (Cloud-Aware SkyLight)"]
        SKY["SkyboxAndResolvePass (Descriptor-Set Samplers, Dual Sun/Moon Disk, Mie Corona, 3D Stars, Dither)"]
    end

    subgraph SunlightAndSurfaces ["Coupled Sunlight & Scene Surfaces (Waves 0–2)"]
        COUPLE["LightingService + Transmittance Coupling (Sun 0 / Moon 1)"]
        SURFACES["VisDeferredLighting, ForwardPBR, MaterialSurface & VSM PCSS (Shared SolarAngularRadius)"]
        TRANS["TransparentAndRefractionPass & FroxelFogPass (RGB Aerial + CloudShadows)"]
        POST["PostProcessPass / ToneMapping.hlsl (AgX/ACES 2.0 + IGN Dither + Debug LUT Views)"]
    end

    RIG --> INSP
    CTRLL --> COUPLE
    INSP --> COUPLE
    LUT -->|"Sun Transmittance(r, sunDir.y)"| COUPLE
    LUT --> SKY
    LUT --> IBL
    LUT --> AERO
    COUPLE --> SURFACES
    COUPLE --> AERO
    IBL --> SURFACES
    AERO --> TRANS
    SKY --> POST
    SURFACES --> TRANS --> POST
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.5`)

### 4.1 Critical Render Correctness & D3D12 Root Signature Hardening (`C46-01`–`C46-03`)
- **Horizon Latitude Unification:** All Hillaire Sky-View encoders/decoders (`PhysicalAtmosphere.hlsl`, `AtmosphericSkybox.hlsl`, `DynamicSkyIBL.hlsl`) compute `cosHorizon = clamp(groundR / r, 0.0, 1.0)` and `horizonLat = -acos(cosHorizon)` (or shared `#include "AtmosphereCommon.hlsli"` single-source UV helpers so producer and all consumers cannot diverge again).
- **D3D12 Static Sampler Isolation (`0` Aliasing):** `SkyboxAndResolvePass` removes `u_EnvironmentSampler` from `rootRegisterSpace = 0` static samplers and binds an explicit sampler descriptor in a descriptor table/set (`nri::DescriptorType::SAMPLER` or bindless sampler table under `<= 64` DWORDs). Any companion atmosphere/cloud/fog compute passes that place samplers at `(s0, space0)` are audited and verified against simultaneous `ImGui_ImplDX12_CreateDeviceObjects()` (`pRootSignatureLinear` + `pRootSignatureNearest`) execution on Direct3D 12.
- **Physical Sun Radius & Output Dithering:** `SkyboxComponent` preserves `SunSize = 0.045f` for `ProceduralAtmospheric` while defaulting physical mode / synced `DirectionalLightComponent::SolarAngularRadius` to `0.00462512 rad` (`~0.53°` full angular diameter, configurable via `SourceAngleDeg`). `ToneMapping.hlsl` & skybox resolve apply subtle `-0.5..+0.5 LSB` IGN/triangular dithering before 8-bit/10-bit display encoding. `LightingComponentPersistence.hpp` reads/writes all Hillaire atmosphere fields identically to `SceneComponentCodecs.cpp`.

### 4.2 Coupled Physically-Based Sunlight (`DirectionalLight 2.0`, `C46-04`–`C46-06`)
- **Atmospheric Solar Transmittance (`AtmosphereSunLight`):** When enabled (`AtmosphereSunLight = true` and `PhysicalAtmosphere` active), `PhysicalAtmospherePass` / `LightingService` evaluates atmospheric transmittance at `(cameraAltitudeKm, sunDir.y)` (smoothed near `horizonLat` for twilight transition) and modulates direct directional light illuminance + `FroxelFogPass` directional scattering without forcing artists to hand-animate `Color`/`Intensity` across time of day. Secondary directional lights (`AtmosphereSunIndex = 1`) smoothly crossfade as moonlight when the primary sun dips below the horizon.
- **Single-Source Optical Parameters:**
  - `UseTemperature` + `TemperatureK` (`[1500 K, 15000 K]`) converts correlated color temperature to linear sRGB/Rec.709 chromaticity multiplied with filter `Color`.
  - `SolarAngularRadius` (`SourceAngleDeg`, default `0.53°`) acts as the single authoritative source driving (a) sky sun-disk angular blend, (b) `SurfaceLightingCommon.hlsli` area-specular roughness convolution (`sqrt(r^2 + alphaSun^2)`), and (c) `VSMCommon.hlsli` soft shadow penumbra size (`PCSS` / `SMRT`).
  - `DirectionMode` (`AzimuthElevation` default or `TransformRotation`) clarifies directional orientation in `SceneExtraction.cpp` so Transform Rotation does not silently double-rotate `Azimuth`/`Elevation` unless explicitly selected.

### 4.3 SkyAtmosphere Quality, Ground Transition & RGB Aerial Perspective (`C46-07`–`C46-09`)
- **Richer Medium Controls & Sky-View Fidelity:**
  - Split `MieScattering` (`float` → `glm::vec3`) and `MieAbsorption` (`glm::vec3`, deriving extinction per channel) plus calibrated two-piece linear Bruneton/Hillaire Ozone altitude weighting around `OzoneCenterKm = 25 km`.
  - Optional `SkyAtmosphereQuality::Ultra` elevates `SkyViewLUT` (`256 × 144`) and computes high-frequency Mie forward-scatter corona analytically/per-pixel in `AtmosphericSkybox.hlsl` around the solar cone to eliminate LUT bilinear diamond artifacts under telephoto FOVs.
  - Add `LowerHemisphereColor` & horizon haze transition mode so sub-horizon views on finite meshes (`Test.kitescene`) blend smoothly with aerial haze rather than forming a razor-sharp brown cutoff wall.
- **Full RGB Spectral Aerial Perspective & Transparent/Water Parity:**
  - Upgrade `AerialPerspectiveLUT` & `VolumetricFog.hlsl` sampling so 3-channel RGB atmospheric transmittance (via packed optical depth or dual-LUT lookup) preserves wavelength-dependent sky tinting on distant `4km–16km+` M43/M44 geometry, respecting `AerialPerspectiveStartDistanceKm`.
  - Expose `AerialPerspectiveLUT` (and optional sparse `CloudShadowMap` / `CascadeShadow` crepuscular light-shaft integration) cleanly to `TransparentAndRefractionPass` so rivers (`M34`), glass, and distant transparent foliage share identical aerial haze with opaque terrain.
- **Night Sky & Dynamic IBL Coherence:**
  - Replace polar `atan2` star cells with distortion-free 3D direction-cube cells + crisp Moon disk (phase & orientation linked to `AtmosphereSunIndex = 1`).
  - Fix `DynamicSkyIBL.hlsl` horizon parameterization, optionally incorporate `VolumetricCloudPass` sky-dome contribution into skylight capture, and ensure authoring `PhysicalAtmosphere` provides clear SkyLight/IBL feedback.

### 4.4 Editor Tooling, Visualization & Cooking (`C46-10`–`C46-12`)
- **Inspector & Rig:** Organize `DirectionalLight` & `Skybox` Inspectors cleanly (`Time & Transform`, `Photometrics`, `Scattering Media`, `Aerial Perspective`, `Shadows & Channels`, `Presets`) without `> 1,000`-line TU bloat; add **Create → Environment → Physical Sky & Sun Rig** in `SceneHierarchyPanel.cpp` and `Ctrl + L` interactive sun dragging in `ViewportController.cpp` with Undo transactions.
- **Diagnostics & Linter:** Add Atmosphere debug display modes (`TransmittanceLUT`, `SkyViewLUT`, `AerialPerspectiveSlice`, `DynamicSkyIBL`) + `AssetLinter` **`L005`** (physically invalid atmosphere radii / negative scale heights / collapsed Mie extinction `< MieScattering`) and **`L006`** (shipping `PhysicalAtmosphere` warning if `EnvironmentLighting` or ToneMapping is disabled while EV100/physical lux (`100,000 lx`) is active).
- **Root Signature Budget & Parity:** Every shader stage remains within **`<= 64` D3D12 Root Signature DWORDs** and maintains bit-exact functional parity across **Direct3D 12 (SM 6.6 DXIL)** and **Vulkan 1.3 (SPIR-V)** including live `KiteEditor` ImGui sessions.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| `ImGui_ImplDX12` active alongside `SkyboxAndResolvePass` on D3D12 | Descriptor-table/set sampler isolation guarantees `AtmoSkyViewLUT` samples bilinearly (`0` point-sampling bands) on all GPU drivers without needing Vulkan fallback. |
| Camera altitude approaches `0` m or exceeds `AtmosphereHeightKm` | Clamp `camAltKm >= 0.001 km` cleanly above `groundR`; evaluate outer-space view seamlessly via spherical ray entry without `NaN` in `sqrt(r² - groundR²)` or `acos`. |
| Scene uses `PhysicalAtmosphere` without any `DirectionalLightComponent` | Fall back gracefully to `SkyboxComponent::CustomAzimuth`/`CustomElevation` with `sunIlluminance = 0` or default twilight irradiance without crashes or `NaN` radiance. |
| `SkyAtmosphereQuality::Low` or disabled `AerialPerspectiveIntensity == 0` | Skips `AerialPerspective3D` & Crepuscular Rays RDG passes cleanly via `IRenderFeature`, reclaiming aliased transient VRAM. |
| Old `.kitescene` files loaded without new M46 fields (`UseTemperature`, `MieAbsorption`, etc.) | Default-initialize cleanly to physically neutral backward-compatible values (`UseTemperature = false`, `AtmosphereSunLight = true`, `MieScattering` scalar promoted to uniform `vec3`). |
