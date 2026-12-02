# Milestone 32 — Unified Deterministic Wind & `Plugins/Weather` Foundation Architecture

**Status:** Proposed (`Phase 61.0`–`61.2` — `2` Release Waves / `4` Batches `M32-A0`..`M32-B2` / `8` Atomic Checkpoints `M32-A0.1`..`M32-B2.2`, covering `6` Canonical Requirements `C32-01`..`C32-06`, mapped from historical `M25-04`).  
**Baseline:** Post-M20/M25/M26/M27/M28/M30 codebase — M20 VFX [`ParticleForceField::DirectionalWind`](../../../Engine/VFX/include/Kite/ParticleForceField.hpp#L43) + GPU compute simulation ([`VFXGpuUberCS.hlsl`](../../../Engine/Resources/Shaders/VFXGpuUberCS.hlsl)) + [`VFXProgramIR`](../../../Engine/VFX/include/Kite/VFXProgramIR.hpp), M16/M28 `MaterialGraph` + `MaterialSurfaceShader` (`b0..b11, space0`, D3D12 64-DWORD & `MaterialGraphLayout.cpp:227` 7-set bounds), **M28 `PBRMasterOutput::WorldPositionOffset` (`M28-B2.2`)** with `MaxWPOExtent` BVH inflation & dual-time (`t`, `t-1`) `VisMaterialEvaluate` motion vectors, M25 100% RHI-native D3D12/Vulkan + `ViewportDebugDrawSettings`, M26 `PropertyReflection` (`ReflectedComponentCodec`) + dense Batch C-ABI `PluginServices`, and M27 [`RigidBody3D`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp#L79).  
**Scheduling & Handoffs:** Scheduled **post-M28 and post-M30 Performance Rollout** in Era 5 alongside the plugin ecosystem, connecting directly onto M28's finalized `WorldPositionOffset` + two-stage deferred VisBuffer pipeline and exposing `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`) directly for **`Plugins/Weather`**.  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Alignment & Resolved Baseline Gaps

Deferring Wind until after **M28 Nanite** and **M30 Performance Rollout** eliminates shader/WPO rework and resolves **4 concrete baseline gaps** found in the post-M27 codebase:

1. **Explicit Shader Register ABI Under 64-DWORD / 7-Set Bounds (`C32-02`):**
   - [`MaterialSurfaceShader.cpp`](../../../Engine/Renderer/src/MaterialSurfaceShader.cpp) and [`MaterialGraphLayout.cpp`](../../../Engine/MaterialGraphCompiler/src/MaterialGraphLayout.cpp) validate a strict whitelist of engine cbuffers (`b0..b11, space0` currently used; `EngineScene` fixed at 6 variables) under D3D12's **64-DWORD Root Signature** and **7-Descriptor-Set** limits.
   - M32 binds **`cbuffer EngineWind : register(b12, space0)`** (`RenderWindEnvironment`, `1,072 B`, 16-byte aligned) inside the existing `space0` table—adding **0 extra Descriptor Sets** and **0 extra Root Signature DWORDs** while updating whitelists across `Engine/Asset` (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`), `Engine/Renderer` (`MaterialSurfaceShader.cpp`, `MaterialSurface.hlsl`), `Engine/MaterialGraphCompiler` (`MaterialGraphLayout.cpp`), and `Engine/Cooker` (`ShaderPrewarmer.cpp`).

2. **Direct Integration with M28 `WorldPositionOffset` (`C32-02`):**
   - On the post-M27 baseline, `MaterialGraph` only runs in fragment shaders (`EvaluateForwardSurface`), lacking vertex-stage `WorldPositionOffset` and BVH inflation (`MaxWPOExtent`).
   - Because M32 executes **after M28 (`M28-B2.2`)**, the `SceneWind` node (`WindDirection`, `WindSpeed`, `WindVector`) evaluates in both vertex/WPO and surface/fragment HLSL cleanly, feeding M28's `WorldPositionOffset` pin with zero duplicate WPO plumbing and automatic dual-time (`t`, `t-1`) motion vector support in `VisMaterialEvaluate`.

3. **GPU VFX Compute & `VFXProgramIR` Pipeline Layout Parity (`C32-03`):**
   - [`VFXSimulationPass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXSimulationPass.cpp) exposes `RenderService::GetVFXSimulationPipelineLayout()` (`b0, space0` + `u0..u7, space1` + `t0, space2`) shared with M20-D custom compute graphs (`VFXProgramIR`).
   - M32 binds `EngineWind` cleanly alongside `VFXGpuUberCS.hlsl` AND updates `VFXProgramIR` / `VFXCompileQueue` custom compute codegen so built-in and visual-graph GPU emitters remain 100% layout-compatible.

4. **Dual-Timebase Determinism & Explicit `RigidBody3D::WindDragCoefficient` (`C32-01`, `C32-04`):**
   - Simulation consumers (CPU VFX, Physics drag, Scripts) evaluate `WindField::Sample(worldPos, simTimeSeconds)` using monotonic deterministic `TickIndex * FixedDt` (zero wall-clock, zero `rand()`).
   - `SceneExtraction` packs `CommittedSimTime + interpolationAlpha * FixedDt` into `RenderWorld::Wind` so high-FPS rendering (`120–240 Hz`) animates foliage and GPU particles smoothly without 60Hz stutter.
   - [`RigidBody3D`](../../../Engine/Scene/include/Kite/PhysicsComponents.hpp#L79) explicitly gains opt-in `float WindDragCoefficient = 0.0f;` (with M26 `TypeDescriptor` reflection, Prefabs, Undo/Redo, and auto Inspector wiring).

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M32 | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `SceneData` (`OBJECT`) | Uses deterministic fixed-tick helpers and M26 `PropertyReflection` (`TypeDescriptor`); zero GPU/wind logic. | `Renderer`, `Scene`, `Editor` |
| **Level 2** | `Asset`, `Renderer`, `VFX`, `MaterialGraphCompiler` (`OBJECT`) | **`Asset`:** `SceneWind` node definition (`BuiltinMaterialNodes.cpp`) & HLSL lowering (`BuiltinMaterialLowerings.cpp`). **`Renderer`:** `WindRenderTypes.hpp` (`RenderWindZoneGPU`, `RenderWindEnvironment`), `RenderWorld::Wind`, `MaterialSurfaceShader.cpp` `EngineWind` (`b12, space0`) whitelist. **`MaterialGraphCompiler`:** `MaterialGraphLayout.cpp` fixed/bindless/M28-compute validation (`< 64` DWORDs, `<= 7` sets). **`VFX`:** `VFXProgramIR` wind binding parity. | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor` |
| **Level 3** | `Scene` (`OBJECT`) | `WindComponents.hpp` (`GlobalWindComponent`, `WindZoneComponent`), deterministic `WindField` evaluator, `RigidBody3D::WindDragCoefficient`, M26 `TypeDescriptor` + `ReflectedComponentCodec`, `SceneVFXSystem` -> `ParticleForceFieldManager`, `ScenePhysicsBridge` opt-in wind drag, `SceneAudioBridge` listener wind speed, non-virtual `ScriptableEntity::SampleWind` (`ABI v5`). | `<imgui.h>`, `Editor`, `SceneRendering`, `RHISceneRenderer.hpp` |
| **Level 4** | `SceneRendering` (`OBJECT`) | `SceneExtraction` packing `RenderWorld::Wind` (with `interpolationAlpha` timebase), binding `EngineWind` (`b12, space0`) across `ForwardOpaquePass`, `VisMaterialEvaluate`/programmable WPO, and `VFXSimulationPass`, plus Wind Debug Grid emitter via M25's `ViewportDebugDrawSettings` (`RenderWorld::DebugLines`). | `<imgui.h>`, `Editor` |
| **Level 5** | `PluginSDK`, `PluginServices`, `Cooker`, `UI`, `Editor`, `Tests` | **`PluginSDK` & `PluginServices`:** POD `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`) + Batch C-ABI synergy for `Plugins/Weather`. **`Cooker`:** `ShaderPrewarmer` coverage for `SceneWind` MaterialGraph & VFX compute shaders. **`UI` & `Editor`:** Reflected Inspector support for `GlobalWindComponent`, `WindZoneComponent`, `RigidBody3D::WindDragCoefficient`, and `ShowWindFieldGrid` toggle in M25's `ViewportDebugDrawSettings`. **`Tests`:** `KiteWindFieldTests`. | `RHISceneRenderer.hpp` |

---

## 3. Architecture & Data-Flow Diagram

```mermaid
flowchart LR
    WindComp["GlobalWindComponent + WindZoneComponent"] --> WindEval["WindField::Sample (Fixed-Tick SimTime)"]
    WindEval -->|"TickIndex * FixedDt (Deterministic)"| CPU["CPU VFX (ParticleForceFieldManager) + Physics Drag + Audio + ScriptableEntity"]
    WindEval -->|"CommittedSimTime + alpha * FixedDt"| Extract["SceneExtraction -> RenderWorld::Wind (16 Zones)"]
    Extract -->|"cbuffer EngineWind : register(b12, space0)"| MatWPO["MaterialGraph SceneWind -> M28 WPO & Surface HLSL"]
    Extract -->|"VFXSimulationPipelineLayout + VFXProgramIR"| GPUVFX["VFXGpuUberCS + Custom VFX Compute"]
    WindEval --> EnvSDK["SDK::EnvironmentServiceId = 6 (Plugins/Weather via M26 Batch C-ABI)"]
    Extract -->|"M25 Overlay Channel"| DebugLines["RenderWorld::DebugLines (Wind Grid)"]
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.3`)

### 4.1 ECS Components, Deterministic `WindField` & Codecs (`C32-01`)

- **Components (`Engine/Scene/include/Kite/WindComponents.hpp`, registered in M26 `TypeDescriptor` + `ReflectedComponentCodec` with Scene YAML, Prefab Variants, `Scene::Copy`, Undo/Redo, and auto Inspector):**
  - `GlobalWindComponent`: `glm::vec3 Direction{1, 0, 0}`, `float BaseSpeed = 2.0f`, `float TurbulenceStrength = 0.5f`, `float TurbulenceFrequency = 0.75f`, `float GustStrength = 1.5f`, `float GustFrequency = 0.25f`, `bool Enabled = true`.
  - `WindZoneComponent`: `enum class WindZoneShape : u8 { Directional, Spherical, Box }`, `enum class WindZoneMode : u8 { Additive, Override, Vortex }`, `enum class WindFalloff : u8 { None, Linear, InverseSquare }`, `glm::vec3 Direction{1, 0, 0}`, `float Strength = 5.0f`, `float Radius = 10.0f`, `glm::vec3 HalfExtents{5.0f}`, `WindFalloff Falloff = WindFalloff::Linear`, `float Turbulence = 0.3f`, `float GustFrequency = 0.4f`, `float GustAmplitude = 0.5f`, `int32_t Priority = 0`, `u32 AffectLayerMask = 0xFFFFFFFFu`.
- **Evaluator (`WindField` in `Engine/Scene`):**
  - `WindSample WindField::Sample(const glm::vec3& worldPos, double simTimeSeconds, u32 layerMask = 0xFFFFFFFFu) const`: evaluates global baseline + active `WindZoneComponent` volumes sorted deterministically by `(Priority, UUID)` using pure analytic trigonometric/value-noise turbulence (zero wall-clock calls, zero `rand()`).

### 4.2 GPU `EngineWind` (`b12, space0`), M28 WPO & GPU VFX (`C32-02`, `C32-03`)

- **POD GPU Structs (`Engine/Renderer/include/Kite/WindRenderTypes.hpp`):**
  - `struct alignas(16) RenderWindZoneGPU` (`64 bytes`): `PosAndRadius`, `DirAndStrength`, `HalfExtentsAndFalloff`, `FlagsShapeModeTurbulenceGust`.
  - `struct alignas(16) RenderWindEnvironment` (`1,072 bytes`): `GlobalDirAndSpeed`, `GlobalTurbulenceAndGust`, `float SimTimeSeconds`, `uint32_t ActiveZoneCount`, `uint32_t Pad[2]`, `RenderWindZoneGPU Zones[16]`.
  - `SceneExtraction` packs up to 16 active zones nearest the camera / highest `(Priority, UUID)` into `RenderWorld::Wind` using interpolated simulation time (`CommittedSimTime + alpha * FixedDt`).
- **Material Graph `SceneWind` + M28 WPO:**
  - `BuiltinMaterialNodes.cpp` & `BuiltinMaterialLowerings.cpp` add `SceneWind` (`WindDirection`, `WindSpeed`, `WindVector` outputs) reading `EngineWind` (`b12, space0`) usable inside both surface evaluation and M28 `PBRMasterOutput::WorldPositionOffset` (`M28-B2.2`), respecting `MaxWPOExtent` and dual-time (`t`, `t-1`) motion vectors.
  - `MaterialSurfaceShader.cpp` & `MaterialGraphLayout.cpp` whitelist `EngineWind` (`b12, space0`, `1072` bytes) and validate `< 64` DWORDs and `<= 7` descriptor sets across fixed-slot, bindless, and M28 compute-bin layouts.
- **GPU VFX Compute (`VFXSimulationPass` + `VFXProgramIR`):**
  - Bind `EngineWind` into `VFXSimulationPipelineLayout` (updating both `VFXGpuUberCS.hlsl` and `VFXProgramIR` / `VFXCompileQueue` custom compute shader codegen) when `FollowSceneWind = true`.

### 4.3 CPU Consumer Bridges, `ScriptableEntity` & `SDK::EnvironmentServiceId = 6` (`C32-04`–`C32-06`)

- **CPU Consumer Bridges:**
  - `SceneVFXSystem`: maps `WindField` into [`ParticleForceFieldManager`](../../../Engine/VFX/include/Kite/ParticleForceField.hpp#L57) (`DirectionalWind` / `Vortex`) when `FollowSceneWind = true`.
  - `ScenePhysicsBridge`: adds opt-in `float WindDragCoefficient = 0.0f;` on `RigidBody3D` (`PhysicsComponents.hpp` + M26 reflection) and applies wind drag forces during `FixedControls`.
  - `SceneAudioBridge`: exposes sampled wind speed at listener position for ambient audio wind modulation.
  - **Debug Visualization:** Registers `WindFieldGrid` channel in M25's `ViewportDebugDrawSettings` emitting velocity vector lines into `RenderWorld::DebugLines`.
- **Scripting & `Plugins/Weather` Contracts:**
  - Non-virtual `ScriptableEntity::SampleWind(const glm::vec3& worldPos) const` (preserves `KITE_SCRIPT_ABI_VERSION == 5`).
  - Versioned **`SDK::EnvironmentServiceId = 6`** (`struct EnvironmentService` POD table, preserving `SDK::Version == 1`): `SampleWind(user, owner, scene, pos3, outVelocity3)`, `SetWeatherWindOverride(user, owner, scene, dir3, speed, gust)`, and `ClearWeatherWindOverride(user, owner, scene)` with full owner/thread/scene validation for `Plugins/Weather`.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| Scene has > 16 active `WindZoneComponent`s | Sort deterministically by `(Priority, DistanceToCamera, UUID)` and pack top 16 into `RenderWindEnvironment`; CPU `WindField::Sample` evaluates all active zones. |
| `FollowSceneWind` disabled on VFX emitter / `WindDragCoefficient <= 0` on RigidBody | Zero wind forces applied; manual emitter force fields and physics bodies remain untouched. |
| `Plugins/Weather` DLL unloads while wind override active | Owner-scoped teardown in `PluginServices` automatically clears active weather wind overrides. |
| RHI device profile lacks programmable WPO compute bin | Material Graph falls back cleanly per M28/M30 RHI capability tier without crashing. |
