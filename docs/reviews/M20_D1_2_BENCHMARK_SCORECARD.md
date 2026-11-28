# Milestone 20 · `M20-D1.2` Benchmark Scorecard & Downstream Handoffs

**Date:** 2026-11-28  
**Executable Harness:** [`Tests/src/Test_VFXBenchmark.cpp`](../../Tests/src/Test_VFXBenchmark.cpp) (`AxleVFXBenchmarkTests`)  
**Scope Covered:** Frozen hardware/tolerance contract, 1,000-frame zero-allocation soak benchmarks across `cpu`, `dx12`, and `vulkan` (Debug & Release), `AxleAllTests` Debug & Release build gate, `check_architecture.py`, 19-test Debug & Release CTest regression matrix, and M21/M22/M23/M24/M26 handoff inventories.

---

## 1. Frozen Hardware & Benchmark Contract Parameters

| Parameter | Frozen Value |
| --- | --- |
| Physical GPU | `NVIDIA GeForce RTX 3070` (`8232 MB` dedicated VRAM; Mesh Shaders `YES`, `DrawIndirectCount` `YES`, Hardware RT `Tier 3`) |
| CPU Topology | `16` logical threads; `JobSystem` initialized at `4` total scheduler threads (`3` dedicated workers) |
| Validation Layers | Enabled (`Validation=ON` on both D3D12 & Vulkan 1.3 during GPU benchmarks) |
| Steady Soak Window | `1,000` measured frames after `16` warmup frames (`fixedDt = 0.0166667s`) |
| Offscreen Render Resolution | `256x256` RGBA + Depth targets |
| Max Steady-State Heap Allocations | **`0`** (`cpuSteadyStateAllocs == 0` via process-wide `operator new` `ScopedAllocTracker`) |
| Max Pool Clones / Sync Readbacks | `poolClones == 0`, `syncReadbacks == 0` (`RHIDevice::GetQueueDrainCount()` delta `== 0`) |
| Max Allowed Steady VRAM Drift | `<= 4,194,304 B` (`4 MiB`) |
| Timestamp Query Note | `asyncGpuSim / asyncGpuSort / asyncGpuRender` report `0us` on the zero-stall offscreen path because no synchronous GPU timestamp readbacks are issued (`syncReadbacks == 0`); `render_p50/p95/p99` measures full host-to-device submission & completion latency. |

---

## 2. Steady-State Allocation Fixes Landed for `M20-D1.2`

To achieve `cpuSteadyStateAllocs == 0` under MSVC Debug (`_ITERATOR_DEBUG_LEVEL == 2`, where empty stack-local containers still allocate a `_Container_proxy`) as well as Release:

1. **`Engine/VFX/src/VFXProgramIR.cpp`**: Converted VM scratch register vectors (`EvaluateInitializeCpu`, `EvaluateUpdateCpu`) to `thread_local std::vector<ResolvedValue>` reused via `.clear()`.
2. **`Engine/SceneData/include/Axle/SceneEventBus.hpp`**: Added reusable scratch queues (`m_DrainBatch`, `m_MatchingIds`, `DrainWithBuffers`), preserved in-place `m_WriteQueue` slots without shrinking, and added zero-allocation `Publish(std::string_view, UUID, UUID, const SceneEvent::PayloadType&)`.
3. **`Engine/SceneData/include/Axle/ParallelECS.hpp`**: Reused `thread_local` entity/root lists in `UpdateWorldTransforms` across `JobSystem::ParallelForRange`.
4. **`Engine/SceneData/src/SceneExtension.cpp`**: Converted `errors` vectors in `StartExtensions` and `UpdateExtensions` to `thread_local std::vector<std::string>` cleared in place.
5. **`Engine/VFX/include/Axle/ParticleSystem.hpp`**: Replaced `std::string` emitter names in `ParticleEvent` with fixed-capacity `VFXFixedName` (`kCapacity = 64`).
6. **`Engine/Scene/include/Axle/SceneVFXSystem.hpp` & `Engine/Scene/src/SceneVFXSystem.cpp`**: Cached Jolt physics ignore-body hashes (`BoundPhysicsScene`, `BoundIgnoreBodiesHash`, `PhysicsBindingsDirty`), reused `thread_local` event sort buffers in `DispatchEffectEvents`, added `sameAssetFastReuse` in `SpawnTransientEffect`, removed per-tick `VFXRuntimeTelemetry` copies, and switched VFX event publishing to zero-alloc `SceneEventBus::Publish(...)`.

---

## 3. CPU Benchmark Results (`AxleVFXBenchmarkTests.exe cpu`)

| Metric / Scenario | Debug (`cpu`) | Release (`cpu`) | Allocs / Clones / Readbacks |
| --- | --- | --- | --- |
| `ColdGraphCompile` (`prewarmKey=vfx_cs_v1_abbd5d2d44084ac3`) | `439.9us` | `142.5us` | Compile-time (cold) |
| `cpu_bytecode_vm` (`1,000` frames) | `PASS` | `PASS` | `0` / `N/A` / `N/A` |
| `cpu_128_pooled_instances` (`128` active, `cpuPoolBytes=1974272`) | `p50=1109.6us` · `p95=1313.3us` · `p99=1489.9us` | `p50=108.6us` · `p95=123.6us` · `p99=160.5us` | `0` / `0` / `0` |
| `cpu_jolt_collision_cascade` (`1000` callbacks, `maxQueries=24/64`, `maxEvents=2/64`, `cpuPoolBytes=185088`) | `p50=146us` · `p95=205us` · `p99=293.8us` | `p50=5.3us` · `p95=5.9us` · `p99=11.9us` | `0` / `0` / `0` |

---

## 4. Physical GPU Benchmark Results — Direct3D 12 (`AxleVFXBenchmarkTests.exe dx12`)

`ColdPipelineCompile+FirstDraw`: Debug **`16039.3ms`**, Release **`9928.35ms`** (`98` cached pipelines; `EpochReset oldEpoch=1 newEpoch=2 PASS`; `[NRI Error] = 0`).

| Scenario (`1,000` frames) | Config | `cpu p50 / p95 / p99` | `render p50 / p95 / p99` | Pool Bytes (`CPU` / `GPU`) | VRAM (`Start -> Peak -> End`) | Allocs / Clones / Readbacks |
| --- | --- | --- | --- | --- | --- | --- |
| `gpu_128_pooled_instances` (`alive=1536`) | Debug | `1327.9 / 1521.7 / 1660.5us` | `34572.3 / 35764.8 / 37447.7us` | `1,974,272 / 0` | `322,072,576 -> 322,072,576 -> 322,072,576B` (`307 MiB`) | `0 / 0 / 0` |
| `gpu_128_pooled_instances` (`alive=1536`) | Release | `154.2 / 201.1 / 238.4us` | `6823.4 / 7361.2 / 7743.9us` | `1,974,272 / 0` | `322,072,576 -> 322,072,576 -> 322,072,576B` (`307 MiB`) | `0 / 0 / 0` |
| `gpu_128k_alpha_sorted` (`alive=131072`) | Debug | `93.6 / 114.7 / 138.9us` | `12624.4 / 13649.6 / 14285.8us` | `0 / 22,544,436` | `346,583,040 -> 346,583,040 -> 346,583,040B` (`330 MiB`) | `0 / 0 / 0` |
| `gpu_128k_alpha_sorted` (`alive=131072`) | Release | `5.1 / 7.5 / 11.4us` | `1343.4 / 1717.2 / 6062.8us` | `0 / 22,544,436` | `346,583,040 -> 346,583,040 -> 346,583,040B` (`330 MiB`) | `0 / 0 / 0` |
| `gpu_512k_additive` (`alive=524288`) | Debug | `89.8 / 109.6 / 169.7us` | `9561 / 10616.6 / 11065.7us` | `0 / 90,177,588` | `423,194,624 -> 423,194,624 -> 423,194,624B` (`403 MiB`) | `0 / 0 / 0` |
| `gpu_512k_additive` (`alive=524288`) | Release | `5.2 / 6.8 / 10.5us` | `1066.2 / 1250.8 / 1449.5us` | `0 / 90,177,588` | `423,194,624 -> 423,194,624 -> 423,194,624B` (`403 MiB`) | `0 / 0 / 0` |
| `gpu_jolt_collision_cascade` (`alive=94`) | Debug | `201.7 / 264.6 / 355.4us` | `9520.9 / 10172.4 / 10917us` | `61,696 / 352,308` | `423,915,520 -> 423,915,520 -> 333,541,376B` (`318 MiB`) | `0 / 0 / 0` |
| `gpu_jolt_collision_cascade` (`alive=94`) | Release | `11.3 / 13.9 / 31.4us` | `1020.3 / 1199.2 / 1535.2us` | `61,696 / 352,308` | `423,915,520 -> 423,915,520 -> 333,541,376B` (`318 MiB`) | `0 / 0 / 0` |
| `gpu_multiview_main_pip_preview` (`3 views`) | Debug | `101.5 / 127.8 / 197.9us` | `31270.3 / 32869.7 / 34623.7us` (`render3v`) | `N/A / 0` | `326,807,552 -> 326,807,552B` (`310 MiB`) | `0 / 0 / 0` |
| `gpu_multiview_main_pip_preview` (`3 views`) | Release | `6.6 / 11 / 13.7us` | `3535.7 / 3983.1 / 4264.8us` (`render3v`) | `N/A / 0` | `326,807,552 -> 326,807,552B` (`310 MiB`) | `0 / 0 / 0` |

---

## 5. Physical GPU Benchmark Results — Vulkan 1.3 (`AxleVFXBenchmarkTests.exe vulkan`)

`ColdPipelineCompile+FirstDraw`: Debug **`21103.3ms`**, Release **`15479.4ms`** (`98` cached pipelines; `EpochReset oldEpoch=1 newEpoch=2 PASS`; `[NRI Error] = 0`).

| Scenario (`1,000` frames) | Config | `cpu p50 / p95 / p99` | `render p50 / p95 / p99` | Pool Bytes (`CPU` / `GPU`) | VRAM (`Start -> Peak -> End`) | Allocs / Clones / Readbacks |
| --- | --- | --- | --- | --- | --- | --- |
| `gpu_128_pooled_instances` (`alive=1536`) | Debug | `1297.5 / 1460.5 / 1584.5us` | `37859.9 / 39760.6 / 41296.8us` | `1,974,272 / 0` | `589,676,544 -> 589,676,544 -> 589,676,544B` (`562 MiB`) | `0 / 0 / 0` |
| `gpu_128_pooled_instances` (`alive=1536`) | Release | `166.5 / 217.7 / 264.7us` | `9502.7 / 10198.5 / 10693us` | `1,974,272 / 0` | `589,676,544 -> 589,676,544 -> 589,676,544B` (`562 MiB`) | `0 / 0 / 0` |
| `gpu_128k_alpha_sorted` (`alive=131072`) | Debug | `94.9 / 118.7 / 172us` | `13725.6 / 15090.9 / 15931.1us` | `0 / 22,544,436` | `614,121,472 -> 614,121,472 -> 614,121,472B` (`585 MiB`) | `0 / 0 / 0` |
| `gpu_128k_alpha_sorted` (`alive=131072`) | Release | `5.4 / 8.3 / 15.1us` | `1942.2 / 2389.1 / 3771.5us` | `0 / 22,544,436` | `614,121,472 -> 614,121,472 -> 614,121,472B` (`585 MiB`) | `0 / 0 / 0` |
| `gpu_512k_additive` (`alive=524288`) | Debug | `91 / 110.4 / 154.7us` | `10390.6 / 11380 / 11746.9us` | `0 / 90,177,588` | `690,733,056 -> 690,733,056 -> 690,733,056B` (`658 MiB`) | `0 / 0 / 0` |
| `gpu_512k_additive` (`alive=524288`) | Release | `6 / 10.2 / 12.6us` | `1446.5 / 1735.2 / 1922.1us` | `0 / 90,177,588` | `690,733,056 -> 690,733,056 -> 690,733,056B` (`658 MiB`) | `0 / 0 / 0` |
| `gpu_jolt_collision_cascade` (`alive=94`) | Debug | `204 / 247.2 / 362us` | `10138.1 / 11024.4 / 11644.9us` | `61,696 / 352,308` | `691,453,952 -> 691,453,952 -> 599,900,160B` (`572 MiB`) | `0 / 0 / 0` |
| `gpu_jolt_collision_cascade` (`alive=94`) | Release | `13.1 / 18.4 / 24.2us` | `1461.5 / 1715.8 / 1908.8us` | `61,696 / 352,308` | `691,453,952 -> 691,453,952 -> 601,079,808B` (`573 MiB`) | `0 / 0 / 0` |
| `gpu_multiview_main_pip_preview` (`3 views`) | Debug | `109.8 / 128.7 / 178.8us` | `35246.2 / 38201.3 / 39978.9us` (`render3v`) | `N/A / 0` | `593,674,240 -> 593,674,240B` (`565 MiB`) | `0 / 0 / 0` |
| `gpu_multiview_main_pip_preview` (`3 views`) | Release | `8 / 11.9 / 17.5us` | `4786.4 / 5344.9 / 6008.8us` (`render3v`) | `N/A / 0` | `594,853,888 -> 594,853,888B` (`566 MiB`) | `0 / 0 / 0` |

---

## 6. Whole-Repository & CTest Regression Gate Results

- **`python scripts/check_architecture.py`**: `PASS` (`Files scanned: 763; CMake files: 27; AXLE_ARCH_CHECK PASS`).
- **`AxleAllTests` Debug build**: `PASS` (`0` errors).
- **`AxleAllTests` Release build**: `PASS` (`0` errors).
- **`AxleAnimationCoreTests` (Debug & Release)**: `PASS` (after removing stray `<Axle/AnimationComponents.hpp>` include from `Tests/src/AnimationCoreTestMain.cpp`).
- **Debug CTest Regression Matrix (`19/19` PASS)**: `MaterialUnitTests`, `VFXUnitTests`, `MaterialGraphStudioUnitTests`, `VFXStudioTests`, `VFXCoreTests`, `VFXGPU_D3D12`, `VFXGPU_Vulkan`, `RHIIndirectFoundation_D3D12`, `RHIIndirectFoundation_Vulkan`, `DetachedRuntimeVFXTests`, `VFXBenchmarkTests`, `AnimationUnitTests`, `ProjectStartupTests`, `PluginDocumentGuardTests`, `AssetFormatUnitTests`, `RenderUnitTests`, `BuildWorkflowFixtureConfigure`, `BuildWorkflowTests`, `VehicleAudioVFXTests`.
- **Release CTest Regression Matrix (`19/19` PASS, `223.66 sec`)**: All 19 tests listed above `PASS` (`100% tests passed, 0 tests failed out of 19`).

---

## 7. Downstream Milestone Handoff Inventories (`M21`, `M22`, `M23`, `M24`, `M26`)

All handoff surface contracts below are compile-time and runtime verified by `VerifyDownstreamHandoffContracts()` in [`Tests/src/Test_VFXBenchmark.cpp`](../../Tests/src/Test_VFXBenchmark.cpp):

| Downstream Milestone | Verified Handoff Surface & Symbols |
| --- | --- |
| **M21 (Decals & Surface Impacts)** | - Collision event bus notifications via `SceneEventBus::Publish("OnVFXCollision", ...)` (`Engine/SceneData/include/Axle/SceneEventBus.hpp`) and Jolt physics cascade dispatch in `SceneVFXSystem` (`Engine/Scene/include/Axle/SceneVFXSystem.hpp`).<br>- Transitive asset dependency closure via `VFXAssetCodec::EnumerateVFXDependencies(const ParticleEffectDefinition&)` (`Engine/VFX/include/Axle/VFXAssetCodec.hpp`).<br>- Deterministic shader prewarm export via `VFXHlslGenerator::ExportPrewarmDescriptors(...)` (`PrewarmKey`, e.g., `vfx_cs_v1_...` in `Engine/VFX/include/Axle/VFXHlslGenerator.hpp`). |
| **M22 (AI / Logic LOD & Significance)** | - Significance evaluation API: `VFXScalability::EvaluateSignificance(...)` returning `VFXSignificanceTier` (`High`, `Medium`, `Low`, etc.) and `TickDivisor` from `VFXSignificancePolicy`, `VFXOffscreenPolicy`, `VFXQualityScaling`, `VFXQualityLevel`, `VFXSignificanceThresholds`, and `VFXSignificanceObserver` (`Engine/VFX/include/Axle/VFXScalability.hpp`).<br>- Generation-safe pooled lifecycle recycling: `VFXInstancePool` (`Acquire`, `Release`, `IsAlive`, `GetRecycleCount`, `VFXInstanceHandle{Slot, Generation}`) (`Engine/VFX/include/Axle/VFXInstancePool.hpp`). |
| **M23 (Audio Event Bus & Spatial Triggers)** | - Zero-allocation `SceneEventBus::Publish(...)` emitting `OnVFXCollision` and `OnVFXFinished` with fixed-size `VFXFixedName` metadata (`Engine/VFX/include/Axle/ParticleSystem.hpp`, `Engine/Scene/src/SceneVFXSystem.cpp`).<br>- Binary indirect & particle/mesh ABI: `sizeof(nri::DrawIndexedDesc) == 20`, `sizeof(RHIVertex3D) == 64`, `sizeof(VFXRenderParticle) == 64`, `sizeof(VFXEmitterHeader) == 128`. |
| **M24 (Destruction / Fracture & Debris)** | - `SceneVFXSystem::SpawnTransientEffect(...)` (`sameAssetFastReuse` zero-alloc pooling) and `EmitBurst(...)` for one-shot fracture debris/dust bursts.<br>- Jolt query/event cap enforcement (`maxQueries=64`, `maxEvents=64` validated at `cpu_jolt_collision_cascade` & `gpu_jolt_collision_cascade`) and Mesh Particle `RHIVertex3D` (`64B`) + `VFXRenderParticle` (`64B`) GPU buffers (`Engine/Renderer/include/Axle/VFXRenderTypes.hpp`). |
| **M26 (Packaging / Shipping / Shader Prewarm)** | - `VFXAssetCodec::EnumerateVFXDependencies` transitive closure + `VFXHlslGenerator::ExportPrewarmDescriptors` deterministic `PrewarmKey` manifest.<br>- Frozen binary ABI layouts: `VFXRenderParticle` (`64B`), `VFXEmitterHeader` (`128B`), `VFXRibbonNode` (`48B`), `nri::DrawIndexedDesc` (`20B`).<br>- Bounded runtime pool telemetry via `SceneVFXSystem::GetTelemetry()` (`VFXRuntimeTelemetry`: `CpuPoolBytes`, `GpuPoolBytes`, `ActiveInstanceCount`, `RecycledInstanceCount`, `PoolClones`). |
