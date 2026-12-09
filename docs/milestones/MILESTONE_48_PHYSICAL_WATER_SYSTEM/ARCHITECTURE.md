# Milestone 48 — Physical Water System & `Plugins/Water` Architecture

- **Status:** **Completed & Verified** (`Phase 77.0`–`77.3` — `4` Release Waves / `8` Batches `M48-A0`..`M48-D2` / `16` Atomic Checkpoints `M48-A0.1`..`M48-D2.2`, covering `12` Canonical Requirements `C48-01`..`C48-12`; see [`M48_CLOSURE_REPORT.md`](../../reviews/M48_CLOSURE_REPORT.md)).
- **Baseline:** Built atop KiteEngine's post-M47 engine stack: [**M29B RenderGraph v2 & `AsyncComputeQueue`**](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md), [**M29D Double Physics (`RVec3`)**](../MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/ARCHITECTURE.md), [**M32 Unified `EngineWind` (`b12, space0`)**](../MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md), [**M36B Reversed-Z & `RenderFrameBlackboard`**](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/ARCHITECTURE.md), [**M39 VFX 2.0**](../MILESTONE_39_VFX_SYSTEM_2_0/ARCHITECTURE.md), [**M41 Plugin Editor UI Platform (`EditorPanelServiceId = 12`)**](../MILESTONE_41_PLUGIN_EDITOR_UI_AND_TOOL_MODES/ARCHITECTURE.md), [**M42 Spline `WaterRibbon`**](../MILESTONE_42_SPLINE_SYSTEM_2_0/ARCHITECTURE.md), [**M43 Infinite Terrain & `TranslationD` LWC**](../MILESTONE_43_TERRAIN_2_0_AND_INFINITE_WORLD/ARCHITECTURE.md), [**M46 Sunlight & SkyAtmosphere 2.0**](../MILESTONE_46_SUNLIGHT_AND_SKY_ATMOSPHERE_2_0/ARCHITECTURE.md), and optional [**M47 Hardware `RayQuery`**](../MILESTONE_47_HARDWARE_RAY_TRACING/ARCHITECTURE.md).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Source-Grounded Readiness Audit & Gap Summary

Auditing KiteEngine's current codebase (`Engine/SceneRendering`, `Engine/Asset`, `Engine/PluginSDK`, `Plugins/Spline`, and `Plugins/Terrain`) establishes a strong foundation alongside **5 concrete architectural gaps** that must be solved to achieve a Red Dead Redemption 2-grade physical water system:

### Existing Seams Ready to Reuse
1. **Reversed-Z, LWC & `RenderGraph` v2:** [`KiteDepthCommon.hlsli`](../../../Engine/Resources/Shaders/KiteDepthCommon.hlsli) and `ViewOriginD` camera-relative extraction ([`RenderWorld.hpp`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp#L896-L899)) eliminate depth Z-fighting and transform jitter across multi-kilometer oceans and rivers. [`RenderTransientGraph`](../../../Engine/Renderer/include/Kite/RenderTransientGraph.hpp) and `AsyncComputeQueue` allow wave/ripple simulation and aliasing without heap churn.
2. **Optical Refraction & Absorption Kernel:** [`SurfaceLightingCommon.hlsli`](../../../Engine/Resources/Shaders/SurfaceLightingCommon.hlsli#L1263-L1349) (`KiteEvaluateScreenRefraction`, `EvaluateBeerLambertTransmittance`, `KiteNearestRefractedDepth`, `KiteRefractedBackground`) and [`TransparentAndRefractionPass.cpp`](../../../Engine/SceneRendering/src/Passes/TransparentAndRefractionPass.cpp) already implement Beer-Lambert absorption, foreground leak prevention, and Froxel/Aerial Perspective compensation.
3. **Wind, Atmosphere, GI & Reflection Capture Seams:** [`WindCommon.hlsli`](../../../Engine/Resources/Shaders/WindCommon.hlsli) (`EngineWind` `b12, space0`) couples CPU and GPU wind; [`PhysicalAtmospherePass`](../../../Engine/SceneRendering/src/Passes/PhysicalAtmospherePass.hpp) supplies `SkyViewLUT`/`DynamicSkyIBL`; [`CaptureCoordinator`](../../../Engine/SceneRendering/src/Passes/CaptureCoordinator.hpp) + [`PlanarReflectionPass`](../../../Engine/SceneRendering/src/Passes/PlanarReflectionPass.hpp) manage planar captures; [`ScreenSpaceReflectionPass`](../../../Engine/SceneRendering/src/Passes/ScreenSpaceReflectionPass.hpp) + [`HiZGenerationPass`](../../../Engine/SceneRendering/src/Passes/HiZGenerationPass.hpp) provide Hi-Z pyramids; and [`RayTracingCommon.hlsli`](../../../Engine/Resources/Shaders/RayTracingCommon.hlsli) provides SM `6_6` inline `RayQuery`.
4. **Physics Force Application & River Prototype:** [`Physics.hpp`](../../../Engine/PluginSDK/include/Kite/SDK/Physics.hpp#L118) already exposes `AddForceAtPosition` for torque-accurate buoyancy, and `Plugins/Spline` ships [`NativeWaterRibbon`](../../../Plugins/Spline/Runtime/include/KiteSpline/SplineWaterRibbon.hpp) (`WaterFlow` debug lines, Jolt trigger sensor, `NavAreaId::Water`, and `TerrainSplineCarver`).

### Critical Gaps Owned by M48
1. **Water Receives Zero SSR, Planar, or RT Reflections (`C48-05`):**
   - [`RenderFeature_VisibilityAndLighting.cpp`](../../../Engine/SceneRendering/src/RenderFeature_VisibilityAndLighting.cpp#L719-L737) runs `RayTracedReflectionPass` / `SSRPass` and `PlanarReflectionPass` during `LightingAndReflections` **before** [`TransparentAndRefractionPass`](../../../Engine/SceneRendering/src/RenderFeature_AtmosphereAndPost.cpp#L439-L443), reading only opaque `SceneDepth`, `OpaqueSceneNormal`, and `ReflectionEnvironment`. Consequently, transparent water surfaces only sample Sky IBL (`u_PrefilterMap`) and 4 local `ReflectionProbes`.
   - *Resolution:* Introduce a dedicated `WaterFeature` (`IRenderFeature`) executing a dedicated `WaterReflectionPass` (wave-distorted Planar capture, Water Hi-Z SSR, or M47 `RayQuery` reflections) right before `WaterRenderPass`.
2. **`CopyRefraction` Depth Snapshot Gap & Node Restrictions (`C48-05`, `C48-06`):**
   - [`RHISceneRendererPasses_RouteAndTargets.cpp`](../../../Engine/SceneRendering/src/RHISceneRendererPasses_RouteAndTargets.cpp#L159-L189) only sets `CopyRefraction = true` when `UsesRefraction` (or `RefractionEnabled`) is true—meaning materials reading `SceneDepth` solely for shoreline fade/absorption bind `CascadeShadowSRV` or `DefaultWhiteTexture` to `u_OpaqueSceneDepth` ([`SceneDrawListBuilder_SortAndPrepare.cpp`](../../../Engine/SceneRendering/src/Passes/SceneDrawListBuilder_SortAndPrepare.cpp#L670-L671)).
   - [`WaterRibbonSurface`](../../../Engine/Asset/src/BuiltinMaterialLowerings.cpp#L918-L958) relies on static baked `VertexColor` depth, lacks WPO/Tessellation support ([`MaterialGraphHLSL.cpp`](../../../Engine/Asset/src/MaterialGraphHLSL.cpp#L238-L249), [`L381`](../../../Engine/Asset/src/MaterialGraphHLSL.cpp#L381-L392)), and all `Transparent` draws mark `IsReactive = true` indiscriminately ([`SceneDrawListBuilder_SortAndPrepare.cpp`](../../../Engine/SceneRendering/src/Passes/SceneDrawListBuilder_SortAndPrepare.cpp#L135)).
   - *Resolution:* Trigger `OpaqueSceneColor`/`OpaqueSceneDepth` copy whenever water bodies or `UsesSceneDepth` graphs are active, implement dedicated `WaterSurface.hlsl` + `WaterCommon.hlsli` with dynamic `WaterDepth` + dual-time WPO motion vectors + calibrated TAA reactive weights, and write water depth after the opaque snapshot so splashes/boats clip correctly.
3. **No Adaptive Ocean/Lake Mesh or Transparent Tessellation (`C48-04`):**
   - [`VisBufferTessellateDice.hlsl`](../../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl) is restricted to opaque `VisBuffer64`, and [`SplineWaterRibbon.cpp`](../../../Plugins/Spline/Runtime/src/SplineWaterRibbon.cpp#L146-L148) builds fixed `rows <= 2048 × 5` grids unsuitable for infinite oceans or large lakes.
   - *Resolution:* Build a camera-centered LWC Concentric Ocean Clipmap with distance geomorphing, boundary-refined Lake basins coupled to `Plugins/Terrain` carving, and curvature-adaptive flow-aligned River ribbons.
4. **No Interactive Shallow-Water Ripples, Caustics, Wetness, or Underwater Pass (`C48-07`–`C48-09`):**
   - Engine lacks an `AsyncCompute` shallow-water wave/wake grid (`WaterWakeMap`), cascaded FFT ocean waves, submerged caustics projection, shoreline/character wetness coupling, and underwater optics (Beer-Lambert underwater fog, half-submerged lens split, crepuscular rays, Snell's window).
5. **Single-Point Buoyancy & Missing Shared Water Query ABI (`C48-02`, `C48-03`):**
   - [`SplineRuntimeJunctionAndWater.cpp`](../../../Plugins/Spline/Runtime/src/SplineRuntimeJunctionAndWater.cpp#L210-L271) estimates volume from `Scale` and calls `AddForce` at the entity origin without torque, Ocean/Lake coverage, or a unified `WorldQueryService` water query for Scripts, Character/Vehicle movement, VFX, and Audio.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json` v3.0.0)

| Layer | Module(s) | Owns in M48 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData`, `PluginSDK` | `MemoryDomain::WaterSimulation` & `WaterClipmap`; [`SceneExtension.hpp`](../../../Engine/SceneData/include/Kite/SceneExtension.hpp) `ExtractWaterBodies` & `ExtractWaterWakeStamps`; [`WorldQuery.hpp`](../../../Engine/PluginSDK/include/Kite/SDK/WorldQuery.hpp) `kWorldQueryServiceV4Size` (`SampleWaterSurfaceD`, `BatchSampleWaterSurfaceD`, `RegisterWaterSurfaceProviderD`); [`WorldPluginContracts.hpp`](../../../Engine/PluginSDK/include/Kite/Contracts/WorldPluginContracts.hpp) `kWaterSurfaceInterfaceV1` & `world.water.modified`. | `Engine/SceneRendering`, `Engine/RHI`, `Engine/Renderer`, `.hlsl`, `<imgui.h>`, `<Jolt/>`, `<entt/>` |
| **Level 2** | `Renderer`, `Asset`, `MaterialGraphCompiler` | `RenderWaterBody`, `RenderWaterWakeStamp`, `RenderWaterQualitySettings` in [`RenderWorld.hpp`](../../../Engine/Renderer/include/Kite/RenderWorld.hpp) & [`SceneRenderSettings.hpp`](../../../Engine/Renderer/include/Kite/SceneRenderSettings.hpp); trivially destructible `BlackboardWater` in [`RenderFrameBlackboard.hpp`](../../../Engine/Renderer/include/Kite/RenderFrameBlackboard.hpp); `WaterDebugViewMode`; `WaterQualityTier` in [`RenderQualityPreset.hpp`](../../../Engine/Renderer/include/Kite/RenderQualityPreset.hpp); optional `WaterSurface` WPO/Displacement unblocking. | `Scene`, `SceneRendering`, `<imgui.h>`, `Plugins/*` |
| **Level 3** | `Scene`, `PhysicsDebug` | Script `ScriptableEntity` ABI v5 `SampleWaterSurface` wrapper; `SceneAudioBridge` flow-intensity & underwater low-pass hooks; zero-alloc water-crossing `SceneEventBus` dispatch. | `SceneRendering`, `Plugins/*`, `<imgui.h>` |
| **Level 4 (Plugins)** | `Plugins/Water` *(new)*, `Plugins/Spline`, `Plugins/Terrain`, `Plugins/Foliage`, `Plugins/Vehicle` | `WaterRuntime` & `WaterEditor` (`<= 1,000`L/TU): `kite.water/Ocean`, `Lake`, `WaterVolume`, `Buoyancy`, `WakeEmitter`; `WaterWaveSolver` (CPU–GPU Gerstner parity); `WaterSpatialIndex` (`River > Lake > Ocean`); multi-pontoon `AddForceAtPosition` buoyancy + hull drag; clipmap/lake mesh builders; `WaterRibbon` query unification; optional `PluginBus` terrain carve & foliage exclusion. | Private `Engine/*` headers, `RHI`, `SceneRendering`, `<imgui.h>`, `<Jolt/>`, `<entt/>` |
| **Level 4 (Render)** | `Engine/SceneRendering`, `Engine/Resources/Shaders` | `WaterFeature` (`IRenderFeature`): `WaterSimulationPass` (`AsyncComputeQueue` cascaded FFT + 2D SWE `WaterWakeMap`), `WaterCausticsPass`, `WaterReflectionPass` (Planar wave-distort / Water Hi-Z SSR / M47 `RayQuery`), `WaterRenderPass` (`WaterSurface.hlsl`), `UnderwaterPass` (half-submerged split + Snell's window), `WaterDebugView` (`<= 64` DWORDs, `<= 1,000`L/TU). | `<imgui.h>`, `Editor`, private `Plugins/Water` internals |
| **Level 5** | `PluginServices`, `Cooker`, `Editor`, `Tests` | `WorldQueryService` water routing (`0` steady allocs); `WaterCooker` / `ProjectCooker`, `ShaderPrewarmer` M48 coverage, `AssetLinter` `W007`–`W010`; `WaterEditor` Activity Rail drawer (`EditorPanelServiceId = 12`) & Viewport tools (`EditorViewportToolServiceId = 8`); `KiteM48*Tests` & `verify_runtime_export.py`. | `Cooker` excludes `Scene`, `SceneRendering`, `Editor` |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    subgraph AuthoringAndSim ["Plugins/Water + Plugins/Spline + WorldQueryService (CPU, LWC)"]
        BODIES["Ocean (Global LWC) / Lake (Closed Basin) / River (WaterRibbon)"]
        WAVE_CPU["WaterWaveSolver (Gerstner + Flow + WindCB Parity)"]
        BUOY["BuoyancyComponent (Multi-Pontoon -> AddForceAtPosition)"]
        WQS["SDK::WorldQueryService (SampleWaterSurfaceD / Batch)"]
        WAKE_CPU["WakeEmitter + Boat/Character/VFX/Vehicle Collisions"]
    end

    subgraph Extraction ["SceneExtraction -> RenderWorld (ViewOriginD LWC Rebase)"]
        EXT_W["RenderWaterBody[] + RenderWaterWakeStamp[]"]
    end

    subgraph GPU_Async ["AsyncComputeQueue (WaterSimulationPass)"]
        FFT["WaterFFTSpectrumCS (Cascaded Displacement + Normal/Jacobian)"]
        SWE["WaterShallowWaveCS (512x512 RG16F Ping-Pong SWE Ripples + Turbidity)"]
    end

    subgraph GPU_Graphics ["Graphics Queue (WaterFeature : IRenderFeature)"]
        OPQ["1. Opaque VisBuffer / Forward+"]
        CAUS["2. WaterCausticsPass (Submerged Terrain/Meshes + VSM Shadow)"]
        COPY["3. Backdrop Copy (OpaqueSceneColor + OpaqueSceneDepth)"]
        REFL["4. WaterReflectionPass (Planar Wave-Distort / Hi-Z SSR / M47 RayQuery)"]
        WAT["5. WaterRenderPass (Beer-Lambert, Turbidity, SSS, Foam, DepthWrite, Motion/Reactive)"]
        VFX["6. TransparentAndRefraction + VFXTranslucent (Splashes/Glass Depth-Tested)"]
        UW["7. UnderwaterPass (Half-Submerged Split, Volumetric Absorption, Snell's Window)"]
        POST["8. PostProcessPass (TAA, Bloom, AgX/ACES2.0)"]
    end

    BODIES --> WQS
    WAVE_CPU --> WQS
    WQS --> BUOY
    BODIES --> EXT_W
    WAKE_CPU --> EXT_W
    EXT_W --> FFT
    EXT_W --> SWE
    OPQ --> CAUS --> COPY --> REFL --> WAT
    FFT --> WAT
    SWE --> WAT
    WAT --> VFX --> UW --> POST
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.6`)

### 4.1 Unified Water Bodies, Priority Arbitration & CPU–GPU Wave Parity (`M48-A0`, `M48-A1`)
- **Priority Hierarchy (`River > Lake > Ocean`):** `WaterSpatialIndex` evaluates world `(double x, double z)` coordinates in double precision (`TranslationD` / `SeaLevelY` / `ElevationY`), returning smooth cross-fade transitions at river mouths and lake outlets.
- **Deterministic Base Wave Spectrum:** Both CPU (`WaterWaveSolver`) and GPU (`WaterCommon.hlsli`) evaluate the same Gerstner wave octaves parameterized by `EngineWind` (`cbuffer EngineWind : register(b12, space0)`) and `SceneTime`. High/Ultra adds non-colliding GPU FFT micro-detail (`WaterFFTSpectrumCS`) and SWE ripples (`WaterShallowWaveCS`) layered atop the Gerstner base height.
- **Multi-Pontoon Hydrodynamics:** `BuoyancyComponent` samples `N` local pontoons via `BatchSampleWaterSurfaceD` during `Phase::FixedControls`, computing spherical-cap submerged fraction, Archimedes upward lift, keel-aligned hydrodynamic drag, wave-slope torque via `PhysicsService::AddForceAtPosition`, and emitting velocity-scaled `WakeEmitter` impulses back into `WaterWakeMap`.

### 4.2 Adaptive Geometry & LWC Concentric Ocean Clipmap (`M48-B1`)
- **Ocean Clipmap:** Camera-centered concentric grid rings anchored to snapped `(ViewOriginD.x, ViewOriginD.z)` grid quanta (`ringSize = baseGrid * 2^ring`), using smooth vertex geomorphing at ring boundaries so vertex density concentrates around the camera (`~0.15 m` spacing near camera) while extending seamlessly to the atmospheric horizon (`>= 32 km`) in Reversed-Z.
- **Lakes & Flow Rivers:** Lakes triangulate closed splines with shoreline edge density refinement and invoke `Plugins/Terrain` basin carving via `PluginBusServiceId = 10`; Rivers reuse `WaterRibbon` with curvature-adaptive tessellation, bank-distance attributes, and dual-phase UV flow advection (`frac(time)` cross-fade) avoiding texture stretch around sharp bends.

### 4.3 Reflection Arbitration & `WaterRenderPass` ABI (`M48-B1`–`B2`)
- **Strict `<= 64`-DWORD Root Signatures:** Dedicated `WaterRenderPass` and `WaterReflectionPass` respect `space0`–`space9` ownership (`ValidateM23PipelineRootSignature` compliant) and dual-compile to DXIL (`SM 6_0` / `lib_6_6` for RT) and SPIR-V (`Vulkan 1.3`).
- **3-Tier Reflection Resolution (Executed Before `WaterRenderPass`):**
  1. *Planar Wave-Distort:* Reuses `CaptureCoordinator` planar capture (`0.5×` res) on primary flat Lake/Ocean reflectors, sampling `PlanarColor` directly inside `WaterSurface.hlsl` with wave-normal UV distortion and edge/roughness fade.
  2. *Water Hi-Z SSR:* Dedicated screen-space raymarch against `HiZGenerationPass` + `OpaqueSceneColor`, falling back smoothly to M46 `SkyViewLUT` / `DynamicSkyIBL` + `ReflectionProbes`.
  3. *M47 Hardware `RayQuery` (`ActiveM16RT`):* Optional SM `6_6` compute reflection trace from `WaterWorldPos` along `reflect(-V, waveNormal)` against `g_SceneTLAS` + `SkyViewLUT` miss + lightweight spatial variance filter.
- **Depth Ordering & TAA Stability:** After `OpaqueSceneColor`/`OpaqueSceneDepth` snapshot (`CopyRefraction` fixed for both `UsesRefraction` and `UsesSceneDepth`/Water), `WaterRenderPass` writes depth (`DepthWrite = true`) so subsequent `VFXTranslucentPass` splashes, boats, and above-water glass depth-test cleanly against dynamic waves. Dual-time (`u_Time`, `u_PrevTime`) WPO outputs accurate screen velocity and tuned `ReactiveMask` weights.

### 4.4 `AsyncCompute` Shallow-Water Ripples (`WaterWakeMap`) & FFT Ocean (`M48-C1`)
- **`WaterShallowWaveCS.hlsl` (`RG16_FLOAT` / `RGBA16_FLOAT`, `512×512`):** Rolling world-locked grid around camera (`ViewOriginD`), executing damped 2D wave propagation (`h_next = 2*h - h_prev + c^2 * laplacian(h) - damping * v`) with obstacle/shoreline boundary reflection mask (from Terrain/Static depth bounds), wake impulse injection (`RenderWaterWakeStamp`), and accumulated sediment turbidity channel for muddy disturbance trails.
- **`WaterFFTSpectrumCS.hlsl`:** Stockham/Butterfly compute FFT on `AsyncComputeQueue` (with `Graphics` fallback when `EnableAsyncCompute == false`), outputting cascaded `Displacement` and `NormalJacobian` textures for swell + capillary waves + crest folding foam.

### 4.5 Caustics, Wetness, VFX/Audio Coupling & `UnderwaterPass` (`M48-C1`–`C2`)
- **Caustics & Wetness:** `WaterCausticsPass` runs before backdrop copy, projecting dual-layer animated caustics along `SunDirection` onto opaque pixels below `waterHeight` modulated by VSM/CSM sun shadows and water turbidity. Shoreline/actor wetness exposes wave run-up height and `MF_WetnessPuddle`-compatible wetness parameters.
- **Underwater Split-Line & Optics (`UnderwaterPass.hlsl`):** Computes exact water-surface intersection against camera near plane and water depth buffer to render half-submerged lenses cleanly; applies depth-based Beer-Lambert underwater fog, turbidity scattering, VSM/Cloud underwater god-rays, subtle refraction wobble, and **Snell's Window** total internal reflection above the critical angle (~48.6°).

### 4.6 Error Handling, Fallbacks & Resource Budgets
| Failure / Edge Case | Required Behavior |
|---|---|
| Adapter lacks `AsyncCompute` (`EnableAsyncCompute == false`) | `WaterSimulationPass` executes cleanly on `Graphics` queue through `RenderGraph` barrier scheduling with `0` visual loss. |
| Hardware lacks `Tier >= 2` `RayQuery` or RT disabled | `WaterReflectionPass` falls back seamlessly from `RTReflection` -> `Planar + Water Hi-Z SSR` -> `SkyViewLUT / ReflectionProbes`. |
| `Texture` or `WaterWakeMap` disabled on `Low` preset | `WaterQualityTier::Low` skips FFT and SWE simulation, falling back to analytic Gerstner waves + Sky IBL + simplified shoreline alpha. |
| Camera cut, resize (`0x0`), or `DEVICE_LOST` epoch change | `WaterWakeMap`, FFT history, and reflection histories reset/reallocate cleanly behind `RHICompletionToken` / `DeviceEpoch` guards with `0` `[NRI Error]`. |
| `Plugins/Terrain` or `Plugins/Spline` unloaded | `Plugins/Water` operates standalone (Ocean & Lake) via optional `PluginBusServiceId = 10` checks without crash or hard link dependency. |

---

## 5. Explicit Non-Goals
- No full 3D Navier-Stokes / SPH particle fluid simulation for entire oceans or rivers (interactive dynamics use bounded 2D Shallow-Water heightfield + M39 GPU VFX particles for splashes/spray).
- No raw `<imgui.h>`, `<Jolt/>`, `<entt/>`, or private `Engine/*` header exposure inside `Plugins/Water` or `PluginSDK` (`0` violations under `scripts/check_architecture.py`).
- No per-TU file sizes exceeding `1,000` lines across `Plugins/Water`, `Engine/SceneRendering`, `Engine/PluginServices`, or `Engine/Cooker`.
