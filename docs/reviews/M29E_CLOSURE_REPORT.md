# Milestone 29E Closure Report — VFX Performance, Concurrency & GPU Compute Hardening

- **Branch:** `refactor/editor-ui`
- **Structure:** `3` Release Waves / `6` Batches (`M29E-A0`..`M29E-C2`) / `12` Atomic Checkpoints (`M29E-A0.1`..`M29E-C2.2`) across Phases `58E.0`–`58E.2`
- **Status:** **Completed & Verified** (`C29E-01`..`C29E-10`; Debug `verify_runtime_export.py` and interactive Editor GUI session inspection explicitly marked `NOT RUN`)
- **Specifications:** [`PLAN.md`](../milestones/MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/PLAN.md) · [`ARCHITECTURE.md`](../milestones/MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/ARCHITECTURE.md)

---

## 1. Checkpoint Commit Summary

| Checkpoint | Commit SHA | Summary |
|---|---|---|
| Spec Refinement | `94197b5b` | Refined M29D & M29E `PLAN.md` and `ARCHITECTURE.md` specifications against codebase audit. |
| `M29E-A0.1` | `396d6c2a` | Split `SceneVFXSystem.cpp` (`2,114` lines) -> `SceneVFXSystemInternal.hpp`, `VFXInstanceRegistry.cpp`, `VFXSimulationDriver.cpp`, `VFXTelemetryCollector.cpp`; split `ParticleEffectSerializer.cpp` (`1,096` lines) -> `ParticleEffectSerializerInternal.hpp`, `ParticleEffectSerializer.cpp`, `ParticleEffectDeserializer.cpp`; deleted legacy `Particle.hlsl`. |
| `M29E-A0.2` | `566e1a42` | Moved `VFXCompileQueue` from detached `std::thread` onto `enkiTS` `JobSystem::Dispatch` + deadlock-safe `Handle.Wait()`; parallelized `VFXRenderPlanner::PackPoolParticles()` (`>= 512`) and `BuildSortedIndices()` (`>= 2,048`) via `JobSystem::ParallelFor`; refactored `VFXSimulationDriver::TickFixed()` into 3-phase deterministic budget partitioning + serial event publish. |
| `M29E-A1.1` | `e21d1254` | Replaced `VFXRibbonBuilder` `std::find_if` + `erase(begin())` with `O(1)` `std::unordered_map` slot recycling + fixed circular ring buffers; converted 4 optional `ParticlePool` blocks (`3DTransform` `41 B`, `CustomData` `16 B`, `UVFlipbook` `32 B`, `ColorMultiplier` `16 B` = `105 B` of `241 B/particle`) to lazy allocation with `MemoryDomain::VFXPools` telemetry. |
| `M29E-A1.2` | `b312da91` | Fixed `thread_local workItems` lambda capture in `VFXSimulationDriver.cpp` (explicit raw pointer capture), added `KITE_API` exports on `ParticlePool`/`VFXRenderPlanner`, and added `Tests/src/Test_M29ECpuVfxConcurrency.cpp` (`KiteM29ECpuVfxConcurrencyTests`). |
| `M29E-B1.1` | `a4f3d9a0` | Added `VFXExposedParamBinding` / `kVFXMaxExposedParamSlots = 16`, excluded `DefaultValue.*` from `ComputeStructuralHash`, expanded `VFXGpuUberParams` (`256 B -> 768 B` with `u_VFXExposedParams[16]` + `u_BridgeSliceAndReserved`; keeping `VFXDrawConstants` at `256 B`), emitted CBV reads + `BridgeSpawnOffset` in `VFXHlslGenerator.cpp` & `VFXGpuUberCS.hlsl`, and wired `ResolvedBlackboard` overrides in `SceneExtraction.cpp` / `VFXSimulationPass.cpp`. |
| `M29E-B1.2` | `b751b78f` | Stage-batched `VFXSimulationPass::Record()` into Waves 0–5 (`<= 4` barriers/frame) using dual compute pipeline layouts (`m_LayoutWriteArgs` vs `m_LayoutIndirectDispatch`) and `SimDispatchArgsBuffer` `DispatchIndirect`; cached stable UAV descriptor sets per `{PoolKey, BufferGeneration}`, reused persistent `m_ScratchCBBytes`, and tracked GPU pools in `MemoryDomain::VFXPools`. |
| `M29E-B2.1` | `ee34f035` | Eliminated early `return`s in `UpdateAndCompactCS` and `SpawnCS` (`VFXGpuUberCS.hlsl` & `VFXHlslGenerator.cpp`) for uniform control flow and added SM 6.0 `WaveActiveCountBits` / `WavePrefixCountBits` / `WaveIsFirstLane` / `WaveReadLaneFirst` prefix-sum atomics (+ `#if defined(KITE_VFX_NO_WAVE_INTRINSICS)` groupshared fallback). |
| `M29E-B2.2` | `25f33e95` | Added `Tests/src/Test_M29EGpuSimAndExposedCBV.cpp` (`KiteM29EGpuSimAndExposedCBVTests`) verifying 32 concurrent GPU emitters (`Alive + Free == Capacity`, steady `barriers <= 4`), live `ExposedParam` CBV (`1` DXC compile across 10 edits + GPU particle readback change), and `BridgeSpawnOffset` multi-emitter isolation on D3D12 & Vulkan. |
| `M29E-C1.1` | `bd29095c` | Replaced `O(N log^2 N)` Bitonic Sort in `VFXViewPrepareCS.hlsl` & `VFXViewPreparePass.hpp/.cpp` with compact-before-sort (`ViewCullAndKeyCS` wave compaction into `SortBufferA`) + 4-pass 8-bit **GPU Radix Sort** (`BuildRadixArgsCS`, `RadixHistogramCS`, `RadixPrefixScanCS`, `RadixScatterCS`, `12` dispatches via dual-layout `DispatchIndirect` on `SortBufferA`/`SortBufferB`), persistent `m_ScratchCBSlices`, `VFXPools` telemetry, and synced `ShaderPrewarmer.cpp`. |
| `M29E-C1.2` | `a2b6bae8` | Wired M23/M29B `space3` clustered light lists (`ClusteredLightingCommon.hlsli` `t1..t4`) into `VFXParticleUber.hlsl` (`StandardPBR` & `VolumetricWrap`, supporting overflow fallback + legacy `b2` fallback) and `VFXTranslucentPass` (`DescriptorSetCount = 5`, `17 <= 64` DWORDs, pool-owned `Space3Set`, `UpdateSlotTelemetry`), plus `RHISceneRenderer` test hooks. |
| `M29E-C2.1` | `5d5b580f` | Finalized `VFXViewPreparePass::Declare` `ArgumentBuffer` access on `RadixDispatchArgsBuffer` and added `Tests/src/Test_M29ERadixSortAndClusteredVFX.cpp` (`KiteM29ERadixSortAndClusteredVFXTests`) validating `131,072`-particle full & ~50%-culled Radix Sort permutation/depth order and `72`-light clustered VFX parity (`PSNR = 100 dB`) across D3D12 & Vulkan. |

---

## 2. Canonical Requirement Traceability (`C29E-01`..`C29E-10`)

| Req ID | Verification Evidence | Result |
|---|---|---|
| `C29E-01` | Split `SceneVFXSystem.cpp` & `ParticleEffectSerializer.cpp` (`<= 998` lines/TU, measured in §4) and deleted obsolete `Particle.hlsl` (`396d6c2a`) | **PASS** |
| `C29E-02` | `KiteM29ECpuVfxConcurrencyTests`: `VFXRibbonBuilder` `1,000` trails x `60` steps (`11.6779 ms/tick` Debug, `0.809175 ms/tick` Release); `ParticlePool` 10K lazy 2D = `1,360,000 B` vs full `2,410,000 B` (`43.5685%` savings) | **PASS** |
| `C29E-03` | `KiteM29ECpuVfxConcurrencyTests` serial-vs-`enkiTS` CPU sim/pack/sort exact parity & `VFXCompileQueue` cancellation safety (`b312da91`, Debug & Release PASS) | **PASS** |
| `C29E-04` | `KiteM29EGpuSimAndExposedCBVTests` Debug & Release on D3D12 & Vulkan: `32` concurrent emitters `max steady barriers = 4`, `Alive + Free == Capacity`, `IndirectInstanceNum == AliveCount` | **PASS** |
| `C29E-05` | `KiteM29EGpuSimAndExposedCBVTests` Debug & Release on D3D12 & Vulkan: `ExposedParam DXC compile count = 1` across `10` live mutations (`0` recompiles) | **PASS** |
| `C29E-06` | `KiteM29ERadixSortAndClusteredVFXTests` Debug & Release on D3D12 & Vulkan: `131,072`-particle full visible (`visible = 131,072`) and frustum-culled (`visible = 27,902`, compacted before sort), monotonic back-to-front keys & world `distSq`, bijective permutation | **PASS** |
| `C29E-07` | `VFXTranslucentPass::GetReflectionAudit()`: `0` push constants, `6` root descriptors, `5` descriptor sets (with `space3` `t1..t4`), `17 <= 64` DWORDs (`5d5b580f`) | **PASS** |
| `C29E-08` | `KiteM29ERadixSortAndClusteredVFXTests` `72` lights (`48` Point + `24` Spot): `StandardPBR` (`clusteredLit = 20,680`, `PSNR = 100 dB`) and `VolumetricWrap` (`clusteredLit = 22,149`, `PSNR = 100 dB`) across D3D12 & Vulkan + `VFXPools` telemetry (`25,841,880 B` active at 128K sort) | **PASS** |
| `C29E-09` | `check_architecture.py --root .` (`969` files, `0` violations), Debug & Release full builds & CPU/GPU tests (`0` validation errors), `verify_runtime_export.py` Release **5/5** Strict VFS pass | **PASS** |
| `C29E-10` | Archived `docs/reviews/M29E_CLOSURE_REPORT.md` feeding **M30** and Era 6 **M39** | **PASS** |

---

## 3. Observed Metrics & Verification Matrix

- **Architecture Boundary Check (`python scripts/check_architecture.py --root .`):**
  - `Files scanned: 969; CMake files: 36; KITE_ARCH_CHECK PASS` (`0` violations).
- **Full Builds (`Ninja Multi-Config`, `-j 8`):**
  - Debug: `65/65` steps passed (`22.17 s`).
  - Release: `154/154` steps passed (`181.78 s`).
- **CPU CTest Regression Gate (`-j 8`, Debug `10.90 s`, Release `9.69 s`):**
  - `ArchitectureBoundaryChecks`: PASS (`4.73 s` Debug, `4.32 s` Release)
  - `ReflectionAndSerializationTests`: PASS (`1.96 s` Debug, `0.22 s` Release)
  - `WindFieldUnitTests`: PASS (`10.89 s` Debug, `9.68 s` Release)
  - `KiteM29ECpuVfxConcurrencyTests`: PASS (`1.30 s` Debug, `0.15 s` Release)
  - Measured in `KiteM29ECpuVfxConcurrencyTests`:
    - `VFXRibbonBuilder` (`1,000` trails × `60` steps): Debug `700.675 ms` (`11.6779 ms/tick`), Release `48.5505 ms` (`0.809175 ms/tick`).
    - `ParticlePool` (`10,000` capacity): 2D billboard lazy allocation = `1,360,000 B` vs full 3D/CustomData/UVFlipbook/ColorMultiplier = `2,410,000 B` (**`43.5685%` RAM reduction**).
- **GPU CTest Gate — `KiteM29EGpuSimAndExposedCBVTests` (`-j 1`, `EnableValidation = true`):**
  - Debug: **PASS** (`170.52 s`); Release: **PASS** (`146.59 s`).
  - Direct3D 12: `32` emitters `max steady barriers = 4`; `ExposedParam` `DXC compile count = 1` across `10` live edits; `Alive + Free == Capacity`; `0` validation errors.
  - Vulkan 1.3: `32` emitters `max steady barriers = 4`; `ExposedParam` `DXC compile count = 1` across `10` live edits; `Alive + Free == Capacity`; `0` validation errors.
- **GPU CTest Gate — `KiteM29ERadixSortAndClusteredVFXTests` (`-j 1`, `EnableValidation = true`):**
  - Debug: **PASS** (`175.87 s`); Release: **PASS** (`156.48 s`).
  - Direct3D 12 & Vulkan 1.3 (identical metrics across both backends, `0` validation errors):
    - Root Signature Audit: `0` push constants, `6` root descriptors, `5` descriptor sets (`space1`, `space2`, `space5`, `space7`, `space3`), `17` DWORDs (`<= 64`).
    - `128K` GPU Radix Sort (full visible): `visible = 131,072`, `indirectInst = 131,072`, `VFXPoolsCurrentBytes = 25,841,880 B`, monotonic back-to-front depth order & exact bijection.
    - `128K` GPU Radix Sort (camera inside emitter volume): `visible = 27,902` (frustum-culled and compacted into `SortBufferA` prior to radix sort).
    - `72`-light Clustered VFX Parity (`48` Point + `24` Spot, lights `16..71` in view):
      - `StandardPBR`: `legacyLit = 0`, `clusteredLit = 20,680`, `meanLuma = 0.127665`, `PSNR = 100 dB` vs forced overflow-fallback reference.
      - `VolumetricWrap`: `legacyLit = 0`, `clusteredLit = 22,149`, `meanLuma = 0.234599`, `PSNR = 100 dB` vs forced overflow-fallback reference.
- **Shipping Runtime Export Gate (`python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --configuration Release`):**
  - **5/5 PASS** (`1422.61 s`): `empty`, `vehicle`, `spline`, `terrain`, `project` (packaged preflight `0`, imports `0`, DX12 `0`, Vulkan `0`, Strict VFS `missing-package 1`).
- **Explicit `NOT RUN` Items:**
  - Debug-configuration `verify_runtime_export.py` run (`Release` 5/5 executed; `ShaderPrewarmer.cpp` is configuration-agnostic).
  - Interactive live Editor GUI inspection (`KiteEditor` viewport interaction).

---

## 4. Measured File Line Counts (`M29E-A0.1` Splits & Core VFX TUs)

| File | Measured Lines | Notes |
|---|---|---|
| [`Engine/Scene/src/SceneVFXSystemInternal.hpp`](../../Engine/Scene/src/SceneVFXSystemInternal.hpp) | `133` | Split from `SceneVFXSystem.cpp` (`2,114` -> 4 files) |
| [`Engine/Scene/src/VFXInstanceRegistry.cpp`](../../Engine/Scene/src/VFXInstanceRegistry.cpp) | `713` | `<= 1,000`-line TU ceiling met |
| [`Engine/Scene/src/VFXSimulationDriver.cpp`](../../Engine/Scene/src/VFXSimulationDriver.cpp) | `998` | `<= 1,000`-line TU ceiling met |
| [`Engine/Scene/src/VFXTelemetryCollector.cpp`](../../Engine/Scene/src/VFXTelemetryCollector.cpp) | `294` | `<= 1,000`-line TU ceiling met |
| [`Engine/VFX/src/ParticleEffectSerializerInternal.hpp`](../../Engine/VFX/src/ParticleEffectSerializerInternal.hpp) | `136` | Split from `ParticleEffectSerializer.cpp` (`1,096` -> 3 files) |
| [`Engine/VFX/src/ParticleEffectSerializer.cpp`](../../Engine/VFX/src/ParticleEffectSerializer.cpp) | `414` | `<= 1,000`-line TU ceiling met |
| [`Engine/VFX/src/ParticleEffectDeserializer.cpp`](../../Engine/VFX/src/ParticleEffectDeserializer.cpp) | `480` | `<= 1,000`-line TU ceiling met |
| [`Engine/VFX/src/VFXRibbonBuilder.cpp`](../../Engine/VFX/src/VFXRibbonBuilder.cpp) | `286` | `O(1)` hash + circular ring buffers |
| [`Engine/VFX/src/ParticlePool.cpp`](../../Engine/VFX/src/ParticlePool.cpp) | `383` | Lazy 4-block allocation + telemetry |
| [`Engine/SceneRendering/src/VFXCompileQueue.cpp`](../../Engine/SceneRendering/src/VFXCompileQueue.cpp) | `506` | `enkiTS` backed compilation queue |
| [`Engine/SceneRendering/src/VFXRenderPlanner.cpp`](../../Engine/SceneRendering/src/VFXRenderPlanner.cpp) | `272` | Parallel pack & sort over `enkiTS` |
| [`Engine/SceneRendering/src/Passes/VFXViewPreparePass.cpp`](../../Engine/SceneRendering/src/Passes/VFXViewPreparePass.cpp) | `712` | Compact-before-sort 4-pass GPU Radix Sort |
| [`Engine/SceneRendering/src/Passes/VFXSimulationPass.cpp`](../../Engine/SceneRendering/src/Passes/VFXSimulationPass.cpp) | `1,036` | Stage-batched waves + dual layout `DispatchIndirect` |

---

## 5. Cross-Milestone Handoff (M30 & M39)

- **Feeds Milestone 30 (Performance Rollout):** Provides lock-free parallel CPU particle sim/pack/sort, `43.6%` 2D billboard pool memory savings, zero-recompile `u_VFXExposedParams[16]` CBV, `<= 4`-barrier `DispatchIndirect` GPU simulation, compacted `128K` 4-pass GPU Radix Sort, and `space3` clustered VFX shading (`PSNR = 100 dB`, `17` Root DWORDs).
- **Feeds Era 6 Milestone 39 (Visual FX 2.0):** Retains clean `VFXProgramIR` / `VFXHlslGenerator` / `space7` / `space3` contracts ready for curve LUT lowering, GPU depth collision, event rings, half-res offscreen compositing, and dynamic particle lights (`VFXTranslucentPass.cpp` decomposition and hardware `AsyncComputeQueue` RDG scheduling remain cleanly owned by **M29B**).
