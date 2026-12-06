# Milestone 37 — Open-World Lighting, Atmosphere & Color Pipeline 2.0 Architecture

**Status:** Proposed (`Phase 66.0`–`66.3` — `4` Release Waves / `8` Batches `M37-A0`..`M37-D2` / `16` Atomic Checkpoints `M37-A0.1`..`M37-D2.2`, covering `12` Canonical Requirements `C37-01`..`C37-12`).  
**Baseline:** Post-[M28](../MILESTONE_28_SCENE_RENDERING/ARCHITECTURE.md) (Probes, Decals & Route Unification), [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) (Cluster-DAG Virtual Shadow Maps `16K×16K` / `R32_UINT` physical pool & Compute Skeletal Nanite), [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md) (`IRenderFeature` registration, Unified RDG + Physical Transient VRAM Aliasing, `AsyncComputeQueue` overlap, `space3`-clustered `VolumetricFog` & `InternalRenderExtent` DRS support), [M30](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) (Production Quality Preset Defaults & Benchmark Rollout), [M32](../MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) (Unified Wind & `Plugins/Weather` `SDK::EnvironmentServiceId = 6`), and [**M36B**](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/ARCHITECTURE.md) (optimized VSM & Vulkan parity, Main-View Reversed-Z via `KiteDepthCommon.hlsli`, `RenderFrameBlackboard` & zero-alloc RDG), scaling cleanly across [M33](../MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md)–[M35](../MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md) Open-World Terrain, Water, and Foliage. Zero hard dependency on deferred M16 RT while preserving explicit RT-upgrade seams (`AreaLightRTShadow`, `RTReflection`, `RTDDGI`).  
**Scheduling & Handoffs:** Scheduled in Era 6 atop **M28/M29/M29B/M30/M32/M36B** (`M30 -> M36 -> M36B -> M37 -> M37B`) to upgrade KiteEngine's Lighting, Sky Atmosphere, Volumetric Clouds, Open-World GI, Reflections, and Cinema Color Pipeline to AAA parity under `<= 64`-DWORD D3D12 Root Signatures and strict D3D12/Vulkan 1.3 parity. All new M37 passes register cleanly as autonomous `IRenderFeature` modules wired through `M36B`'s `RenderFrameBlackboard` + Unified RDG, share interval-packed transient VRAM aliasing, use Reversed-Z depth helpers from `KiteDepthCommon.hlsli` from day one, and schedule heavy compute stages (`VolumetricClouds`, `3-Cascade DDGI`, `Stochastic SSR` denoiser) onto `M29B`'s `AsyncComputeQueue` (falling back automatically to `GraphicsQueue` when single-queue hardware is detected). Feeds directly into [**M37B**](../MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/ARCHITECTURE.md).  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & Resolved Open-World Lighting Gaps

Elevating KiteEngine's open-world atmosphere, indirect lighting, reflections, artist light controls, and post-processing while strictly preserving [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and `<= 64`-DWORD Root Signatures resolves **6 structural gaps**:

1. **Hillaire 2020 Physical Sky Atmosphere, Aerial Perspective & Dynamic Sky IBL (`C37-01`, `C37-02`):**
   - [`SkyboxComponent`](../../../Engine/Scene/include/Kite/LightingComponents.hpp#L184-L212) currently renders a static zenith/horizon gradient or HDR cubemap without physically based ozone/Rayleigh/Mie scattering, aerial perspective over open-world vistas, or real-time IBL updates across time-of-day transitions.
   - *Resolution:* Add `SkyboxType::PhysicalAtmosphere` backed by a 4-LUT compute pipeline (`Transmittance 256×64`, `Multi-Scattering 32×32`, `Sky-View 192×108`, and `Aerial Perspective 32×32×32` integrated cleanly into [`FroxelFogPass`](../../../Engine/SceneRendering/src/Passes/FroxelFogPass.hpp) (building atop M29B's `space3`-clustered `VolumetricFog` light path and `1`-tap temporal-jittered shadow sampling) and [`SkyboxAndResolvePass`](../../../Engine/SceneRendering/src/Passes/SkyboxAndResolvePass.hpp)). Add amortized **Dynamic Sky IBL** (Irradiance + Prefilter cubemap/octahedral refresh driven by solar altitude and M32 `Plugins/Weather` atmospheric state).

2. **Ray-Marched Volumetric Clouds & Cloud Shadow Map (`C37-03`):**
   - Open-world terrain ([M33](../../../docs/milestones/MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md)/[M34](../../../docs/milestones/MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/ARCHITECTURE.md)) and sky lack drifting volumetric cloudscapes and large-scale cloud shadows moving across landscapes.
   - *Resolution:* Add `VolumetricCloudComponent` and `VolumetricCloudPass` (temporal half-resolution ray marching sharing the Hillaire `Transmittance` LUT and driven by M32 `EngineWind` `b12` wind drift) plus a lightweight `CloudShadowMap` (`512×512` `R8_UNORM`) sampled in [`VisDeferredLighting`](../../../Engine/Resources/Shaders/VisDeferredLighting.hlsl), [`ForwardPBR`](../../../Engine/Resources/Shaders/ForwardPBR.hlsl), [`MaterialSurface`](../../../Engine/Resources/Shaders/MaterialSurface.hlsl), and `FroxelFogPass` using existing `space4`/`space5` SRV table slots (`0` new Root DWORDs).

3. **3-Cascade Toroidal Clipmap DDGI (`DDGI 2.0`) & Probe Relocation (`C37-04`, `C37-05`):**
   - [`DDGIPass`](../../../Engine/SceneRendering/src/Passes/DDGIPass.hpp) currently updates a single fixed `16×8×16` (~`32m`) volume via full-geometry raster capture (`MaxProbesPerFrame = 8`), which cannot cover `4km–16km+` M34 open worlds and suffers indoor wall light-leaking.
   - *Resolution:* Upgrade `DDGIProbeGridComponent` and `DDGIPass` to **3-Cascade Camera-Scrolling Toroidal Clipmap DDGI** (e.g., `2m` / `6m` / `18m` cascade spacings covering `~64m` / `~192m` / `~576m+` with smooth cascade boundary blending and perimeter-only toroidal updates). Add **Probe Relocation & Active/Inactive Classification** (NVIDIA DDGI 2.0) to push probes out of solid geometry and suppress light leaks. Accelerate raster probe capture via coarse LOD / coarsest `CDAG` clusters (5–10× capture reduction), report VRAM under M24 `MemoryTelemetryRegistry::RegisterCustomDomain("DDGICascadeAtlas", MemoryDomainKind::PhysicalBacking)`, add default-off `DDGICascades` and `DDGIProbeStates` channels to [`ViewportDebugDrawSettings`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp), and preserve a clean `RT-DDGI` dispatch seam for deferred M16 RT.

4. **Rect/Disk Area Light VSM Shadows & Roughness-Aware Stochastic Hi-Z SSR Denoiser (`C37-06`, `C37-07`):**
   - [`RectLightComponent`](../../../Engine/Scene/include/Kite/LightingComponents.hpp#L131-L145) currently supports only `UnshadowedAnalyticLTC`, and [`ScreenSpaceReflectionPass`](../../../Engine/SceneRendering/src/Passes/ScreenSpaceReflectionPass.hpp) lacks a roughness-aware stochastic denoiser, leaving glossy surfaces (`Roughness 0.05–0.45`) noisy.
   - *Resolution:* Extend M29 `VirtualShadowMapManager` local shadow allocation so `RectLightComponent` (`AreaLightShadowPolicy::VSMSoftArea`) allocates VSM pages and evaluates emitter-size-scaled (`Width × Height`) PCSS/PCF soft penumbras in `VisDeferredLighting` & `ForwardPBR` (with an explicit `AreaLightRTShadow` upgrade seam). Upgrade `ScreenSpaceReflectionPass` and [`SSR.hlsl`](../../../Engine/Resources/Shaders/SSR.hlsl) to **Roughness-Aware Stochastic Hi-Z SSR + Temporal-Spatial Variance Denoiser**, degrading cleanly to probes/planar reflections and ready for deferred M16 RT reflections.

5. **Artist Lighting Controls: IES Profiles, Light Cookies & 32-Bit Light Channels (`C37-08`, `C37-09`):**
   - Lighting lacks physical IES photometric profiles, Spot/Directional projected gobo cookies, and layer-isolated lighting for characters/cinematics.
   - *Resolution:* Add cooked `.ies` photometric attenuation profiles (`1D/2D` `.kitetex` LUT) and Spot/Directional **Light Cookies (Gobo)** indexed via `space9` bindless / [`ClusteredLightRecord`](../../../Engine/Renderer/include/Kite/ClusteredLightData.hpp#L57-L65) metadata (`<= 64` Root DWORDs). Add 32-bit **`LightChannelMask`** on lights and static/skeletal receivers (aligned with M17 `LayerComponent`) enforced in `VisDeferredLighting` and `ForwardPBR`.

6. **Cinema Color Pipeline (AgX / ACES 2.0, 3D LUT Grading, Physical EV100 Camera, Bokeh DOF, Motion Blur) & `AssetLinter` `L001`–`L004` (`C37-10`–`C37-12`):**
   - [`ToneMapping.hlsl`](../../../Engine/Resources/Shaders/ToneMapping.hlsl) offers Narkowicz ACES/Reinhard/Uncharted2 + basic Contrast/Saturation/Vignette without highlight hue preservation, 3D LUT grading, physical camera calibration, Bokeh DOF, or motion blur.
   - *Resolution:* Add **AgX** and **ACES 2.0** tonemap operators, **3D LUT Color Grading (`32×32×32` `.cube` → `.kitetex`)** + White Balance (Temperature/Tint) + Lift/Gamma/Gain inside the tonemap shader, **Physical Camera EV100 (ISO / Shutter / Aperture)** calibrated atop the existing `ExposureHistogram` auto-exposure pass in [`PostProcessPass`](../../../Engine/SceneRendering/src/Passes/PostProcessPass.hpp), **Bokeh Depth of Field** (CoC + near/far gather), and **Per-Object Motion Blur** (reusing M26/M28 `Velocity` buffers). Add `AssetLinter` rules `L001`–`L004`.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M37 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | Reuses `.kitetex` `KTDC` `TEX2` (for 3D LUTs & IES LUTs), `enkiTS`, M24 [`MemoryTelemetryRegistry`](../../../Engine/Core/include/Kite/MemoryTelemetry.hpp). | `RHI`, `Renderer`, `Physics`, `Scene`, `Editor`, `SceneRendering` |
| **Level 1** | `RHI` (`OBJECT`) | `VolumeTexture` (`32×32×32` 3D LUT / `32×32×32` Aerial Perspective LUT) upload/UAV helpers, zero-collision `space4`/`space5` descriptor slots (`<= 64` DWORDs). | `Scene`, `Asset`, `SceneRendering`, `Editor` |
| **Level 2** | `Asset`, `Renderer` (`OBJECT`) | **`Asset`:** `.ies` and `.cube` LUT asset metadata/serialization contracts. **`Renderer`:** `SkyboxType::PhysicalAtmosphere`, `AreaLightShadowPolicy::VSMSoftArea`, `LightChannelMask` & cookie/IES fields on `ClusteredLightRecord`, Cinema Color / DOF / MotionBlur fields on `SceneRenderSettings`, default-off `DDGICascades`/`DDGIProbeStates` on `ViewportDebugDrawSettings`. | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | `VolumetricCloudComponent`, `DDGIProbeGridComponent` cascade fields, `LightChannelMask` + IES/Cookie fields on light/mesh components, `SceneComponentCodecs` + Undo/Redo. | `SceneRendering`, `<imgui.h>`, `Editor`, `Plugins/*` |
| **Level 4** | `SceneRendering`, `EngineBundle` | `PhysicalAtmospherePass`, `VolumetricCloudPass` + `CloudShadowMap`, 3-Cascade Toroidal `DDGIPass` + Probe Relocation + coarse-`CDAG` capture, Area Light VSM integration, Stochastic Hi-Z `ScreenSpaceReflectionPass` + denoiser, IES/Cookie/Channel evaluation in `VisDeferredLighting`/`ForwardPBR`, AgX/ACES 2.0/3D LUT/EV100/Bokeh DOF/Motion Blur in `PostProcessPass`. | Direct `<imgui.h>` / `Editor` headers |
| **Level 5** | `Cooker`, `UI`, `Editor`, `Runtime` | **`Cooker`:** `.ies` & `.cube` `32×32×32` LUT cooking (`TextureCooker`), `ShaderPrewarmer` atmosphere/cloud/post-process shaders, `AssetLinter` `L001`–`L004`. **`UI`/`Editor`:** Atmosphere, Cloud, DDGI Cascade, Light Channel/IES/Cookie, and Color Grading Inspector panels. **`Runtime`:** Strict VFS `KTPK` v2 zero-DXC execution. | `Cooker` excludes `Scene`, `SceneRendering`, `Editor` |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph SkyAndGI ["Open-World Sky, Clouds & Multi-Cascade GI"]
        Atmo["PhysicalAtmospherePass (4 Hillaire LUTs + Dynamic Sky IBL)"] -->|"Transmittance + Aerial Perspective"| Clouds["VolumetricCloudPass (Temporal Half-Res + M32 Wind b12 + CloudShadowMap)"]
        Atmo -->|"Aerial Perspective LUT"| Fog["FroxelFogPass + SkyboxAndResolvePass"]
        DDGI["3-Cascade Toroidal DDGI (2m/6m/18m + Relocation + Coarse CDAG Capture)"] -->|"Irradiance + Visibility Atlases"| Lighting
    end

    subgraph LightingAndLens ["Unified Lighting, Shadows, Reflections & Cinema Color"]
        VSM["M29 VSM + Area Light VSM Soft Penumbra"] --> Lighting["VisDeferredLighting & ForwardPBR (IES + Cookies + LightChannelMask + CloudShadow)"]
        SSR["Stochastic Hi-Z SSR + Temporal-Spatial Denoiser"] --> Lighting
        Lighting --> Post["PostProcessPass (Bokeh DOF + Velocity Motion Blur + EV100 Histogram + AgX/ACES 2.0 + 3D LUT)"]
        Cooker["Engine/Cooker (.ies/.cube TextureCooker + ShaderPrewarmer + AssetLinter L001-L004)"] -->|"Strict VFS KTPK v2"| Lighting
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.4`)

### 4.1 Physical Sky Atmosphere, Dynamic IBL & Volumetric Clouds (`C37-01`–`C37-03`)
- **Hillaire 2020 4-LUT Atmosphere:**
  - `Transmittance` (`256×64` `RGBA16F`), `Multi-Scattering` (`32×32` `RGBA16F`), `Sky-View` (`192×108` `RGBA16F`), and `Aerial Perspective` (`32×32×32` `RGBA16F`) evaluate Rayleigh/Mie/Ozone scattering in compute passes, fusing distance aerial perspective cleanly with [`FroxelFogPass`](../../../Engine/SceneRendering/src/Passes/FroxelFogPass.hpp).
  - Amortized **Dynamic Sky IBL** regenerates environment irradiance & prefiltered specular maps smoothly across sun-elevation changes and M32 `Plugins/Weather` atmospheric presets without single-frame spikes.
- **Temporal Volumetric Clouds & `CloudShadowMap`:**
  - `VolumetricCloudPass` marches dual-octave curl/Worley cloud density at half resolution with checkerboard temporal reprojection (`< 1.0 ms` budget target at 1080p High) driven by M32 `EngineWind` (`cbuffer EngineWind : register(b12, space0)`), projecting a `512×512` `R8_UNORM` `CloudShadowMap` across terrain and foliage.

### 4.2 3-Cascade Toroidal Clipmap DDGI (`DDGI 2.0`) & Probe Relocation (`C37-04`–`C37-05`)
- **Toroidal Scrolling Cascades (`2m` / `6m` / `18m`):**
  - Camera translation wraps probe indices toroidally per cascade (`(probeCoord + CascadeOffset) % GridDims`), updating **only newly exposed perimeter probes** and blending smoothly across cascade boundaries so `4km–16km+` M34 worlds receive continuous indirect GI.
- **Probe Relocation, State Classification & Coarse-`CDAG` Acceleration:**
  - `DDGIPass` updates probe offset vectors against distance atlas hit samples to move probes outside walls/terrain and tags unlit/embedded probes `Inactive`.
  - Raster probe capture renders coarsest M26 `CDAG` clusters / coarse LODs to cut capture CPU/GPU overhead, reports residency to `MemoryTelemetryRegistry::RegisterCustomDomain("DDGICascadeAtlas", MemoryDomainKind::PhysicalBacking)`, exposes default-off `DDGICascades`/`DDGIProbeStates` on `ViewportDebugDrawSettings`, and retains an explicit `RT-DDGI` dispatch seam for deferred M16 RT.

### 4.3 Area Light VSM Shadows, Stochastic SSR & Artist Controls (`C37-06`–`C37-09`)
- **Area Light VSM Soft Shadows:** When `RectLightComponent::ShadowPolicy == AreaLightShadowPolicy::VSMSoftArea` (and M29 VSM is active), `VirtualShadowMapManager` allocates local VSM pages and filters depth with a penumbra radius scaled by emitter `Width × Height` and blocker distance (leaving `AreaLightRTShadow` hooked for deferred M16 RT).
- **Stochastic Hi-Z SSR + Denoiser:** Replaces single-ray SSR on glossy materials with roughness-importance-sampled Hi-Z tracing + temporal-spatial variance-guided denoising (`Roughness <= 0.45`), falling back smoothly to Reflection Probes / Planar Reflections.
- **IES, Cookies & Light Channels:** [`ClusteredLightRecord`](../../../Engine/Renderer/include/Kite/ClusteredLightData.hpp#L57-L65) encodes optional `IESIndex`, `CookieIndex` (`space9` bindless `Texture2D`), and `LightChannelMask` (`uint32_t`, matched against receiver `LightChannelMask`), preserving the `96`-byte `ClusteredLightRecord` stride or aligned extensions with `0` extra Root Signature DWORDs.

### 4.4 Cinema Color Pipeline, Lens Effects & `AssetLinter` `L001`–`L004` (`C37-10`–`C37-12`)
- **Single-Pass Cinema ToneMapping & Grading (`ToneMapping.hlsl`):**
  - Adds **AgX** (Punchy / Standard inset matrix + log2 curve) and **ACES 2.0** alongside Narkowicz/Reinhard/Uncharted2, **exact IEC 61966-2-1 sRGB OETF** display transfer (replacing approximate `pow(c, 1.0 / gamma)`), **3D LUT Color Grading (`32×32×32` `Texture3D<float4>` cooked from `.cube` into `.kitetex`)**, White Balance (Temperature/Tint), and Lift/Gamma/Gain.
- **Physical EV100 Exposure + Bokeh DOF + Motion Blur (`PostProcessPass`):**
  - Calibrates `ExposureHistogram` auto-exposure against physical camera `ISO`, `ShutterSpeed`, and `Aperture` (`EV100`), adds half/full-res **Bokeh Depth of Field** (CoC + separable/gather bokeh), and adds **Per-Object Motion Blur** driven by M26/M28 `Velocity` buffers.
- **`AssetLinter` Rules (`L001`–`L004`):**
  - `L001` *(Error)*: Missing or corrupt `.ies` photometric profile or Light Cookie texture referenced by a Shipping scene.
  - `L002` *(Error)*: Invalid or non-`32×32×32` 3D Color Grading LUT asset.
  - `L003` *(Warning)*: Invalid DDGI cascade spacing/count or `DDGICascadeAtlas` VRAM budget overflow.
  - `L004` *(Error)*: Physical Atmosphere, Volumetric Cloud, or Post-Process shader prewarm missing or D3D12 `> 64`-DWORD Root Signature violation.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Hardware or quality preset disables Volumetric Clouds, Multi-Cascade DDGI, or DOF | `RenderQualityPreset` degrades gracefully (Atmosphere LUT -> Skybox gradient; CloudShadow -> `1.0`; Multi-Cascade DDGI -> Skybox/Probe IBL; Stochastic SSR -> Probes) with `0` RHI validation errors. |
| Missing or corrupt `.ies`, Light Cookie, or `.cube` 3D LUT at runtime | Falls back deterministically to isotropic attenuation, white unmasked cookie, and identity LUT with structured diagnostics (`L001`/`L002` caught at cook time). |
| Camera teleports across `4km–16km+` open world | Toroidal DDGI resets dirty perimeter/cascade slices smoothly across frames without hitching; Sky-View LUT & Aerial Perspective adapt immediately in 1 frame. |
| `DDGICascadeAtlas` VRAM budget oversubscribed | Clamps cascade count / probe resolution cleanly within `MemoryTelemetryRegistry` budget and emits `L003` warning. |
| `M16 RT` remains disabled (`RT Off + raster fallback`) | All M37 features (Atmosphere, Clouds, Toroidal DDGI, Area VSM, Stochastic SSR, Cinema Post-Processing) operate 100% natively on D3D12 & Vulkan raster/compute paths. |
