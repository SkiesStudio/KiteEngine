# Milestone 37 — Open-World Lighting, Atmosphere & Color Pipeline 2.0 Plan

**Status:** **Completed & Verified** (`16` planned checkpoints `M37-A0.1`..`M37-D2.2` + post-D2.1 DDGI async-compute fix `7e1fea1e`, landed across `f110a989`..`HEAD`; interactive `KiteEditor` GUI viewport interaction explicitly `NOT RUN` — see [`M37_CLOSURE_REPORT.md`](../../reviews/M37_CLOSURE_REPORT.md)) — built atop [Milestone 28](../MILESTONE_28_SCENE_RENDERING/PLAN.md), [Milestone 29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md), [Milestone 30](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), [Milestone 32](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md), and [**Milestone 36B (Pre-M37 Render Hardening)**](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/PLAN.md) (`M30 -> M36 -> M36B -> M37 -> M37B`).  
**Execution Structure:** **4 Release Waves / 8 Batches (`M37-A0`..`M37-D2`) / 16 Atomic Checkpoints (`M37-A0.1` → `M37-D2.2`)** across Phases `66.0`–`66.3`, covering **12 canonical requirements (`C37-01`..`C37-12`)**.  
**Baseline:** Post-M28 (Probes, Decals & Route Unification), M29 (VSM & Compute Skeletal Nanite), [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md) (`IRenderFeature` modular registration, Unified RDG + Physical Transient VRAM Aliasing, `AsyncComputeQueue` compute overlap, `space3`-clustered `VolumetricFog` & DRS `InternalRenderExtent`), M30 (Production Defaults & Benchmark Rollout), M32 (`EngineWind` `b12` & `Plugins/Weather`), and [M36B](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/PLAN.md) (optimized VSM & Vulkan parity, Main-View Reversed-Z via `KiteDepthCommon.hlsli`, `RenderFrameBlackboard` & zero-alloc RDG), plus M24 (`MemoryTelemetryRegistry`, `ViewportDebugDrawSettings`) and M21 (`KTDC`/`KTPK` v2, `.kitetex`, `.kiteshader`). Feeds cleanly into [**M37B**](../MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/PLAN.md).  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds & `-L cpu` tests, and keep `-L gpu` tests sequential (`-j 1`) per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves & Non-Goals

1. **Wave 0 (`M37-A0`–`A1`, Phase `66.0`) — Physical Sky Atmosphere, Dynamic IBL & Volumetric Clouds:** Add `SkyboxType::PhysicalAtmosphere` backed by Hillaire 2020 4-LUT compute passes (`Transmittance`, `Multi-Scattering`, `Sky-View`, `Aerial Perspective` fused into `FroxelFogPass` atop M29B's `space3`-clustered `VolumetricFog`), amortized Dynamic Sky IBL refresh synced with M32 `Plugins/Weather`, and `VolumetricCloudComponent` + temporal half-res `VolumetricCloudPass` + `512×512` `CloudShadowMap` (`0` new Root Signature DWORDs).
2. **Wave 1 (`M37-B1`–`B2`, Phase `66.1`) — 3-Cascade Toroidal Clipmap DDGI (`DDGI 2.0`) & Probe Relocation:** Upgrade `DDGIProbeGridComponent` & `DDGIPass` to 3 camera-scrolling toroidal cascades (`2m` / `6m` / `18m` covering `~64m` / `~192m` / `~576m+`), add Probe Relocation & Active/Inactive classification (eliminating indoor light leaks), accelerate raster capture via coarse LOD / coarsest M26 `CDAG` clusters, report `"DDGICascadeAtlas"` in M24 `MemoryTelemetryRegistry`, expose default-off `DDGICascades`/`DDGIProbeStates` channels, and preserve the `RT-DDGI` hook.
3. **Wave 2 (`M37-C1`–`C2`, Phase `66.2`) — Area Light VSM Shadows, Stochastic SSR Denoiser & Artist Controls:** Extend M29 `VirtualShadowMapManager` local shadow slots for `RectLightComponent` (`AreaLightShadowPolicy::VSMSoftArea`, emitter-size-scaled PCSS/PCF penumbras), upgrade `ScreenSpaceReflectionPass` to Roughness-Aware Stochastic Hi-Z SSR + Temporal-Spatial Denoiser, and add cooked `.ies` profiles, Spot/Directional Light Cookies (Gobo), and 32-bit `LightChannelMask` filtering across `VisDeferredLighting` & `ForwardPBR`.
4. **Wave 3 (`M37-D1`–`D2`, Phase `66.3`) — Cinema Color Pipeline, Lens Effects, Cooking & Closure:** Extend `ToneMapping.hlsl` & `PostProcessPass` with **AgX** & **ACES 2.0**, `32×32×32` **3D LUT Color Grading** (`.cube` → `.kitetex`) + White Balance / Lift-Gamma-Gain, **Physical Camera EV100** calibrated atop `ExposureHistogram`, **Bokeh Depth of Field**, and **Per-Object Motion Blur** (`Velocity` buffer reuse); wire `ShaderPrewarmer`, `TextureCooker`, and `AssetLinter` `L001`–`L004`; verify `verify_runtime_export.py`, `1,000`-frame D3D12/Vulkan soak, and archive `docs/reviews/M37_CLOSURE_REPORT.md`.

**Explicit Non-Goals:**
- Hardware Ray Traced shadows, reflections, and RT-DDGI remain owned by deferred M16 Ray Tracing (`RT-01`..`RT-09`); M37 runs 100% on D3D12/Vulkan raster/compute with clean RT upgrade seams.
- Static offline directional/shadow lightmap baking remains out of scope unless scheduled separately.
- Module layer rules in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) remain strictly enforced (`0` allowances).
- New M37 passes register cleanly as autonomous `IRenderFeature` modules wired through [M36B](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/PLAN.md)'s `RenderFrameBlackboard` + Unified RDG (sharing Physical Transient VRAM Aliasing, zero-alloc frame compilation, Reversed-Z depth helpers in `KiteDepthCommon.hlsli`, and `AsyncComputeQueue` with automatic single-queue fallback). Post-M37 `VisDeferredLighting` shading-tile binning, live `RenderWorker` activation, core TU splits, and full architecture docs sync belong to [**M37B**](../MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/PLAN.md).

---

## 2. Atomic Checkpoint Schedule

### Wave 0 — Physical Sky Atmosphere, Dynamic IBL & Volumetric Clouds (`M37-A0.1`..`M37-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M37-A0.1** | `C37-01` | `Engine/Renderer/` (`SceneRenderSettings.hpp`, `RenderWorld.hpp`), `Engine/Scene/` (`LightingComponents.hpp`), `Engine/SceneRendering/` (`Passes/PhysicalAtmospherePass.*`, `Passes/FroxelFogPass.*`, `Passes/SkyboxAndResolvePass.*`), `Engine/Resources/Shaders/` | Implement `SkyboxType::PhysicalAtmosphere` with Hillaire 2020 4-LUT compute pipeline (`Transmittance`, `Multi-Scattering`, `Sky-View`, `Aerial Perspective 3D`) integrated with `FroxelFogPass` and `SkyboxAndResolvePass` under `<= 64` D3D12 DWORDs. |
| **M37-A0.2** | `C37-02` | `Engine/SceneRendering/` (`Passes/EnvironmentCoordinator.*`, `Passes/CaptureCoordinator*`), `Engine/Resources/Shaders/` (`OctahedralPrefilter.hlsl`) | Implement amortized Dynamic Sky IBL refresh (Irradiance + Prefilter cubemap/octahedral update driven by sun elevation and M32 `Plugins/Weather` atmospheric state without single-frame hitches). |
| **M37-A1.1** | `C37-03` | `Engine/Scene/` (`LightingComponents.hpp`, `SceneComponentCodecs.cpp`), `Engine/SceneRendering/` (`Passes/VolumetricCloudPass.*`), `Engine/Resources/Shaders/` (`VolumetricClouds.hlsl`, `VisDeferredLighting.hlsl`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl`), `Engine/UI/` | Implement `VolumetricCloudComponent`, temporal half-res `VolumetricCloudPass` driven by M32 `EngineWind` `b12`, and `512×512` `R8_UNORM` `CloudShadowMap` sampled across VisBuffer, Forward+, and Froxel Fog (`0` new Root DWORDs). |
| **M37-A1.2** | `C37-01`..`C37-03` | `Tests/` (`Test_PhysicalAtmosphereAndClouds.cpp`, `Tests/CMakeLists.txt`) | Add `KitePhysicalAtmosphereAndCloudsTests` verifying D3D12/Vulkan compilation (`<= 64` DWORDs), solar-altitude LUT energy, Aerial Perspective fog fusion, Dynamic Sky IBL refresh, and `CloudShadowMap` attenuation. |

### Wave 1 — 3-Cascade Toroidal Clipmap DDGI (`DDGI 2.0`) & Probe Relocation (`M37-B1.1`..`M37-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M37-B1.1** | `C37-04` | `Engine/Scene/` (`LightingComponents.hpp`, `SceneComponentCodecs.cpp`), `Engine/Renderer/` (`DDGIShaderConstants.hpp`), `Engine/SceneRendering/` (`Passes/DDGIPass.*`), `Engine/Resources/Shaders/` (`DDGICommon.hlsli`, `DDGI.hlsl`, `VisDeferredLighting.hlsl`, `ForwardPBR.hlsl`) | Upgrade `DDGIProbeGridComponent` & `DDGIPass` to 3-Cascade camera-scrolling Toroidal Clipmaps (`2m` / `6m` / `18m` spacing) with perimeter-only toroidal updates and smooth cascade transition blending. |
| **M37-B1.2** | `C37-05` | `Engine/SceneRendering/` (`Passes/DDGIPass.*`), `Engine/Resources/Shaders/` (`DDGI.hlsl`, `DDGICommon.hlsli`), `Engine/Renderer/` (`ViewportDebugDrawSettings.hpp`) | Implement Probe Relocation & Active/Inactive probe classification (eliminating indoor light-leaking), coarse LOD / coarsest M26 `CDAG` capture acceleration, M24 `"DDGICascadeAtlas"` telemetry, default-off `DDGICascades`/`DDGIProbeStates` channels, and `RT-DDGI` dispatch seam. |
| **M37-B2.1** | `C37-04`, `C37-05` | `Engine/UI/` (`CustomComponentInspectors_Rendering.cpp`), `Engine/SceneRendering/` (`RHISceneRendererPasses.cpp`) | Expose DDGI cascade presets/telemetry in Inspector & `ProfilerPanel`, tune per-quality-tier cascade counts/budgets, and verify zero regression across teleport & open-world camera streaming. |
| **M37-B2.2** | `C37-04`, `C37-05` | `Tests/` (`Test_MultiCascadeDDGI.cpp`, `Tests/CMakeLists.txt`) | Add `KiteMultiCascadeDDGITests` verifying toroidal wraparound determinism, multi-cascade blending across `> 500m` camera motion, Probe Relocation anti-leak invariants, and bounded `DDGICascadeAtlas` VRAM. |

### Wave 2 — Area Light VSM Shadows, Stochastic SSR Denoiser & Artist Controls (`M37-C1.1`..`M37-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M37-C1.1** | `C37-06` | `Engine/Scene/` (`LightingComponents.hpp`), `Engine/Renderer/` (`LocalShadowSettings.hpp`, `ClusteredLightData.hpp`), `Engine/SceneRendering/` (`VirtualShadowMap*`, `VisDeferredLighting.hlsl`, `ForwardPBR.hlsl`) | Extend M29 `VirtualShadowMapManager` local VSM allocation for `RectLightComponent` (`AreaLightShadowPolicy::VSMSoftArea`) with emitter-size-scaled PCSS/PCF soft penumbras and clean `AreaLightRTShadow` upgrade seam. |
| **M37-C1.2** | `C37-07` | `Engine/SceneRendering/` (`Passes/ScreenSpaceReflectionPass.*`), `Engine/Resources/Shaders/` (`SSR.hlsl`, `VisDeferredLighting.hlsl`) | Upgrade `ScreenSpaceReflectionPass` to Roughness-Aware Stochastic Hi-Z SSR + Temporal-Spatial Variance Denoiser (`Roughness <= 0.45`) with clean fallback to Probes / Planar / future M16 RT. |
| **M37-C2.1** | `C37-08`, `C37-09` | `Engine/Asset/` (`TextureDescriptor.hpp`), `Engine/Renderer/` (`ClusteredLightData.hpp`, `RenderWorld.hpp`), `Engine/Scene/` (`LightingComponents.hpp`, `Components.hpp`), `Engine/Resources/Shaders/` (`SurfaceLightingCommon.hlsli`, `VisDeferredLighting.hlsl`), `Engine/UI/` | Add `.ies` photometric profiles, Spot/Directional Light Cookies (Gobo) via `space9`, and 32-bit `LightChannelMask` filtering on lights & receivers (`0` extra Root DWORDs) + Inspector UI. |
| **M37-C2.2** | `C37-06`..`C37-09` | `Tests/` (`Test_AreaShadowSSRAndLightingControls.cpp`, `Tests/CMakeLists.txt`) | Add `KiteAreaShadowSSRAndLightingControlsTests` verifying Rect/Disk VSM soft penumbras, Stochastic SSR glossy denoising, IES attenuation, Cookie projection, and `LightChannelMask` isolation across D3D12 & Vulkan. |

### Wave 3 — Cinema Color Pipeline, Lens Effects, Cooking & Closure (`M37-D1.1`..`M37-D2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M37-D1.1** | `C37-10` | `Engine/RHI/` (`RHITexture.*`), `Engine/Renderer/` (`SceneRenderSettings.hpp`), `Engine/SceneRendering/` (`Passes/PostProcessPass.*`), `Engine/Resources/Shaders/` (`ToneMapping.hlsl`), `Engine/UI/` | Implement **AgX** & **ACES 2.0** tonemapping, exact IEC 61966-2-1 sRGB OETF display transfer (replacing approximate `pow(c, 1.0 / gamma)` in `ToneMapping.hlsl`), `32×32×32` **3D LUT Color Grading**, White Balance (Temperature/Tint), Lift/Gamma/Gain, and **Physical Camera EV100 (ISO/Shutter/Aperture)** calibrated atop `ExposureHistogram`. |
| **M37-D1.2** | `C37-11` | `Engine/SceneRendering/` (`Passes/PostProcessPass.*`, `RHISceneRendererPasses.cpp`), `Engine/Resources/Shaders/` (new `DepthOfField.hlsl`, `MotionBlur.hlsl`), `Engine/Renderer/` (`RenderQualityPreset.hpp`) | Implement **Bokeh Depth of Field** (CoC + near/far gather) and **Per-Object Motion Blur** (reusing M26/M28 `Velocity` buffers) integrated cleanly into `RenderQualityPreset` tiers (`Low`..`Ultra`). |
| **M37-D2.1** | `C37-12` | `Engine/Cooker/` (`TextureCooker.*`, `ShaderPrewarmer.cpp`, `AssetLinter.cpp`), `Runtime/` | Implement headless `.ies` & `.cube` `32×32×32` LUT cooking into `.kitetex` / `KTPK` v2, prewarm Atmosphere/Cloud/DDGI2/SSR/Post-Process `.kiteshader` bytecode, add `AssetLinter` `L001`–`L004`, and validate Strict VFS `KiteRuntime`. |
| **M37-D2.2** | `C37-01`..`C37-12` | `Tests/` (`Test_CinemaColorAndPostProcess.cpp`), `docs/reviews/M37_CLOSURE_REPORT.md` | Add `KiteCinemaColorAndPostProcessTests`, execute Debug/Release D3D12 & Vulkan regression + `1,000`-frame open-world soak, `check_architecture.py` (`0` violations), and `verify_runtime_export.py`, and archive `docs/reviews/M37_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C37-01`..`C37-12`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C37-01` | Hillaire 2020 4-LUT `PhysicalAtmosphere` + Aerial Perspective fused into `FroxelFogPass` | `M37-A0.1`, `M37-A1.2` | §1.1, §4.1 | `PhysicalAtmosphereAndCloudsTests` | Verified |
| `C37-02` | Amortized Dynamic Sky IBL (Irradiance + Prefilter) synced with solar altitude & M32 `Plugins/Weather` | `M37-A0.2`, `M37-A1.2` | §1.1, §4.1 | `PhysicalAtmosphereAndCloudsTests` | Verified |
| `C37-03` | `VolumetricCloudComponent` + temporal half-res `VolumetricCloudPass` (M32 Wind `b12`) + `CloudShadowMap` | `M37-A1.1`, `M37-A1.2` | §1.2, §4.1 | `PhysicalAtmosphereAndCloudsTests` | Verified |
| `C37-04` | 3-Cascade Toroidal Clipmap DDGI (`2m`/`6m`/`18m`) with perimeter updates & smooth cascade blending | `M37-B1.1`, `M37-B2.1`, `M37-B2.2` | §1.3, §4.2 | `MultiCascadeDDGITests` | Verified |
| `C37-05` | DDGI Probe Relocation + Active/Inactive classification + coarse-`CDAG` capture + M24 telemetry/overlays + `RT-DDGI` seam | `M37-B1.2`, `M37-B2.1`, `M37-B2.2` | §1.3, §4.2 | `MultiCascadeDDGITests` | Verified |
| `C37-06` | Rect/Disk Area Light VSM shadow allocation (`VSMSoftArea`) & emitter-size-scaled PCSS/PCF penumbras | `M37-C1.1`, `M37-C2.2` | §1.4, §4.3 | `AreaShadowSSRAndLightingControlsTests` | Verified |
| `C37-07` | Roughness-Aware Stochastic Hi-Z SSR + Temporal-Spatial Variance Denoiser (`Roughness <= 0.45`) | `M37-C1.2`, `M37-C2.2` | §1.4, §4.3 | `AreaShadowSSRAndLightingControlsTests` | Verified |
| `C37-08` | Cooked `.ies` photometric profiles & Spot/Directional Light Cookies (Gobo) via `space9` | `M37-C2.1`, `M37-C2.2` | §1.5, §4.3 | `AreaShadowSSRAndLightingControlsTests`, `IESCookiesAndLightChannelsTests` | Verified |
| `C37-09` | 32-bit `LightChannelMask` filtering on lights and static/skeletal receivers (`0` extra Root DWORDs) | `M37-C2.1`, `M37-C2.2` | §1.5, §4.3 | `AreaShadowSSRAndLightingControlsTests`, `IESCookiesAndLightChannelsTests` | Verified |
| `C37-10` | **AgX** & **ACES 2.0** tonemapping, `32×32×32` 3D LUT Color Grading, White Balance, Lift/Gamma/Gain & Physical EV100 Exposure | `M37-D1.1`, `M37-D2.2` | §1.6, §4.4 | `CinemaColorAndPostProcessTests` | Verified |
| `C37-11` | **Bokeh Depth of Field** & **Per-Object Motion Blur** (reusing M26/M28 `Velocity` buffers) integrated with `RenderQualityPreset` | `M37-D1.2`, `M37-D2.2` | §1.6, §4.4 | `CinemaColorAndPostProcessTests` | Verified |
| `C37-12` | `.ies`/`.cube` `TextureCooker`, `ShaderPrewarmer`, `AssetLinter` `L001`–`L004`, Strict VFS Runtime & `1,000`-frame D3D12/Vulkan soak | `M37-D2.1`, `M37-D2.2` | §1.6, §4.4 | `CinemaColorAndPostProcessTests`, `ArchitectureBoundaryChecks` | Verified |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug -j 8 --target KiteEditor KitePhysicalAtmosphereAndCloudsTests KiteMultiCascadeDDGITests KiteAreaShadowSSRAndLightingControlsTests KiteCinemaColorAndPostProcessTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release -j 8 --target KiteEditor KitePhysicalAtmosphereAndCloudsTests KiteMultiCascadeDDGITests KiteAreaShadowSSRAndLightingControlsTests KiteCinemaColorAndPostProcessTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug -L cpu -j 8 --output-on-failure -R "PhysicalAtmosphereAndCloudsTests|MultiCascadeDDGITests|AreaShadowSSRAndLightingControlsTests|CinemaColorAndPostProcessTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug -L gpu -j 1 --output-on-failure -V -R "PhysicalAtmosphereAndCloudsTests|MultiCascadeDDGITests|AreaShadowSSRAndLightingControlsTests|CinemaColorAndPostProcessTests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L cpu -j 8 --output-on-failure -R "PhysicalAtmosphereAndCloudsTests|MultiCascadeDDGITests|AreaShadowSSRAndLightingControlsTests|CinemaColorAndPostProcessTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release -L gpu -j 1 --output-on-failure -V -R "PhysicalAtmosphereAndCloudsTests|MultiCascadeDDGITests|AreaShadowSSRAndLightingControlsTests|CinemaColorAndPostProcessTests"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m37-export-verify --configuration Release
```
