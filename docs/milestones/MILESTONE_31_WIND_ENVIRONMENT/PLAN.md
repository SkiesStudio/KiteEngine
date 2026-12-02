# Milestone 31 — Unified Deterministic Wind & `Plugins/Weather` Foundation Plan

**Status:** Proposed — scheduled **post-M28 and post-M26 Performance Rollout** alongside `Plugins/Weather`; execution starts only when explicitly released.  
**Execution Structure:** **2 Release Waves / 4 Batches (`M31-A0`..`M31-B2`) / 8 Atomic Checkpoints (`M31-A0.1` → `M31-B2.2`)** across Phases `60.0`–`60.2`, covering **6 canonical requirements (`C31-01`..`C31-06`)** mapped from historical `M25-04`.  
**Baseline:** Post-M20/M25/M26/M27/M28 codebase (M20 VFX + `VFXProgramIR`, M25 `ViewportDebugDrawSettings`, M27 `RigidBody3D`, M28 `WorldPositionOffset` + `MaxWPOExtent` + two-stage deferred VisBuffer).  
**Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).  
**Watchdog Governance:** Wrap every multi-second build, CTest, soak, and script command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`WORKING_PROTOCOL.md`](../../agents/WORKING_PROTOCOL.md).

---

## 1. Executive Summary & Release Waves

1. **Wave 0 (`M31-A0`–`A1`, Phase `60.0`) — Deterministic `WindField`, Components & GPU `EngineWind` (`b12, space0`) + M28 WPO:** Implement `GlobalWindComponent`, `WindZoneComponent`, deterministic fixed-tick `WindField::Sample`, Level-0/3 codecs, `RenderWindEnvironment` (`1,072 B`, `b12, space0`), `SceneWind` Material Graph node + `MaterialSurfaceShader`/`MaterialGraphLayout` whitelisting (`< 64` DWORDs, `<= 7` sets) connected cleanly to M28 `WorldPositionOffset`, and GPU VFX (`VFXGpuUberCS` + `VFXProgramIR` layout parity).
2. **Wave 1 (`M31-B1`–`B2`, Phases `60.1`–`60.2`) — CPU Bridges, Scripting, `Plugins/Weather` SDK & Closure:** Bridge `WindField` into CPU `ParticleForceFieldManager`, opt-in `RigidBody3D::WindDragCoefficient`, `SceneAudioBridge`, M25 `ViewportDebugDrawSettings` (`WindFieldGrid`), non-virtual `ScriptableEntity::SampleWind` (`ABI v5`), `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`), `KiteWindFieldTests`, Debug/Release regression gates, and `docs/reviews/M31_CLOSURE_REPORT.md`.

---

## 2. Atomic Checkpoint Schedule

### Wave 0 — Deterministic `WindField`, GPU `EngineWind`, M28 WPO & GPU VFX (`M31-A0.1`..`M31-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M31-A0.1** | `C31-01` | `Engine/Scene` (`WindComponents.hpp`, `WindField.*`, `SceneComponentCodecs.cpp`) | Implement `GlobalWindComponent`, `WindZoneComponent`, deterministic fixed-tick `WindField::Sample`, and Level-0/3 codecs (Scene YAML, Prefab Variants, Undo/Redo). |
| **M31-A0.2** | `C31-02` | `Engine/Renderer` (`WindRenderTypes.hpp`, `RenderWorld.hpp`, `MaterialSurfaceShader.cpp`, `MaterialSurface.hlsl`), `Engine/SceneRendering` (`SceneExtraction.cpp`) | Define `RenderWindZoneGPU` (`64 B`) & `RenderWindEnvironment` (`1,072 B`, `b12, space0`), pack interpolated simTime + top 16 zones in `SceneExtraction`, and whitelist `EngineWind` (`b12, space0`). |
| **M31-A1.1** | `C31-02` | `Engine/Asset` (`BuiltinMaterialNodes.cpp`, `BuiltinMaterialLowerings.cpp`), `Engine/MaterialGraphCompiler` (`MaterialGraphLayout.cpp`), `Engine/Cooker` (`ShaderPrewarmer.cpp`) | Add `SceneWind` node (`WindDirection`, `WindSpeed`, `WindVector`) feeding surface & M28 `WorldPositionOffset` (`MaxWPOExtent` + dual-time motion vectors); validate `< 64` DWORD / `<= 7` set contracts + prewarm. |
| **M31-A1.2** | `C31-03` | `Engine/VFX` (`VFXProgramIR.*`, `VFXCompileQueue.*`), `Engine/SceneRendering` (`VFXSimulationPass.cpp`), `Engine/Resources/Shaders/VFXGpuUberCS.hlsl` | Bind `EngineWind` into `VFXSimulationPipelineLayout` and update `VFXGpuUberCS.hlsl` + `VFXProgramIR` custom compute shader codegen cleanly. |

### Wave 1 — CPU Bridges, SDK, Tests & Closure (`M31-B1.1`..`M31-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M31-B1.1** | `C31-04` | `Engine/Scene` (`PhysicsComponents.hpp`, `SceneVFXSystem.cpp`, `ScenePhysicsBridge.cpp`, `SceneAudioBridge.cpp`, `SceneComponentCodecs.cpp`) | Add `RigidBody3D::WindDragCoefficient` + codecs/prefabs/undo; bridge `WindField` into CPU `ParticleForceFieldManager` (`FollowSceneWind`), opt-in physics drag, and `SceneAudioBridge`. |
| **M31-B1.2** | `C31-04` | `Engine/SceneRendering`, `Engine/UI`, `Editor/` | Add Inspector UI (`GlobalWindComponent`, `WindZoneComponent`, `WindDragCoefficient`) and register `WindFieldGrid` overlay channel in M25's `ViewportDebugDrawSettings` (`RenderWorld::DebugLines`). |
| **M31-B2.1** | `C31-05` | `ScriptableEntity.*`, `PluginSDK.hpp`, `PluginServices.cpp` | Add non-virtual `ScriptableEntity::SampleWind` (`ABI v5`) and `SDK::EnvironmentServiceId = 6` (`SampleWind`, `SetWeatherWindOverride`, `ClearWeatherWindOverride`, `SDK::Version == 1`) with owner/thread/scene validation. |
| **M31-B2.2** | `C31-06`, `C31-01`..`C31-06` | `Tests/CMakeLists.txt`, `Tests/src/Test_WindField.cpp`, `docs/reviews/` | Add `KiteWindFieldTests` (`WindFieldUnitTests`) verifying fixed-tick determinism, GPU packing, M28 WPO + VFX compute shader compilation, CPU bridges, and `EnvironmentServiceId = 6` DLL test; run Debug/Release gates & archive `docs/reviews/M31_CLOSURE_REPORT.md`. |

---

## 3. Canonical Requirement Traceability Matrix (`C31-01`..`C31-06`)

| Req ID | Legacy ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|---|
| `C31-01` | `M25-04` | `GlobalWindComponent`, `WindZoneComponent`, deterministic fixed-tick `WindField::Sample`, Level-0/3 codecs | `M31-A0.1` | §4.1 | `WindFieldUnitTests`, `SceneCodecUnitTests` | Pending |
| `C31-02` | `M25-04` | `RenderWindEnvironment` (`b12, space0`, 16 zones), `SceneWind` Material Graph node + M28 `WorldPositionOffset` (`< 64` DWORDs, `<= 7` sets) | `M31-A0.2`, `M31-A1.1` | §1.1, §1.2, §4.2 | `WindFieldUnitTests`, `MaterialGraphCompilerTests` | Pending |
| `C31-03` | `M25-04` | M20 GPU VFX Compute `EngineWind` binding + `VFXProgramIR` custom compute layout parity | `M31-A1.2` | §1.3, §4.2 | `WindFieldUnitTests`, `VFXCoreTests` | Pending |
| `C31-04` | `M25-04` | CPU `ParticleForceFieldManager`, `RigidBody3D::WindDragCoefficient`, `SceneAudioBridge`, M25 `WindFieldGrid` debug overlay | `M31-B1.1`, `M31-B1.2` | §1.4, §4.3 | `WindFieldUnitTests`, `VFXCoreTests`, `PhysicsParityAndLifecycleTests` | Pending |
| `C31-05` | `M25-04` | Non-virtual `ScriptableEntity::SampleWind` (`ABI v5`) & `SDK::EnvironmentServiceId = 6` (`SDK::Version == 1`) | `M31-B2.1` | §4.3 | `WindFieldUnitTests`, `PluginServicesTests` | Pending |
| `C31-06` | `M25-04` | Headless `KiteWindFieldTests` + `check_architecture.py` + `verify_runtime_export.py` Debug/Release closure | `M31-B2.2` | §4.1–§4.3 | `WindFieldUnitTests`, `ArchitectureBoundaryChecks` | Pending |

---

## 4. Watchdog Verification Commands (Debug & Release)

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Debug --target KiteWindFieldTests KiteMaterialGraphCompilerTests KiteVFXCoreTests KiteSceneCodecUnitTests KitePhysicsParityAndLifecycleTests KitePluginServicesTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- cmake --build build --config Release --target KiteWindFieldTests KiteMaterialGraphCompilerTests KiteVFXCoreTests KiteSceneCodecUnitTests KitePhysicsParityAndLifecycleTests KitePluginServicesTests
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Debug --output-on-failure -R "WindFieldUnitTests|MaterialGraphCompilerTests|VFXCoreTests|SceneCodecUnitTests|PhysicsParityAndLifecycleTests|PluginServicesTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ctest --test-dir build -C Release --output-on-failure -R "WindFieldUnitTests|MaterialGraphCompilerTests|VFXCoreTests|SceneCodecUnitTests|PhysicsParityAndLifecycleTests|PluginServicesTests|ArchitectureBoundaryChecks"
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/verify_runtime_export.py
```
