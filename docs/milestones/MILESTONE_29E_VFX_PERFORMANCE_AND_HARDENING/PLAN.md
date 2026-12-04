# Milestone 29E — VFX Performance, Concurrency & GPU Compute Hardening Plan

- **Status:** Proposed — zero hard dependency on [M28](../MILESTONE_28_SCENE_RENDERING/PLAN.md) or [M29](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md); executes **in parallel with [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md), [M29C](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/PLAN.md), and [M29D](../MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/PLAN.md)** ahead of [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) (`(M29B || M29C || M29D || M29E) → M30`), coordinating cleanly with M29B's `VFXTranslucentPass.cpp` split & `AsyncComputeQueue` scheduling. Execution starts only when explicitly released.
- **Execution Structure:** **3 Release Waves / 6 Batches (`M29E-A0`..`M29E-C2`) / 12 Atomic Checkpoints (`M29E-A0.1` → `M29E-C2.2`)** across Phases `58E.0`–`58E.2`, covering all **10 canonical requirements (`C29E-01`..`C29E-10`)**.
- **Baseline:** Post-M20 (pure-CPU `Kite::VFX`, `space7` vertex-pulling, `VFXGpuUberCS`, `VFXProgramIR`), M22 (`enkiTS` & significance tiers), M23 (`space3` Clustered Forward+), [M24](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/PLAN.md) (`MemoryTelemetryRegistry`), [M25](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/PLAN.md) (file decomposition discipline), and [M32](../MILESTONE_32_WIND_ENVIRONMENT/PLAN.md) (`KiteSampleEngineWind`).
- **Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).
- **Watchdog Governance:** Wrap every multi-second build, CTest, capture, benchmark, and export command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...`, use `-j 8` for builds & pure-CPU (`-L cpu`) tests, keep `-L gpu` tests sequential (`-j 1`), and keep default CTest assertions lean per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Release Waves, Non-Goals & Handoffs

1. **Wave 0 (`M29E-A0`–`A1`, Phase `58E.0`) — Modularity, `enkiTS` CPU Parallelism, `O(1)` Ribbons & Compact `ParticlePool`:** Mechanically split [`SceneVFXSystem.cpp`](../../../Engine/Scene/src/SceneVFXSystem.cpp) (`2,114` lines) and [`ParticleEffectSerializer.cpp`](../../../Engine/VFX/src/ParticleEffectSerializer.cpp) (`1,096` lines) to `<= 1,000`-line TUs; remove obsolete [`Particle.hlsl`](../../../Engine/Resources/Shaders/Particle.hlsl); move [`VFXCompileQueue`](../../../Engine/SceneRendering/src/VFXCompileQueue.cpp) from standalone `std::thread` onto `enkiTS`; parallelize CPU emitter `Update()`, [`VFXRenderPlanner::PackPoolParticles()`](../../../Engine/SceneRendering/src/VFXRenderPlanner.cpp#L50), and `BuildSortedIndices()` via `enkiTS`; fix `O(N²)` [`VFXRibbonBuilder.cpp`](../../../Engine/VFX/src/VFXRibbonBuilder.cpp) with hash lookup + ring buffers; and convert [`ParticlePool.cpp`](../../../Engine/VFX/src/ParticlePool.cpp) optional 3D/custom channels to lazy allocation (`~35%–45%` RAM savings on 2D billboards).
2. **Wave 1 (`M29E-B1`–`B2`, Phase `58E.1`) — Live `ExposedParam` CBV, Stage-Batched GPU Sim, `DispatchIndirect` & Wave Prefix-Sum:** Decouple `ExposedParam` runtime values from `StructuralHash` / DXC recompiles via dynamic `u_VFXExposedParams[16]` CBVs; refactor [`VFXSimulationPass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXSimulationPass.cpp) to stage-batched dispatch (`<= 4` barriers/frame regardless of emitter count) + `DispatchIndirect` on live counts + wave/group prefix-sum atomics in [`VFXGpuUberCS.hlsl`](../../../Engine/Resources/Shaders/VFXGpuUberCS.hlsl) + cached descriptor sets (`0` per-frame `cbBytes` allocs).
3. **Wave 2 (`M29E-C1`–`C2`, Phase `58E.2`) — GPU Radix Sort, `space3` Clustered Lighting & M30 Handoff:** Compact visible indices before sorting and replace Bitonic Sort in [`VFXViewPreparePass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXViewPreparePass.cpp) / [`VFXViewPrepareCS.hlsl`](../../../Engine/Resources/Shaders/VFXViewPrepareCS.hlsl) with a 4-pass 8-bit **GPU Radix Sort**; wire [`VFXParticleUber.hlsl`](../../../Engine/Resources/Shaders/VFXParticleUber.hlsl) (`StandardPBR` & `VolumetricWrap`) to M23/M29B **`space3` Clustered Lighting** (`<= 64` DWORDs); verify D3D12/Vulkan Debug+Release parity (`check_architecture.py` `0` violations, `verify_runtime_export.py` `5/5`); and archive `docs/reviews/M29E_CLOSURE_REPORT.md` feeding **M30** and Era 6 **M39**.

**Explicit Non-Goals:** GPU `CurlNoise`, `ForceFields`, GPU Depth/Analytic Collision, 1D Curve/Gradient LUT + `SampleCurve`/`SampleGradient` lowering, GPU Ribbons/Sub-Emitters, Half-Res Particles, Dynamic Particle Lights, FlowMap Flipbooks, `.fga` Vector Fields, GPU Mesh/Skeletal Sampling, and `Beam`/`Decal` outputs are explicitly owned by [**M39 Visual FX 2.0**](../MILESTONE_39_VFX_SYSTEM_2_0/PLAN.md). (`VFXTranslucentPass.cpp` splitting and `AsyncComputeQueue` RDG scheduling stay cleanly owned by [**M29B**](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md).)

**Cross-Milestone Handoffs:**
- Parallel-safe with [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md), [M29C](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/PLAN.md), and [M29D](../MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/PLAN.md) (`0` calendar delay to **M30**).
- Feeds fast parallel CPU simulation, zero-recompile `ExposedParam` shaders, stage-batched `DispatchIndirect` GPU sim, 128K GPU Radix Sort, and `space3` clustered VFX shading into [**M30 Performance Rollout**](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) and [**M39 Visual FX 2.0**](../MILESTONE_39_VFX_SYSTEM_2_0/PLAN.md).

---

## 2. Atomic Checkpoint Schedule (`M29E-A0.1`..`M29E-C2.2`)

### Wave 0 — Modularity, `enkiTS` CPU Parallelism, `O(1)` Ribbons & Compact `ParticlePool` (`M29E-A0.1`..`M29E-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29E-A0.1** | `C29E-01` | [`Engine/Scene/src/SceneVFXSystem.cpp`](../../../Engine/Scene/src/SceneVFXSystem.cpp), [`Engine/VFX/src/ParticleEffectSerializer.cpp`](../../../Engine/VFX/src/ParticleEffectSerializer.cpp), `Engine/Resources/Shaders/` ([`Particle.hlsl`](../../../Engine/Resources/Shaders/Particle.hlsl) retired) | Split `SceneVFXSystem.cpp` (`2,114` lines -> `<= 1,000`-line TUs) and `ParticleEffectSerializer.cpp` (`1,096` lines -> `<= 1,000`-line TUs); delete dead `Particle.hlsl`; all M20/M32 VFX tests remain green. |
| **M29E-A0.2** | `C29E-01`, `C29E-03` | [`Engine/SceneRendering/src/VFXCompileQueue.cpp`](../../../Engine/SceneRendering/src/VFXCompileQueue.cpp), `Engine/Scene/src/VFXSimulationDriver.cpp`, [`Engine/SceneRendering/src/VFXRenderPlanner.cpp`](../../../Engine/SceneRendering/src/VFXRenderPlanner.cpp) | Move `VFXCompileQueue` from standalone `std::thread` onto `enkiTS`; parallelize CPU emitter `Update()`, `PackPoolParticles()`, and `BuildSortedIndices()` across `enkiTS` workers with deterministic commit matching serial results bit-for-bit. |
| **M29E-A1.1** | `C29E-02` | [`Engine/VFX/include/Kite/VFXRibbonBuilder.hpp`](../../../Engine/VFX/include/Kite/VFXRibbonBuilder.hpp), [`Engine/VFX/src/VFXRibbonBuilder.cpp`](../../../Engine/VFX/src/VFXRibbonBuilder.cpp), [`Engine/VFX/include/Kite/ParticlePool.hpp`](../../../Engine/VFX/include/Kite/ParticlePool.hpp), [`Engine/VFX/src/ParticlePool.cpp`](../../../Engine/VFX/src/ParticlePool.cpp) | Replace `std::find_if` + `erase(begin())` in `VFXRibbonBuilder` with `O(1)` trail hash map + fixed circular ring buffer; convert `Scale3D`/`Orientations3D`/`AngularVelocities3D`/`CustomData` in `ParticlePool` to lazy-allocated auxiliary channels (`~35%–45%` 2D billboard RAM reduction + M24 telemetry). |
| **M29E-A1.2** | `C29E-01`..`C29E-03` | [`Tests/CMakeLists.txt`](../../../Tests/CMakeLists.txt), `Tests/src/Test_M29ECpuVfxConcurrency.cpp` | Add `KiteM29ECpuVfxConcurrencyTests` verifying serial-vs-`enkiTS` CPU sim/pack/sort exact parity, `O(1)` `VFXRibbonBuilder` scaling at `1,000` trails, lazy `ParticlePool` memory delta, and `VFXCompileQueue` cancellation safety. |

### Wave 1 — Live `ExposedParam` CBV, Stage-Batched GPU Sim, `DispatchIndirect` & Wave Prefix-Sum (`M29E-B1.1`..`M29E-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29E-B1.1** | `C29E-05` | [`Engine/VFX/include/Kite/VFXProgramIR.hpp`](../../../Engine/VFX/include/Kite/VFXProgramIR.hpp), [`Engine/VFX/src/VFXProgramIR.cpp`](../../../Engine/VFX/src/VFXProgramIR.cpp), [`Engine/VFX/src/VFXHlslGenerator.cpp`](../../../Engine/VFX/src/VFXHlslGenerator.cpp), `Engine/Scene/` | Route `ExposedParam` nodes through runtime `u_VFXExposedParams[16]` CBV bindings (`SlotIndex`, `ComponentMask`); exclude parameter values from `StructuralHash` (`0` DXC recompiles on runtime parameter changes). |
| **M29E-B1.2** | `C29E-04` | [`Engine/SceneRendering/src/Passes/VFXSimulationPass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXSimulationPass.cpp), `Engine/SceneRendering/src/Passes/VFXSimulationPass.hpp` | Refactor `VFXSimulationPass` from per-emitter barriers to stage-batched waves (`<= 4` barriers across all emitters), dispatch `UpdateAndCompactCS` / `FinalizeIndirectCS` via `DispatchIndirect` on live counts, reuse persistent CB staging, and cache stable pool descriptor sets. |
| **M29E-B2.1** | `C29E-04` | [`Engine/Resources/Shaders/VFXGpuUberCS.hlsl`](../../../Engine/Resources/Shaders/VFXGpuUberCS.hlsl), [`Engine/VFX/src/VFXHlslGenerator.cpp`](../../../Engine/VFX/src/VFXHlslGenerator.cpp) | Optimize `UpdateAndCompactCS` / `SpawnCS` atomics via SM 6.0 `WaveActiveCountBits`/`WavePrefixCountBits` (with groupshared fallback) reducing global `InterlockedAdd` contention by `>= 16×` across D3D12 DXIL & Vulkan SPIR-V. |
| **M29E-B2.2** | `C29E-04`, `C29E-05` | [`Tests/CMakeLists.txt`](../../../Tests/CMakeLists.txt), `Tests/src/Test_M29EGpuSimAndExposedCBV.cpp` | Add `KiteM29EGpuSimAndExposedCBVTests` verifying invariant `Alive + Free == Capacity` under wave prefix-sum + `DispatchIndirect`, `0` shader recompiles when mutating `ExposedParam`, and barrier/dispatch count reduction across `32` concurrent GPU emitters (`0` validation errors). |

### Wave 2 — GPU Radix Sort, `space3` Clustered Lighting & M30 Handoff (`M29E-C1.1`..`M29E-C2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29E-C1.1** | `C29E-06` | [`Engine/SceneRendering/src/Passes/VFXViewPreparePass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXViewPreparePass.cpp), [`Engine/Resources/Shaders/VFXViewPrepareCS.hlsl`](../../../Engine/Resources/Shaders/VFXViewPrepareCS.hlsl) | Compact visible particle entries before sorting, replace `O(N log² N)` Bitonic Sort with compact 4-pass 8-bit **GPU Radix Sort** (`DispatchIndirect`), and eliminate per-frame `cbSlices` allocation. |
| **M29E-C1.2** | `C29E-07`, `C29E-08` | [`Engine/Resources/Shaders/VFXParticleUber.hlsl`](../../../Engine/Resources/Shaders/VFXParticleUber.hlsl), [`Engine/SceneRendering/src/Passes/VFXTranslucentPass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXTranslucentPass.cpp) | Replace brute-force `16` Point + `16` Spot light loops in `StandardPBR` & `VolumetricWrap` with M23/M29B **`space3` Clustered Light Lists** under `<= 64` Root DWORDs (`0` push constants) + M24 telemetry updates. |
| **M29E-C2.1** | `C29E-06`..`C29E-09` | [`Tests/CMakeLists.txt`](../../../Tests/CMakeLists.txt), `Tests/src/Test_M29ERadixSortAndClusteredVFX.cpp`, [`scripts/verify_runtime_export.py`](../../../scripts/verify_runtime_export.py), [`scripts/check_architecture.py`](../../../scripts/check_architecture.py) | Add `KiteM29ERadixSortAndClusteredVFXTests` verifying exact back-to-front `128K` Radix Sort ordering + `PSNR >= 40 dB` multi-light clustered VFX parity on D3D12 & Vulkan; verify `check_architecture.py` (`0` violations) & `verify_runtime_export.py` (`5/5`). |
| **M29E-C2.2** | `C29E-10` | `docs/reviews/M29E_CLOSURE_REPORT.md` | Archive `M29E_CLOSURE_REPORT.md` with measured Before/After CPU tick, Ribbon, `ExposedParam` compile count, `VFXSimulation`/`VFXViewPrepare` GPU ms, and dense clustered overdraw baselines feeding **M30** and Era 6 **M39**. |

---

## 3. Canonical Requirement Traceability Matrix (`C29E-01`..`C29E-10`)

| Req ID | Requirement Summary | Owning Checkpoints | Arch § | Verification Suite | Status |
|---|---|---|---|---|---|
| `C29E-01` | Mechanical split of `SceneVFXSystem.cpp` (`2,114`L) & `ParticleEffectSerializer.cpp` (`1,096`L); retire `Particle.hlsl` | `M29E-A0.1`, `M29E-A0.2` | §1.1 | `KiteM29ECpuVfxConcurrencyTests` | Pending |
| `C29E-02` | `O(1)` hash + circular ring buffer `VFXRibbonBuilder` & lazy 3D/custom channels in `ParticlePool` | `M29E-A1.1`, `M29E-A1.2` | §1.2, §4.1 | `KiteM29ECpuVfxConcurrencyTests` | Pending |
| `C29E-03` | `enkiTS`-parallel CPU emitter `Update()`, `PackPoolParticles()`, `BuildSortedIndices()` & `VFXCompileQueue` | `M29E-A0.2`, `M29E-A1.2` | §1.1, §4.2 | `KiteM29ECpuVfxConcurrencyTests` | Pending |
| `C29E-04` | Stage-batched `VFXSimulationPass` (`<= 4` barriers/frame), `DispatchIndirect`, wave prefix-sum & cached descriptors | `M29E-B1.2`, `M29E-B2.1`, `M29E-B2.2` | §1.3, §4.3 | `KiteM29EGpuSimAndExposedCBVTests` | Pending |
| `C29E-05` | Live `u_VFXExposedParams[16]` CBV bindings (`0` DXC recompiles when editing/overriding parameters) | `M29E-B1.1`, `M29E-B2.2` | §1.4, §4.2 | `KiteM29EGpuSimAndExposedCBVTests` | Pending |
| `C29E-06` | Compact-before-sort 4-pass 8-bit **GPU Radix Sort** replacing Bitonic Sort up to `131,072` particles | `M29E-C1.1`, `M29E-C2.1` | §1.5, §4.4 | `KiteM29ERadixSortAndClusteredVFXTests` | Pending |
| `C29E-07` | M23/M29B `space3` Clustered Lighting in `VFXParticleUber.hlsl` (`<= 64` DWORDs, `0` push constants) | `M29E-C1.2`, `M29E-C2.1` | §1.6, §4.4 | `KiteM29ERadixSortAndClusteredVFXTests` | Pending |
| `C29E-08` | Multi-light (`>= 64` Point/Spot) `PSNR >= 40 dB` D3D12/Vulkan parity & `VFXPools` telemetry accuracy | `M29E-C1.2`, `M29E-C2.1` | §1.6, §2 | `KiteM29ERadixSortAndClusteredVFXTests` | Pending |
| `C29E-09` | Zero layer violations (`check_architecture.py`), clean validation layers & Strict VFS `verify_runtime_export.py` (`5/5`) | `M29E-C2.1` | §2 | `ArchitectureBoundaryChecks`, `verify_runtime_export.py` | Pending |
| `C29E-10` | Published `docs/reviews/M29E_CLOSURE_REPORT.md` feeding **M30** and Era 6 **M39** | `M29E-C2.2` | §1.6, §4.5 | `M29E_CLOSURE_REPORT.md` | Pending |

---

## 4. Verification & Acceptance Gates

1. **Zero Layer Violations:** `python scripts/check_architecture.py --root .` passes with **0 allowances** (`Engine/VFX` links only `Core` + `Asset`).
2. **CPU Concurrency, `O(1)` Ribbon & `0` Recompile Gate:** `enkiTS` CPU sim/pack/sort matches serial baseline bit-for-bit; `1,000`-trail ribbons scale linearly without `vector::erase(begin())` shifts; `ParticlePool` lazy allocation cuts 2D billboard memory by `>= 35%`; live `ExposedParam` mutations trigger `0` DXC shader recompilations.
3. **GPU Compute & Clustered Visual Parity:** `VFXSimulationPass` keeps invariant `Alive + Free == Capacity` with `<= 4` global barriers per frame; `128K` GPU Radix Sort matches exact back-to-front depth ordering; `space3` clustered `VFXParticleUber.hlsl` achieves `PSNR >= 40 dB` vs reference across D3D12 & Vulkan with `0` validation errors.
4. **Shipping Runtime Export:** `python scripts/verify_runtime_export.py` passes **5/5** Strict VFS checks across Debug & Release.
