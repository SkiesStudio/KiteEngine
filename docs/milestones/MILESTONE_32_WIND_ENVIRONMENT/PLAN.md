# Milestone 32 — Unified Deterministic Wind & `Plugins/Weather` Foundation Plan

**Status:** Proposed — scheduled **post-M28 and post-M30 Performance Rollout** alongside `Plugins/Weather`; execution starts only when explicitly released.  
**Execution Structure:** **2 Release Waves / 4 Batches (`M32-A0`..`M32-B2`) / 8 Atomic Checkpoints (`M32-A0.1` → `M32-B2.2`)** across Phases `61.0`–`61.2`, covering **6 canonical requirements (`C32-01`..`C32-06`)** mapped from historical `M25-04`.  
**Baseline:** Post-M20/M25/M26/M27/M28/M30 codebase (M20 VFX + `VFXProgramIR`, M25 `Kite::Engine` + `ViewportDebugDrawSettings`, M26 `PropertyReflection` + Batch `PluginServices` C-ABI, M27 `RigidBody3D`, M28 `WorldPositionOffset` + `MaxWPOExtent` + two-stage deferred VisBuffer).  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).

---

## 1. Executive Summary & Release Waves

1. **Wave 0 (`M32-A0`–`A1`, Phase `61.0`) — Deterministic `WindField`, Components & GPU `EngineWind` (`b12, space0`) + M28 WPO:** Implement `GlobalWindComponent`, `WindZoneComponent`, deterministic fixed-tick `WindField::Sample`, M26 `TypeDescriptor` + `ReflectedComponentCodec` (automatic YAML/PropertyTree/Prefabs/Undo/Inspector), `RenderWindEnvironment` (`1,072 B`, `b12, space0`), `SceneWind` Material Graph node + `MaterialSurfaceShader`/`MaterialGraphLayout` whitelisting (`< 64` DWORDs, `<= 7` sets) connected cleanly to M28 `WorldPositionOffset`, and GPU VFX (`VFXGpuUberCS` + `VFXProgramIR` layout parity).
2. **Wave 1 (`M32-B1`–`B2`, Phases `61.1`–`61.2`) — CPU Bridges, Scripting, `Plugins/Weather` SDK & Closure:** Bridge `WindField` into CPU `ParticleForceFieldManager`, opt-in `RigidBody3D::WindDragCoefficient`, `SceneAudioBridge`, M25 `ViewportDebugDrawSettings` (`WindFieldGrid`), non-virtual `ScriptableEntity::SampleWind` (`ABI v5`), `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1` integrated with M26 Batch C-ABI for `Plugins/Weather`), `KiteWindFieldTests` (linking solely `Kite::Engine`), Debug/Release regression gates, and `docs/reviews/M32_CLOSURE_REPORT.md`.

---

## 2. Atomic Checkpoint Schedule

### Wave 0 — Deterministic `WindField`, GPU `EngineWind`, M28 WPO & GPU VFX (`M32-A0.1`..`M32-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M32-A0.1** | `C32-01` | `Engine/Scene` (`WindComponents.hpp`, `WindField.*`, `SceneComponentCodecs.cpp`) | Implement `GlobalWindComponent`, `WindZoneComponent`, deterministic fixed-tick `WindField::Sample`, and M26 `TypeDescriptor` + `ReflectedComponentCodec` (Scene YAML, Prefab Variants, Undo/Redo, Reflected Inspector). |
| **M32-A0.2** | `C32-02` | `Engine/Renderer` (`WindRenderTypes.hpp`, `RenderWorld.hpp`, `MaterialSurfaceShader.cpp`), `Engine/SceneRendering` (`SceneExtraction.cpp`), `Engine/Resources/Shaders/MaterialSurface.hlsl` | Define `RenderWindZoneGPU` (`64 B`) & `RenderWindEnvironment` (`1,072 B`, `b12, space0`), pack interpolated simTime + top 16 zones in `SceneExtraction`, and whitelist `EngineWind` (`b12, space0`). |
| **M32-A1.1** | `C32-02` | `Engine/Asset` (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`), `Engine/MaterialGraphCompiler` (`MaterialGraphLayout.cpp`), `Engine/Cooker` (`ShaderPrewarmer.cpp`) | Add `SceneWind` node (`WindDirection`, `WindSpeed`, `WindVector`) feeding surface & M28 `WorldPositionOffset` (`MaxWPOExtent` + dual-time motion vectors); validate `< 64` DWORD / `<= 7` set contracts + prewarm. |
| **M32-A1.2** | `C32-03` | `Engine/VFX` (`VFXProgramIR.*`, `VFXCompileQueue.*`), `Engine/SceneRendering` (`VFXSimulationPass.cpp`), `Engine/Resources/Shaders/VFXGpuUberCS.hlsl` | Bind `EngineWind` into `VFXSimulationPipelineLayout` and update `VFXGpuUberCS.hlsl` + `VFXProgramIR` custom compute shader codegen cleanly. |

### Wave 1 — CPU Bridges, SDK, Tests & Closure (`M32-B1.1`..`M32-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M32-B1.1** | `C32-04` | `Engine/Scene` (`PhysicsComponents.hpp`, `SceneVFXSystem.cpp`, `ScenePhysicsBridge.cpp`, `SceneAudioBridge.cpp`, `SceneComponentCodecs.cpp`) | Add `RigidBody3D::WindDragCoefficient` + M26 `TypeDescriptor` codec/prefabs/undo; bridge `WindField` into CPU `ParticleForceFieldManager` (`FollowSceneWind`), opt-in physics drag, and `SceneAudioBridge`. |
| **M32-B1.2** | `C32-04` | `Engine/SceneRendering`, `Engine/UI`, `Editor/` | Verify reflected Inspector UI (`GlobalWindComponent`, `WindZoneComponent`, `WindDragCoefficient`) and register `WindFieldGrid` overlay channel in M25's `ViewportDebugDrawSettings` (`RenderWorld::DebugLines`). |
| **M32-B2.1** | `C32-05` | `ScriptableEntity.*`, `PluginSDK.hpp`, `PluginServices.cpp` | Add non-virtual `ScriptableEntity::SampleWind` (`ABI v5`) and `SDK::EnvironmentServiceId = 6` (`SampleWind`, `SetWeatherWindOverride`, `ClearWeatherWindOverride`, `SDK::Version == 1`) with owner/thread/scene validation + M26 Batch C-ABI synergy for `Plugins/Weather`. |
| **M32-B2.2** | `C32-06`, `C32-01`..`C32-06` | `Tests/CMakeLists.txt`, `Tests/src/Test_WindField.cpp`, `docs/reviews/` | Add `KiteWindFieldTests` (`WindFieldUnitTests`, linking solely `Kite::Engine` + `Kite::PluginServices`) verifying fixed-tick determinism, GPU packing, M28 WPO + VFX compute shader compilation, CPU bridges, and `EnvironmentServiceId = 6` DLL test; run Debug/Release gates & archive `docs/reviews/M32_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C32-01`..`C32-06`)

| Req ID | Legacy ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|---|
| `C32-01` | `M25-04` | `GlobalWindComponent`, `WindZoneComponent`, deterministic fixed-tick `WindField::Sample`, M26 `TypeDescriptor` codecs | `M32-A0.1` | §4.1 | `WindFieldUnitTests`, `ReflectionAndSerializationTests` | Pending |
| `C32-02` | `M25-04` | `RenderWindEnvironment` (`b12, space0`, 16 zones), `SceneWind` Material Graph node + M28 `WorldPositionOffset` (`< 64` DWORDs, `<= 7` sets) | `M32-A0.2`, `M32-A1.1` | §1.1, §1.2, §4.2 | `WindFieldUnitTests` | Pending |
| `C32-03` | `M25-04` | M20 GPU VFX Compute `EngineWind` binding + `VFXProgramIR` custom compute layout parity | `M32-A1.2` | §1.3, §4.2 | `WindFieldUnitTests` | Pending |
| `C32-04` | `M25-04` | CPU `ParticleForceFieldManager`, `RigidBody3D::WindDragCoefficient`, `SceneAudioBridge`, M25 `WindFieldGrid` debug overlay | `M32-B1.1`, `M32-B1.2` | §1.4, §4.3 | `WindFieldUnitTests` | Pending |
| `C32-05` | `M25-04` | Non-virtual `ScriptableEntity::SampleWind` (`ABI v5`) & `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`) | `M32-B2.1` | §4.3 | `WindFieldUnitTests`, `PluginBatchPerformanceTests` | Pending |
| `C32-06` | `M25-04` | Headless `KiteWindFieldTests` + `check_architecture.py` + `verify_runtime_export.py` Debug/Release closure | `M32-B2.2` | §4.1–§4.3 | `WindFieldUnitTests`, `ArchitectureBoundaryChecks` | Pending |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteEditor KiteWindFieldTests KiteReflectionAndSerializationTests KitePluginBatchTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteEditor KiteWindFieldTests KiteReflectionAndSerializationTests KitePluginBatchTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "WindFieldUnitTests|ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "WindFieldUnitTests|ReflectionAndSerializationTests|PluginBatchPerformanceTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --output build/m32-export-verify --configuration Release
```
