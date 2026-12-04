# Milestone 32 — Unified Deterministic Wind & `Plugins/Weather` Foundation Architecture

**Status:** **Implemented / Verified** (`Phase 61.0`–`61.2` — `2` Release Waves / `4` Batches `M32-A0`..`M32-B2` / `10` Atomic Checkpoints `M32-A0.1`..`M32-B2.2b`, covering `6` Canonical Requirements `C32-01`..`C32-06`, mapped from historical `M25-04`; see [`M32_CLOSURE_REPORT.md`](../../reviews/M32_CLOSURE_REPORT.md)).  
**Baseline:** Post-M20/M24/M25/M26(`E1.1`)/M27/M31 codebase — M20 VFX [`ParticleForceField::DirectionalWind`](../../../Engine/VFX/include/Kite/ParticleForceField.hpp#L43) + GPU compute simulation ([`VFXGpuUberCS.hlsl`](../../../Engine/Resources/Shaders/VFXGpuUberCS.hlsl)) + [`VFXHlslGenerator`](../../../Engine/VFX/src/VFXHlslGenerator.cpp) / [`VFXProgramIR`](../../../Engine/VFX/include/Kite/VFXProgramIR.hpp), M16/M26 `MaterialGraph` + [`MaterialSurfaceShader`](../../../Engine/Renderer/src/MaterialSurfaceShader.cpp) (`b0..b11, space0`, D3D12 64-DWORD & [`MaterialGraphLayout.cpp`](../../../Engine/MaterialGraphCompiler/src/MaterialGraphLayout.cpp#L227) 7-set bounds), **landed M26 `PBRMasterOutput::WorldPositionOffset` (`M26-B2.2`)** with `MaxWPOExtent`, [`VisBufferRasterWPO.hlsl`](../../../Engine/Resources/Shaders/VisBufferRasterWPO.hlsl), [`VisBufferMeshShaderWPO.hlsl`](../../../Engine/Resources/Shaders/VisBufferMeshShaderWPO.hlsl), and dual-time (`t`, `t-1`) [`VisMaterialGraphEvaluate.hlsl`](../../../Engine/Resources/Shaders/VisMaterialGraphEvaluate.hlsl), M24 100% RHI-native D3D12/Vulkan + [`ViewportDebugDrawSettings`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp), M25 `PropertyReflection` (`ReflectedComponentCodec`) + dense Batch C-ABI `PluginServices`, M27 [`RigidBody3D`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp#L79), and completed M31 (`SDK::NavigationServiceId = 5`).  
**Scheduling & Handoffs:** Scheduled in Era 5 cleanly in parallel with remaining M26 Wave 4–5 on `main` (all WPO & `MaxWPOExtent` contracts are already landed, and M32 touches zero M26 streaming/linter/Nanite-visualizer files) and exposes `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`) directly for **`Plugins/Weather`**.  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Alignment & Resolved Codebase Contracts

Auditing Milestone 32 against [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and the live codebase resolves **6 concrete engineering contracts**:

1. **Shared `WindCommon.hlsli` Register ABI (`b12, space0`), All 4 Material/WPO Templates & Dual-Time Motion Vectors (`C32-02`):**
   - [`MaterialSurfaceShader.cpp`](../../../Engine/Renderer/src/MaterialSurfaceShader.cpp) and [`MaterialGraphLayout.cpp`](../../../Engine/MaterialGraphCompiler/src/MaterialGraphLayout.cpp) currently reserve `b0..b11, space0`, leaving **`b12, space0`** completely free across all Forward, VisBuffer WPO, Stage-1 MaterialEvaluate, and VFX pipelines under D3D12's **64-DWORD Root Signature** and **7-Descriptor-Set** limits.
   - M32 places **`cbuffer EngineWind : register(b12, space0)`** (`RenderWindEnvironment`, `1,072 B`, 16-byte aligned) and analytic `KiteSampleEngineWind(float3 worldPos, float evalTime)` inside **`Engine/Resources/Shaders/WindCommon.hlsli`**, included uniformly across **all 4 material/WPO shader templates** ([`MaterialSurface.hlsl`](../../../Engine/Resources/Shaders/MaterialSurface.hlsl), [`VisBufferRasterWPO.hlsl`](../../../Engine/Resources/Shaders/VisBufferRasterWPO.hlsl), [`VisBufferMeshShaderWPO.hlsl`](../../../Engine/Resources/Shaders/VisBufferMeshShaderWPO.hlsl), and [`VisMaterialGraphEvaluate.hlsl`](../../../Engine/Resources/Shaders/VisMaterialGraphEvaluate.hlsl)) as well as GPU VFX compute.
   - *Root Signature Accounting:* `MaterialSurface.hlsl` binds `b12, space0` inside its existing `space0` constant-buffer set (`0` extra sets); [`VisibilityBufferPass.cpp`](../../../Engine/SceneRendering/src/VisibilityBufferPass.cpp#L291-L535) (WPO Raster, WPO Mesh, Stage-1 `VisMaterialEvaluate`) and [`VFXSimulationPass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXSimulationPass.cpp#L103-L135) bind 1 additional Root CBV Descriptor at `b12, space0` (**`+2` Root DWORDs**, keeping Stage-1 `VisMaterialEvaluate` at `14 / 64` DWORDs and `VFXSimulationPass` well under limit).
   - *Dual-Time (`t` vs `t-1`) Motion Vector Invariant:* [`VisMaterialGraphEvaluate.hlsl`](../../../Engine/Resources/Shaders/VisMaterialGraphEvaluate.hlsl#L419-L558) evaluates `KiteEvaluateWPO(wpoIn, u_ResolveTimeParams.x, ...)` at `t` and `KiteEvaluateWPO(prevWpoIn, u_ResolveTimeParams.y, ...)` at `t-1`. Inside `KiteEvaluateWPO`, [`MaterialGraphHLSL.cpp`](../../../Engine/Asset/src/MaterialGraphHLSL.cpp#L579) sets `float g_KiteGraphTime = time;`. Therefore `BuiltinMaterialLowerings.cpp` MUST lower `SceneWind` to **`KiteSampleEngineWind(g_KiteGraphWorldPos, g_KiteGraphTime)`** (never `u_EngineWindSimTime` directly!) so temporal motion vectors on wind-animated foliage match exact frame-to-frame WPO displacement with zero TAA ghosting.

2. **GPU VFX Codegen (`VFXHlslGenerator.cpp`), Opt-In `FollowSceneWind` & `VFXRoutePolicy` Parity (`C32-03`):**
   - [`VFXSimulationPass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXSimulationPass.cpp) and [`VFXHlslGenerator.cpp`](../../../Engine/VFX/src/VFXHlslGenerator.cpp#L318) generate the GPU compute layout (`b0, space0` + `u0..u7, space1` + `t0, space2`). M32 adds Root CBV `b12, space0` (`EngineWind`, `+2` Root DWORDs) cleanly across both `VFXGpuUberCS.hlsl` and `VFXHlslGenerator.cpp` (preserving `VFXProgramIR` / `VFXCompileQueue` layout parity).
   - Add opt-in `bool FollowSceneWind = false;` (default `false` for backward compatibility) to [`ParticleEmitterConfig`](../../../Engine/VFX/include/Kite/ParticleEmitter.hpp#L164-L167), wire its YAML serialization in [`ParticleEffectSerializer.cpp`](../../../Engine/VFX/src/ParticleEffectSerializer.cpp) / [`ParticleEmitter.cpp`](../../../Engine/VFX/src/ParticleEmitter.cpp), and pack it as a flag bit in `VFXGpuUberParams`. Setting `FollowSceneWind = true` keeps emitters GPU-eligible in [`VFXRoutePolicy.cpp`](../../../Engine/VFX/src/VFXRoutePolicy.cpp#L48) without forcing CPU fallback.

3. **Dual-Timebase Determinism & Physics Relative Drag + M22 Dormancy/Sleep Guard (`C32-01`, `C32-04`):**
   - Simulation consumers (CPU VFX, Physics drag, Scripts) evaluate `WindField::Sample(worldPos, simTimeSeconds)` using monotonic deterministic `TickIndex * FixedDt` (zero wall-clock, zero `rand()`).
   - `SceneExtraction` packs `CommittedSimTime + interpolationAlpha * FixedDt` into `RenderWorld::Wind` so high-FPS rendering (`120–240 Hz`) animates WPO foliage and GPU particles smoothly without 60 Hz stutter.
   - [`RigidBody3D`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp#L79) adds opt-in M25-reflected `float WindDragCoefficient = 0.0f;` applied via `ScenePhysicsBridge` in `FixedControls` (post-scripts/weather override, pre-`PhysicsScene::Step`) using aerodynamic relative velocity **`F = WindDragCoefficient * (v_wind - v_body)`** (capped cleanly by impulse/force bounds). Forces apply ONLY to active, non-dormant (`!scene.IsSimulationDormant`) `BodyMotionType::Dynamic` bodies, and avoid waking sleeping Jolt bodies unless effective force exceeds a wake threshold.

4. **Concrete `SceneAudioBridge` Wind Contract & Tier-1 `PureReflected` ECS Layout (`C32-01`, `C32-04`):**
   - Use `uint32_t` fields on `WindZoneComponent` (`Shape`, `Mode`, `Falloff`) matching M31's Tier-1 pattern (`NavModifierVolumeComponent`/`NavAgentComponent`) so M25 `TypeDescriptor` + `ReflectedComponentCodec<T>` handles Scene YAML, PropertyTree, Prefab Variants, `Scene::Copy`, Undo/Redo, and auto Inspector automatically with zero boilerplate.
   - Define explicit runtime Audio integration in [`AudioComponents.hpp`](../../../Engine/Scene/include/Kite/AudioComponents.hpp) and [`SceneAudioBridge.cpp`](../../../Engine/Scene/src/SceneAudioBridge.cpp): add `SceneAudioBridge::GetListenerWindSpeed(const Scene&)` plus opt-in M25-reflected `float WindVolumeScale = 0.0f;` and `float WindPitchScale = 0.0f;` on `AudioSourceComponent` to modulate ambient sound gain/pitch deterministically by local listener wind speed.

5. **Safe Default-Off `ShowWindFieldGrid` Debug Overlay (`C32-04`):**
   - Because [`ViewportDebugDrawSettings::IsChannelEnabled`](../../../Engine/Renderer/include/Kite/ViewportDebugDrawSettings.hpp#L43-L54) defaults unregistered keys to `true`, M32 adds `bool ShowWindFieldGrid = false;`, explicitly initializes `CustomChannels["WindFieldGrid"] = false` (default & `Disabled()`), includes it in `HasAnyOverlayEnabled()`, adds `IsWindChannelEnabled(...)`, and wires the `"Wind Field Grid"` checkbox in [`ViewportController.cpp`](../../../Editor/src/Services/ViewportController.cpp) (zero wind headers inside `Engine/Renderer`).

6. **True SoA Batch `SDK::EnvironmentServiceId = 6`, Scene Isolation & Teardown Barriers (`C32-05`):**
   - Expose POD, zero-STL, `StructSize`-tiered `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`) with single-query ops (`SampleWind`, `SetWeatherWindOverride`, `ClearWeatherWindOverride`) AND zero-alloc **`BatchSampleWind`** (`count` world-space `xyz` positions -> flat `xyz` wind velocities) tested under `KitePluginBatchTests` with `g_TrackAllocs == true` (`0` heap allocations).
   - Scope weather wind overrides strictly per-scene (`SceneId`), never leaking across Edit ↔ Play snapshots, and clear overrides automatically by owner on `PluginServiceSession::State::StopOwner` and on `Scene::OnRuntimeStop`.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M32 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | Uses deterministic fixed-tick helpers and M25 `PropertyReflection` (`TypeDescriptor`); zero GPU/wind logic. | `Renderer`, `Scene`, `Editor` |
| **Level 2** | `Asset`, `Renderer`, `VFX`, `MaterialGraphCompiler` (`OBJECT`) | **`Asset`:** `SceneWind` node definition (`BuiltinMaterialNodes.cpp`) & `KiteSampleEngineWind(g_KiteGraphWorldPos, g_KiteGraphTime)` lowering (`BuiltinMaterialLowerings.cpp`). **`Renderer`:** `WindRenderTypes.hpp` (`RenderWindZoneGPU`, `RenderWindEnvironment`), `RenderWorld::Wind`, `MaterialSurfaceShader.cpp` `EngineWind` (`b12, space0`) whitelist. **`MaterialGraphCompiler`:** `MaterialGraphLayout.cpp` fixed/bindless/M26-compute validation (`< 64` DWORDs, `<= 7` sets). **`VFX`:** `FollowSceneWind`, `VFXRoutePolicy` update, `VFXHlslGenerator.cpp` & `VFXProgramIR` `b12, space0` wind binding parity. | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor` |
| **Level 3** | `Scene` (`OBJECT`) | `WindComponents.hpp` (`GlobalWindComponent`, `WindZoneComponent`), deterministic `WindField` evaluator (with scene/owner-scoped weather overrides), `RigidBody3D::WindDragCoefficient`, `AudioSourceComponent::{WindVolumeScale, WindPitchScale}`, M25 `TypeDescriptor` + `ReflectedComponentCodec`, `SceneVFXSystem` -> `ParticleForceFieldManager`, `ScenePhysicsBridge` relative drag (Dormancy/sleep guarded), `SceneAudioBridge::GetListenerWindSpeed` & modulation, non-virtual `KITE_API` `ScriptableEntity::SampleWind` (`ABI v5`). | `<imgui.h>`, `Editor`, `SceneRendering`, `RHISceneRenderer.hpp` |
| **Level 4** | `SceneRendering` (`OBJECT`) | `SceneExtraction` packing `RenderWorld::Wind` (with `interpolationAlpha` timebase), binding `EngineWind` (`b12, space0`) across `ForwardOpaquePass`/`CustomMaterialProgram`, `VisibilityBufferPass` (`VisBufferRasterWPO`/`VisBufferMeshShaderWPO`/`VisMaterialEvaluate`), and `VFXSimulationPass`, plus `ShowWindFieldGrid` debug vector lines via `RenderWorld::DebugLines`. | `<imgui.h>`, `Editor` |
| **Level 5** | `PluginSDK`, `PluginServices`, `Cooker`, `UI`, `Editor`, `Tests` | **`PluginSDK` & `PluginServices`:** POD `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`, zero-alloc `BatchSampleWind`, owner teardown). **`Cooker`:** `ShaderPrewarmer` coverage for `SceneWind` MaterialGraph (Forward + M26 WPO/Compute) & VFX compute shaders. **`UI` & `Editor`:** Reflected Inspector (`GlobalWindComponent`, `WindZoneComponent`, `RigidBody3D::WindDragCoefficient`, `AudioSourceComponent`) + `ViewportController` `ShowWindFieldGrid` toggle (default off). **`Tests`:** `KiteWindFieldTests`, `KiteReflectionAndSerializationTests`, `KitePluginBatchTests`. | `RHISceneRenderer.hpp` |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    WindComp["GlobalWindComponent + WindZoneComponent"] --> WindEval["WindField::Sample (Fixed-Tick SimTime)"]
    WindEval -->|"TickIndex * FixedDt (Deterministic)"| CPU["CPU VFX (FollowSceneWind) + Physics Relative Drag + Audio Modulation + ScriptableEntity"]
    WindEval -->|"CommittedSimTime + alpha * FixedDt"| Extract["SceneExtraction -> RenderWorld::Wind (Top 16 Zones)"]
    Extract -->|"cbuffer EngineWind : b12, space0 (WindCommon.hlsli)"| MatWPO["MaterialSurface + M26 WPO Raster/Mesh + VisMaterialGraphEvaluate (t, t-1)"]
    Extract -->|"Root CBV b12, space0"| GPUVFX["VFXSimulationPass (VFXGpuUberCS + VFXHlslGenerator)"]
    WindEval --> EnvSDK["SDK::EnvironmentServiceId = 6 (SampleWind + BatchSampleWind for Plugins/Weather)"]
    Extract -->|"ShowWindFieldGrid (Default Off)"| DebugLines["RenderWorld::DebugLines"]
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.3`)

### 4.1 ECS Components, Deterministic `WindField` & Tier-1 Codecs (`C32-01`)

- **Components (`Engine/Scene/include/Kite/WindComponents.hpp`, Tier-1 `PureReflected` via M25 `TypeDescriptor` + `ReflectedComponentCodec`):**
  - `GlobalWindComponent`: `glm::vec3 Direction{1, 0, 0}`, `float BaseSpeed = 2.0f`, `float TurbulenceStrength = 0.5f`, `float TurbulenceFrequency = 0.75f`, `float GustStrength = 1.5f`, `float GustFrequency = 0.25f`, `bool Enabled = true`.
  - `WindZoneComponent`: `enum class WindZoneShape : uint32_t { Directional = 0, Spherical = 1, Box = 2 }`, `enum class WindZoneMode : uint32_t { Additive = 0, Override = 1, Vortex = 2 }`, `enum class WindFalloff : uint32_t { None = 0, Linear = 1, InverseSquare = 2 }` (stored as `uint32_t` fields `Shape`, `Mode`, `Falloff` for Tier-1 reflection), `glm::vec3 Direction{1, 0, 0}`, `float Strength = 5.0f`, `float Radius = 10.0f`, `glm::vec3 HalfExtents{5.0f}`, `float Turbulence = 0.3f`, `float GustFrequency = 0.4f`, `float GustAmplitude = 0.5f`, `int32_t Priority = 0`, `uint32_t AffectLayerMask = 0xFFFFFFFFu`.
- **Evaluator (`WindField` in `Engine/Scene`):**
  - `WindSample WindField::Sample(const glm::vec3& worldPos, double simTimeSeconds, uint32_t layerMask = 0xFFFFFFFFu) const`: evaluates global baseline (or active scene-scoped `WeatherWindOverride`) plus active `WindZoneComponent` volumes sorted deterministically by `(Priority, UUID)` using pure analytic trigonometric/value-noise turbulence (zero wall-clock calls, zero `rand()`).
  - Supports zero-allocation evaluation path (`BatchSample(positions, outVelocities, count, ...)`).

### 4.2 GPU `EngineWind` (`b12, space0`), Shared `WindCommon.hlsli`, All WPO Templates & GPU VFX (`C32-02`, `C32-03`)

- **POD GPU Structs (`Engine/Renderer/include/Kite/WindRenderTypes.hpp`):**
  - `struct alignas(16) RenderWindZoneGPU` (`64 bytes`): `PosAndRadius`, `DirAndStrength`, `HalfExtentsAndFalloff`, `FlagsShapeModeTurbulenceGust`.
  - `struct alignas(16) RenderWindEnvironment` (`1,072 bytes`): `GlobalDirAndSpeed`, `GlobalTurbulenceAndGust`, `float SimTimeSeconds`, `uint32_t ActiveZoneCount`, `uint32_t Pad[2]`, `RenderWindZoneGPU Zones[16]`. `static_assert(sizeof(RenderWindEnvironment) == 1072u)`.
  - `SceneExtraction` packs up to 16 active zones sorted by `(Priority, DistanceSqToCamera, UUID)` into `RenderWorld::Wind` using interpolated simulation time (`CommittedSimTime + alpha * FixedDt`).
- **Shared Shader Include (`Engine/Resources/Shaders/WindCommon.hlsli`):**
  - Defines `cbuffer EngineWind : register(b12, space0)` matching `RenderWindEnvironment` (`1,072 B`) and `float3 KiteSampleEngineWind(float3 worldPos, float evalTime)`.
  - Included in:
    1. [`MaterialSurface.hlsl`](../../../Engine/Resources/Shaders/MaterialSurface.hlsl)
    2. [`VisBufferRasterWPO.hlsl`](../../../Engine/Resources/Shaders/VisBufferRasterWPO.hlsl)
    3. [`VisBufferMeshShaderWPO.hlsl`](../../../Engine/Resources/Shaders/VisBufferMeshShaderWPO.hlsl)
    4. [`VisMaterialGraphEvaluate.hlsl`](../../../Engine/Resources/Shaders/VisMaterialGraphEvaluate.hlsl) (evaluating `KiteEvaluateWPO(..., u_ResolveTimeParams.x)` at `t` and `u_ResolveTimeParams.y` at `t-1` so TAA motion vectors are exact)
    5. [`VFXGpuUberCS.hlsl`](../../../Engine/Resources/Shaders/VFXGpuUberCS.hlsl) & [`VFXHlslGenerator.cpp`](../../../Engine/VFX/src/VFXHlslGenerator.cpp)
- **Material Graph & Pipelines:**
  - `BuiltinMaterialNodes.cpp` & `BuiltinMaterialLowerings.cpp` add `SceneWind` (`WindDirection`, `WindSpeed`, `WindVector` outputs) calling `KiteSampleEngineWind(g_KiteGraphWorldPos, g_KiteGraphTime)` so both Forward surface and dual-time M26 `WorldPositionOffset` share one source of truth.
  - [`MaterialSurfaceShader.cpp`](../../../Engine/Renderer/src/MaterialSurfaceShader.cpp) and [`MaterialGraphLayout.cpp`](../../../Engine/MaterialGraphCompiler/src/MaterialGraphLayout.cpp) whitelist `EngineWind` (`b12, space0`, `1,072` bytes) and enforce `< 64` DWORDs and `<= 7` sets across fixed-slot, bindless, and M26 compute-bin layouts.
  - `VisibilityBufferPass` & `VFXSimulationPass` bind `RenderWorld::Wind` via Root Descriptor `b12, space0` (`+2` DWORDs), uploading one `RenderWindEnvironment` buffer per frame slot (`RHIMemoryLocation::HostUpload` persistent fallback zero buffer when inactive).

### 4.3 CPU Consumer Bridges, `ScriptableEntity` & `SDK::EnvironmentServiceId = 6` (`C32-04`–`C32-06`)

- **CPU Consumer Bridges:**
  - `SceneVFXSystem`: when `ParticleEmitterConfig::FollowSceneWind == true`, samples `WindField` at emitter world position (plus active zones) and feeds `ParticleForceFieldManager` (`DirectionalWind` / `Vortex`).
  - `ScenePhysicsBridge`: adds opt-in `float WindDragCoefficient = 0.0f;` on `RigidBody3D` (`PhysicsComponents.hpp` + M25 reflection), applying clamped `F = WindDragCoefficient * (v_wind - v_body)` during `FixedControls` strictly for non-dormant `Dynamic` bodies with sleep-safe force threshold.
  - `SceneAudioBridge`: exposes `GetListenerWindSpeed(const Scene&)` and applies opt-in M25-reflected `WindVolumeScale` / `WindPitchScale` modulation on active `AudioSourceComponent`s.
  - **Debug Visualization:** Adds `bool ShowWindFieldGrid = false;` + `"WindFieldGrid": false` default-off channel in `ViewportDebugDrawSettings`, emitting camera-local sampled wind vectors via `RenderWorld::DebugLines`.
- **Scripting & `Plugins/Weather` Contracts:**
  - Non-virtual `KITE_API` `ScriptableEntity::SampleWind(const glm::vec3& worldPos) const` (preserves `KITE_SCRIPT_ABI_VERSION == 5`).
  - Versioned **`SDK::EnvironmentServiceId = 6`** (`struct EnvironmentService`, preserving `SDK::Version == 1`, `StructSize`-tiered POD types `EnvironmentStatus`, `WindSamplePOD`, `WeatherWindOverridePOD`):
    - `SampleWind(user, owner, sceneId, pos3, outSample)`
    - `BatchSampleWind(user, owner, sceneId, positionsXYZ, outVelocitiesXYZ, count)` (**zero steady-state heap allocations**)
    - `SetWeatherWindOverride(user, owner, sceneId, overrideDesc)` & `ClearWeatherWindOverride(user, owner, sceneId)` (isolated per-scene, auto-cleared by `owner` on `PluginServiceSession::State::StopOwner` and `Scene::OnRuntimeStop`).

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Scene has > 16 active `WindZoneComponent`s | Sort deterministically by `(Priority, DistanceSqToCamera, UUID)` and pack top 16 into `RenderWindEnvironment`; CPU `WindField::Sample` evaluates all active zones. |
| Dual-time WPO resolve (`t` vs `t-1`) with `SceneWind` | `SceneWind` reads `g_KiteGraphTime` (`time` parameter of `KiteEvaluateWPO`), never static constant `SimTimeSeconds`, preserving exact per-pixel motion vectors. |
| `FollowSceneWind == false` on VFX / `WindDragCoefficient <= 0` on RigidBody / Dormant body | Zero wind forces applied; sleeping Jolt bodies remain asleep unless drag force exceeds wake threshold; manual force fields remain untouched. |
| `Plugins/Weather` DLL unloads while wind override active | Owner-scoped teardown barrier in `PluginServices::State::StopOwner` and `Scene::OnRuntimeStop` automatically clears active weather wind overrides without leaking into Edit scene. |
| `WindFieldGrid` overlay toggled in `ViewportDebugDrawSettings` | Initialized explicitly to `false` by default and in `Disabled()`, preventing unintended viewport vector clutter. |
