# Milestone 32 — Unified Deterministic Wind & `Plugins/Weather` Foundation Plan

**Status:** Ready (Refined 10-Commit Plan aligned with post-M26`E1.1`/M31 codebase) — scheduled cleanly alongside remaining M26 Wave 4–5 (`zero` WPO/RenderWorld conflicts) when explicitly released.  
**Execution Structure:** **2 Release Waves / 4 Batches (`M32-A0`..`M32-B2`) / 10 Atomic Checkpoints (`M32-A0.1` → `M32-B2.2b`)** across Phases `61.0`–`61.2`, covering **6 canonical requirements (`C32-01`..`C32-06`)** mapped from historical `M25-04`.  
**Baseline:** Post-M20/M24/M25/M26(`E1.1`)/M27/M31 codebase (M20 VFX + `VFXHlslGenerator`/`VFXProgramIR`, M24 `Kite::Engine` + `ViewportDebugDrawSettings`, M25 `PropertyReflection` + Batch `PluginServices` C-ABI, M27 `RigidBody3D`, landed M26 `WorldPositionOffset` + `MaxWPOExtent` + `VisBufferRasterWPO`/`VisBufferMeshShaderWPO`/`VisMaterialGraphEvaluate`, and completed M31 `SDK::NavigationServiceId = 5`).  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary & Release Waves

1. **Wave 0 (`M32-A0`–`A1`, Phase `61.0`, `5` Commits) — Deterministic `WindField`, Shared `WindCommon.hlsli` (`b12, space0`), Forward & M26 Dual-Time WPO, GPU VFX:** Implement `GlobalWindComponent`, `WindZoneComponent` (`uint32_t` enums for Tier-1 M25 `TypeDescriptor` + `ReflectedComponentCodec`), deterministic fixed-tick `WindField` (plus scene/owner-scoped weather overrides), `WindRenderTypes.hpp` (`RenderWindEnvironment`, `1,072 B`), `WindCommon.hlsli` (`cbuffer EngineWind : register(b12, space0)`), `SceneWind` Material Graph node (`KiteSampleEngineWind(g_KiteGraphWorldPos, g_KiteGraphTime)`) wired into both Forward (`MaterialSurface.hlsl`) and all 3 M26 WPO/deferred VisBuffer shaders (`VisBufferRasterWPO`, `VisBufferMeshShaderWPO`, `VisMaterialGraphEvaluate` with exact `t`/`t-1` motion vectors), `MaterialSurfaceShader`/`MaterialGraphLayout`/`ShaderPrewarmer` (`< 64` DWORDs, `<= 7` sets), and GPU VFX `FollowSceneWind` across `VFXSimulationPass`, `VFXGpuUberCS.hlsl`, `VFXHlslGenerator.cpp`, and `VFXRoutePolicy.cpp`.
2. **Wave 1 (`M32-B1`–`B2`, Phases `61.1`–`61.2`, `5` Commits) — CPU Bridges, `ShowWindFieldGrid`, Scripting, `BatchSampleWind` SDK & Closure:** Bridge `WindField` into CPU `ParticleForceFieldManager`, opt-in `RigidBody3D::WindDragCoefficient` relative aerodynamic drag (M22 Dormancy + Jolt sleep-safe), `SceneAudioBridge::GetListenerWindSpeed` + `AudioSourceComponent::{WindVolumeScale, WindPitchScale}`, M24 default-off `ShowWindFieldGrid` overlay + `ViewportController`, non-virtual `KITE_API` `ScriptableEntity::SampleWind` (`ABI v5`), `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`, `StructSize`-tiered PODs + zero-alloc `BatchSampleWind` + owner/scene override teardown barriers), `KiteWindFieldTests` + `KitePluginBatchTests` zero-alloc/teardown coverage, plugin DLL rebuild validation, `verify_runtime_export.py`, and `docs/reviews/M32_CLOSURE_REPORT.md`.

---

## 2. Atomic Checkpoint Schedule (10 Commits)

### Wave 0 — Deterministic `WindField`, GPU `EngineWind`, Forward + M26 WPO & GPU VFX (`M32-A0.1`..`M32-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M32-A0.1** | `C32-01` | `Engine/Scene` (`WindComponents.hpp`, `WindField.*`, `Scene.*`, `SceneComponentCodecs.cpp`), `Tests/` (`ReflectionAndSerializationTests`) | Implement `GlobalWindComponent`, `WindZoneComponent` (`uint32_t` enum fields), deterministic fixed-tick `WindField` (including per-scene/per-owner weather overrides & `BatchSample`), and Tier-1 M25 `TypeDescriptor` + `ReflectedComponentCodec` (Scene YAML, Prefab Variants, `Scene::Copy`, Undo/Redo, auto Inspector). |
| **M32-A0.2** | `C32-02` | `Engine/Renderer` (`WindRenderTypes.hpp`, `RenderWorld.hpp`), `Engine/Resources/Shaders/WindCommon.hlsli`, `Engine/SceneRendering` (`SceneExtraction.cpp`, `SceneRenderResources`) | Define `RenderWindZoneGPU` (`64 B`) & `RenderWindEnvironment` (`1,072 B`, `b12, space0`, `static_assert`), create shared `WindCommon.hlsli` (`KiteSampleEngineWind(worldPos, evalTime)`), pack camera-priority-sorted top 16 zones + interpolated `CommittedSimTime + alpha * FixedDt` into `RenderWorld::Wind` inside `SceneExtraction`. |
| **M32-A1.1a** | `C32-02` | `Engine/Asset` (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`), `Engine/Renderer` (`MaterialSurfaceShader.cpp`), `Engine/MaterialGraphCompiler` (`MaterialGraphLayout.cpp`), `Engine/Resources/Shaders/MaterialSurface.hlsl`, `Engine/SceneRendering` (`ForwardOpaquePass`, `CustomMaterialProgram`) | Add `SceneWind` node (`WindDirection`, `WindSpeed`, `WindVector`) lowering to `KiteSampleEngineWind(g_KiteGraphWorldPos, g_KiteGraphTime)`; include `WindCommon.hlsli` in `MaterialSurface.hlsl`; whitelist `EngineWind` (`b12, space0`, `1,072 B`) in `MaterialSurfaceShader` / `MaterialGraphLayout`; bind active `EngineWind` CBV in Forward surface passes and validate `< 64` DWORD / `<= 7` set contracts. |
| **M32-A1.1b** | `C32-02` | `Engine/Resources/Shaders/` (`VisBufferRasterWPO.hlsl`, `VisBufferMeshShaderWPO.hlsl`, `VisMaterialGraphEvaluate.hlsl`), `Engine/SceneRendering` (`VisibilityBufferPass.cpp`), `Engine/Cooker` (`ShaderPrewarmer.cpp`) | Include `WindCommon.hlsli` in all 3 M26 WPO/VisBuffer compute templates (preserving dual-time `t`/`t-1` motion vectors via `g_KiteGraphTime = time` in `KiteEvaluateWPO`); add Root CBV `b12, space0` (`+2` DWORDs) to WPO Raster, WPO Mesh, and Stage-1 `VisMaterialEvaluate` layouts in `VisibilityBufferPass.cpp`; update `ShaderPrewarmer.cpp` for `SceneWind` Forward + M26 WPO/Compute permutations across D3D12 DXIL & Vulkan SPIR-V. |
| **M32-A1.2** | `C32-03` | `Engine/VFX` (`ParticleEmitter.hpp/.cpp`, `ParticleEffectSerializer.cpp`, `VFXHlslGenerator.cpp`, `VFXProgramIR.*`, `VFXRoutePolicy.cpp`), `Engine/Resources/Shaders/VFXGpuUberCS.hlsl`, `Engine/SceneRendering/src/Passes/VFXSimulationPass.cpp` | Add opt-in `ParticleEmitterConfig::FollowSceneWind = false` (+ YAML codec & GPU bit flag, keeping `VFXRoutePolicy` GPU-eligible when enabled); add Root CBV `b12, space0` (`EngineWind`, `+2` DWORDs) and include `WindCommon.hlsli` across `VFXSimulationPass`, `VFXGpuUberCS.hlsl`, and `VFXHlslGenerator.cpp` (preserving `VFXProgramIR` pipeline layout parity). |

### Wave 1 — CPU Bridges, Debug Overlay, `BatchSampleWind` SDK, Tests & Closure (`M32-B1.1`..`M32-B2.2b`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M32-B1.1** | `C32-04` | `Engine/Scene` (`PhysicsComponents.hpp`, `AudioComponents.hpp`, `SceneVFXSystem.cpp`, `ScenePhysicsBridge.cpp`, `SceneAudioBridge.*`, `Scene.cpp`, `SceneComponentCodecs.cpp`) | Bridge `WindField` into CPU `ParticleForceFieldManager` (`FollowSceneWind`); add M25-reflected `RigidBody3D::WindDragCoefficient` with relative aerodynamic drag `k * (v_wind - v_body)` in `FixedControls` (skipping dormant/non-dynamic/below-threshold sleeping Jolt bodies); add `SceneAudioBridge::GetListenerWindSpeed` + reflected `AudioSourceComponent::{WindVolumeScale, WindPitchScale}`. |
| **M32-B1.2** | `C32-04` | `Engine/Renderer` (`ViewportDebugDrawSettings.hpp`), `Engine/SceneRendering` (`SceneExtraction.cpp`), `Engine/UI` (`CustomComponentInspectors_*`), `Editor/src/Services/ViewportController.cpp` | Verify Tier-1 auto Inspector rendering for `GlobalWindComponent`, `WindZoneComponent`, `RigidBody3D::WindDragCoefficient`, and `AudioSourceComponent`; add `bool ShowWindFieldGrid = false` + default-`false` `"WindFieldGrid"` channel in `ViewportDebugDrawSettings`, emit world-space sample lines into `RenderWorld::DebugLines` in `SceneExtraction`, and wire `"Wind Field Grid"` checkbox in `ViewportController`. |
| **M32-B2.1** | `C32-05` | `Engine/Scene` (`ScriptableEntity.hpp/.cpp`), `Engine/PluginSDK/` (`PluginSDK.hpp`), `Engine/PluginServices/` (`PluginServices.cpp`) | Add non-virtual `KITE_API` `ScriptableEntity::SampleWind` (`KITE_SCRIPT_ABI_VERSION == 5` intact); define `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`, `StructSize`-tiered `EnvironmentStatus`/`WindSamplePOD`/`WeatherWindOverridePOD`, `SampleWind`, zero-alloc `BatchSampleWind`, `SetWeatherWindOverride`, `ClearWeatherWindOverride`); wire owner/thread/scene checks & owner-scoped override cleanup in `StopOwner` and `Scene::OnRuntimeStop`; rebuild `KitePluginSDKPackage`. |
| **M32-B2.2a** | `C32-01`..`C32-06` | `Tests/CMakeLists.txt`, `Tests/src/Test_WindField.cpp`, `Tests/src/Test_PluginBatchPerformance.cpp` | Add `KiteWindFieldTests` (`WindFieldUnitTests`, linking solely `Kite::Engine`) verifying fixed-tick determinism, top-16 packing/interpolation, `SceneWind` Forward + M26 WPO dual-time HLSL lowering/layout (`< 64` DWORDs / `<= 7` sets), `VFXHlslGenerator`/`FollowSceneWind`, CPU VFX/Physics drag/Audio bridges, M22 dormancy skip, `ShowWindFieldGrid` defaults, and `ScriptableEntity::SampleWind`; add zero-alloc `BatchSampleWind` (`g_AllocCount == 0`) & owner-teardown override cleanup test in `KitePluginBatchTests`. |
| **M32-B2.2b** | `C32-01`..`C32-06` | `docs/reviews/M32_CLOSURE_REPORT.md`, `docs/milestones/MILESTONE_32_WIND_ENVIRONMENT/`, `ROADMAP.md` | Execute all §4 Debug/Release CTest suites + `check_architecture.py` + plugin DLL verification (`KitePluginSDK.cmake`) + Release `verify_runtime_export.py`, update milestone/roadmap status, and archive `docs/reviews/M32_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C32-01`..`C32-06`)

| Req ID | Legacy ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|---|
| `C32-01` | `M25-04` | `GlobalWindComponent`, `WindZoneComponent` (`uint32_t` enums), deterministic fixed-tick `WindField`, M25 Tier-1 `TypeDescriptor` codecs | `M32-A0.1` | §4.1 | `WindFieldUnitTests`, `ReflectionAndSerializationTests` | Pending |
| `C32-02` | `M25-04` | `RenderWindEnvironment` (`b12, space0`, `1,072 B`, 16 zones), `WindCommon.hlsli`, `SceneWind` node across Forward & all 3 M26 WPO shaders (exact `t`/`t-1` motion vectors, `< 64` DWORDs, `<= 7` sets) | `M32-A0.2`, `M32-A1.1a`, `M32-A1.1b` | §1.1, §4.2 | `WindFieldUnitTests` | Pending |
| `C32-03` | `M25-04` | `ParticleEmitterConfig::FollowSceneWind`, `VFXSimulationPass`, `VFXGpuUberCS.hlsl` & `VFXHlslGenerator.cpp` `b12, space0` parity | `M32-A1.2` | §1.2, §4.2 | `WindFieldUnitTests` | Pending |
| `C32-04` | `M25-04` | CPU `ParticleForceFieldManager`, `RigidBody3D::WindDragCoefficient` relative drag (Dormancy/sleep-safe), `SceneAudioBridge` modulation, M24 default-off `ShowWindFieldGrid` overlay | `M32-B1.1`, `M32-B1.2` | §1.3–§1.5, §4.3 | `WindFieldUnitTests` | Pending |
| `C32-05` | `M25-04` | Non-virtual `ScriptableEntity::SampleWind` (`ABI v5`) & `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`, zero-alloc `BatchSampleWind` + owner/scene override teardown) | `M32-B2.1` | §1.6, §4.3 | `WindFieldUnitTests`, `PluginBatchPerformanceTests` | Pending |
| `C32-06` | `M25-04` | Headless `KiteWindFieldTests` + `KitePluginBatchTests` + `check_architecture.py` + plugin DLL build + `verify_runtime_export.py` Debug/Release closure | `M32-B2.2a`, `M32-B2.2b` | §4.1–§4.3 | `WindFieldUnitTests`, `PluginBatchPerformanceTests`, `ArchitectureBoundaryChecks` | Pending |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteEditor KitePluginSDKPackage KiteWindFieldTests KiteReflectionAndSerializationTests KitePluginBatchTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteEditor KitePluginSDKPackage KiteWindFieldTests KiteReflectionAndSerializationTests KitePluginBatchTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "WindFieldUnitTests|ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "WindFieldUnitTests|ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m32-export-verify --configuration Release
```
