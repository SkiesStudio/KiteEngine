# Milestone 29E — VFX Performance, Concurrency & GPU Compute Hardening Architecture

- **Status:** Proposed (`Phase 58E.0`–`58E.2` — `3` Release Waves / `6` Batches `M29E-A0`..`M29E-C2` / `12` Atomic Checkpoints `M29E-A0.1`..`M29E-C2.2`, covering `10` Canonical Requirements `C29E-01`..`C29E-10`).
- **Baseline:** Post-M20 (pure-CPU `Kite::VFX`, `space7` vertex-pulling, [`VFXGpuUberCS.hlsl`](../../../Engine/Resources/Shaders/VFXGpuUberCS.hlsl), [`VFXProgramIR`](../../../Engine/VFX/include/Kite/VFXProgramIR.hpp)), M22 (`enkiTS` parallelism & significance tiers), M23 (`space3` Clustered Forward+ light lists), [M24](../MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/ARCHITECTURE.md) (`MemoryTelemetryRegistry` `VFXPools`), [M25](../MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/ARCHITECTURE.md) (mechanical god-file decomposition pattern), and [M32](../MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) (`KiteSampleEngineWind` CPU/GPU parity).
- **Scheduling & Ownership:** Zero hard dependency on **M28** or **M29**; executes **in parallel with [M29B (Render Hardening)](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md), [M29C (Animation Perf)](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/ARCHITECTURE.md), and [M29D (Physics Perf)](../MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/ARCHITECTURE.md)** ahead of [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) (`(M29B || M29C || M29D || M29E) → M30`), adding **0 calendar delay** to M30. Preserves a crisp ownership boundary with M29B (**M29B** owns splitting [`VFXTranslucentPass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXTranslucentPass.cpp) `2,750` lines & `AsyncComputeQueue` RDG scheduling, while **M29E** owns `Engine/VFX`, [`SceneVFXSystem.cpp`](../../../Engine/Scene/src/SceneVFXSystem.cpp), [`VFXRenderPlanner.cpp`](../../../Engine/SceneRendering/src/VFXRenderPlanner.cpp), [`VFXCompileQueue.cpp`](../../../Engine/SceneRendering/src/VFXCompileQueue.cpp), `VFXSimulationPass`/`VFXViewPreparePass` compute algorithms & [`VFXParticleUber.hlsl`](../../../Engine/Resources/Shaders/VFXParticleUber.hlsl) clustered lighting) and feeds high-throughput primitives directly into Era 6 [`M39 Visual FX 2.0`](../MILESTONE_39_VFX_SYSTEM_2_0/ARCHITECTURE.md).
- **Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & 6 Resolved VFX Performance Bottlenecks

KiteEngine's M20 VFX pipeline already maintains pure-CPU module isolation (`Engine/VFX` links only `Core` + `Asset`), bounded Free-Stack + `AliveA`/`AliveB` GPU pools, `space7` vertex-pulling, and significance budgeting. **Milestone 29E** eliminates the **6 structural CPU and GPU hot-path bottlenecks** uncovered across `Engine/VFX`, `Engine/Scene`, and `Engine/SceneRendering`:

1. **Mechanical Decomposition, Legacy Cleanup & `enkiTS` CPU Parallelism (`C29E-01`, `C29E-03`):**
   - [`SceneVFXSystem.cpp`](../../../Engine/Scene/src/SceneVFXSystem.cpp) (`2,114` lines) and [`ParticleEffectSerializer.cpp`](../../../Engine/VFX/src/ParticleEffectSerializer.cpp) (`1,096` lines) exceed the `<= 1,000`-line TU threshold, obsolete [`Particle.hlsl`](../../../Engine/Resources/Shaders/Particle.hlsl) (`319` lines) lingers alongside [`VFXParticleUber.hlsl`](../../../Engine/Resources/Shaders/VFXParticleUber.hlsl), [`VFXCompileQueue`](../../../Engine/SceneRendering/src/VFXCompileQueue.cpp#L43-L45) spawns an isolated `std::thread`, and all CPU particle simulation (`TickFixed`), packing (`PackPoolParticles`), and sorting (`BuildSortedIndices`) run single-threaded with scalar kinematics.
   - *Resolution:* Split `SceneVFXSystem.cpp` (`VFXInstanceRegistry.cpp`, `VFXSimulationDriver.cpp`, `VFXTelemetryCollector.cpp`) and `ParticleEffectSerializer.cpp` to `<= 1,000`-line TUs; retire legacy [`Particle.hlsl`](../../../Engine/Resources/Shaders/Particle.hlsl); route `VFXCompileQueue` compilation onto `enkiTS` worker jobs; dispatch independent CPU emitter simulation, `VFXRenderPlanner::PackPoolParticles()`, and `BuildSortedIndices()` across `enkiTS` worker threads with deterministic ordered commit.

2. **`O(1)` Ribbon Builder & Compact Lazy `ParticlePool` (`C29E-02`):**
   - [`VFXRibbonBuilder.cpp`](../../../Engine/VFX/src/VFXRibbonBuilder.cpp#L87-L167) matches active trails via linear **`std::find_if`** (`O(active × trails)`) and prunes aged nodes via **`std::vector::erase(begin())`** shifts each tick. Meanwhile [`ParticlePool.cpp`](../../../Engine/VFX/src/ParticlePool.cpp#L170-L285) allocates **24 separate `std::vector` channels** (`~377 B/particle`) including 3D orientation/scale and custom data for every simple 2D billboard pool, swapping all 24 vectors on `Kill()`.
   - *Resolution:* Replace linear trail scan with an `O(1)` open-addressed/hash lookup `(VFXRibbonTrailKey -> slot)` and fixed-capacity ring buffers for trail nodes (`0` front-erasure shifts); segregate optional 3D transform (`Scale3D`, `Orientations3D`, `AngularVelocities3D`) and `CustomData` arrays inside [`ParticlePool.hpp`](../../../Engine/VFX/include/Kite/ParticlePool.hpp) into lazy-allocated sub-blocks initialized only when `Has3DTransform` / `CustomData` is active (**`~35%–45%` CPU RAM & `Kill()` copy savings** for standard billboards).

3. **Stage-Batched GPU Simulation, `DispatchIndirect` & Wave Prefix-Sum (`C29E-04`):**
   - [`VFXSimulationPass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXSimulationPass.cpp#L681-L750) loops per GPU emitter firing up to `5` compute dispatches (`PrepareTickCS(1,1,1)` → `UpdateAndCompactCS` → `ReserveSpawnCS(1,1,1)` → `SpawnCS` → `FinalizeIndirectCS`), emitting a full **`DispatchGlobalComputeBarrier`** between every step (`~160` barriers for `40` emitters), always dispatching full `PoolCapacity` (`poolGroups`) regardless of low live particle counts, and issuing per-thread global `InterlockedAdd` calls in [`VFXGpuUberCS.hlsl`](../../../Engine/Resources/Shaders/VFXGpuUberCS.hlsl#L245-L286).
   - *Resolution:* Reorganize `VFXSimulationPass` into **stage-batched waves** (run `PrepareTickCS` across all emitters → `1` barrier → `UpdateAndCompactCS` via **`DispatchIndirect`** sized from live `PrevAlive` counts → `1` barrier → `ReserveSpawnCS`/`SpawnCS` → `FinalizeIndirectCS` via `DispatchIndirect`), aggregate `FreeStack` & `AliveB` atomics per threadgroup via `WaveActiveCountBits`/`WavePrefixCountBits` (with portable groupshared fallback), and eliminate per-frame `cbBytes` heap allocation & redundant `UpdateBufferRange` writes on stable pools.

4. **Zero-Recompile Live `ExposedParam` Uniform Buffer (`C29E-05`):**
   - [`VFXProgramIR.cpp`](../../../Engine/VFX/src/VFXProgramIR.cpp#L253-L262) hashes literal `ExposedParam` values into `StructuralHash`, and [`VFXHlslGenerator.cpp`](../../../Engine/VFX/src/VFXHlslGenerator.cpp#L77-L80) bakes `ExposedParam` values as HLSL literals—forcing full DXC recompile stalls whenever gameplay/scripts adjust a parameter.
   - *Resolution:* Exclude parameter *values* (retaining only parameter *slot/type/order*) from `StructuralHash`, pack runtime parameters (`<= 16` `float4` slots) into a dynamic `u_VFXExposedParams[16]` region inside `VFXGpuUberParams` / `VFXDrawConstantsBuffer`, and emit CBV reads in [`VFXHlslGenerator.cpp`](../../../Engine/VFX/src/VFXHlslGenerator.cpp) (`0` DXC recompilations on parameter overrides).

5. **Compact-Before-Sort GPU Radix Sort (`C29E-06`):**
   - [`VFXViewPreparePass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXViewPreparePass.cpp#L509-L565) runs an `O(N log² N)` Bitonic Sort across padded `SortCapacity` (`~47` barriers per emitter at `131,072` particles + per-frame `cbSlices` vector allocation).
   - *Resolution:* Compact visible particles in [`VFXViewPrepareCS.hlsl`](../../../Engine/Resources/Shaders/VFXViewPrepareCS.hlsl) before sorting, replace Bitonic Sort with a **4-pass 8-bit GPU Radix Sort** executed via `DispatchIndirect` over actual `VisibleCount` (`~3×–6×` faster at `32K–131K` particles), and replace per-frame `cbSlices` with persistent preallocated scratch storage.

6. **`space3` Clustered Lighting in [`VFXParticleUber.hlsl`](../../../Engine/Resources/Shaders/VFXParticleUber.hlsl) & Telemetry (`C29E-07`..`C29E-10`):**
   - [`VFXParticleUber.hlsl`](../../../Engine/Resources/Shaders/VFXParticleUber.hlsl#L409-L489) evaluates brute-force linear loops over `16` Point + `16` Spot lights per pixel across both `StandardPBR` and `VolumetricWrap` shading models on the highest-overdraw pass in the frame.
   - *Resolution:* Wire [`VFXParticleUber.hlsl`](../../../Engine/Resources/Shaders/VFXParticleUber.hlsl) & `VFXTranslucentPass` directly into M23/M29B **`space3` Clustered Light Lists** (matching `SurfaceLightingCommon.hlsli` within `<= 64` DWORDs and `0` push constants), validate multi-light D3D12/Vulkan parity, publish CPU/GPU pool & dispatch metrics to M24 telemetry, and hand dense `128K` VFX baselines directly to **M30**.

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

All Milestone 29E changes strictly obey [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) (`0` allowances):

| Layer | Module(s) | Owns in M29E | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core`, `Asset` (`OBJECT`) | `MemoryTelemetryRegistry` `VFXPools` tracking for lazy `ParticlePool` allocations, `AssetManager` dependencies. | `RHI`, `Renderer`, `Scene`, `VFX` |
| **Level 2** | `VFX`, `Renderer` (`OBJECT`) | **Pure-CPU `Engine/VFX`:** split `ParticleEffectSerializer.cpp`, `O(1)` ring-buffer `VFXRibbonBuilder`, compact lazy `ParticlePool`, live `ExposedParam` slot IR (`VFXProgramIR` / `VFXHlslGenerator`), **zero RHI/Scene/Jolt linkage**. **`Renderer`:** updated `RenderVFX` parameter table types within `<= 64` DWORDs. | `RHI`, `Scene`, `SceneRendering`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | Modularized `<= 1,000`-line `SceneVFXSystem` TUs, `enkiTS`-parallel CPU emitter `Update()` orchestration with deterministic commit, live `ExposedParam` upload marshaling. | `SceneRendering`, GPU/RHI headers |
| **Level 4** | `SceneRendering` (`Engine/SceneRendering`) | `enkiTS`-parallel `VFXRenderPlanner` pack/sort, `enkiTS`-backed `VFXCompileQueue`, stage-batched `VFXSimulationPass` + `DispatchIndirect` + wave prefix-sum (`VFXGpuUberCS.hlsl`), compact GPU Radix Sort (`VFXViewPreparePass` + `VFXViewPrepareCS.hlsl`), `space3` clustered lighting in `VFXParticleUber.hlsl`, deletion of obsolete `Particle.hlsl`. *(Defers `VFXTranslucentPass.cpp` mechanical split & `AsyncComputeQueue` RDG scheduling cleanly to M29B.)* | `<imgui.h>`, `Editor` |
| **Level 5** | `Runtime`, `Tests` | `KiteM29ECpuVfxConcurrencyTests`, `KiteM29EGpuSimAndRadixSortTests`, `KiteM29EClusteredVfxLightingTests`, Strict VFS `verify_runtime_export.py` `5/5`. | Direct `VFX` access to `Jolt/` |

---

## 3. Data-Flow Architecture

```mermaid
flowchart LR
    subgraph CPUFast ["Parallel CPU VFX (enkiTS + Compact Pools)"]
        Pools["Lazy Compact ParticlePool + Ring-Buffer Ribbons"] -->|"Parallel Update & Pack"| SimPack["enkiTS CPU Sim + Pack + Sort"]
    end

    subgraph GPUSim ["Stage-Batched GPU Sim (VFXSimulationPass)"]
        Params["Live ExposedParam CBV (0 DXC Recompiles)"] --> Batched["Stage-Batched DispatchIndirect + Wave Prefix-Sum"]
        SimPack -->|"Bridge Spawns"| Batched
    end

    subgraph ViewRender ["Radix Sort & Clustered Shading"]
        Batched -->|"Alive Indices"| Radix["Compact + 4-Pass GPU Radix Sort (VFXViewPrepareCS)"]
        Radix -->|"space7 Indirect + space3 Clusters"| Shade["VFXParticleUber.hlsl Clustered Lighting"]
    end
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.5`) & Explicit Non-Goals

### 4.1 `O(1)` Ribbon Ring Buffer & Lazy `ParticlePool` (`M29E-A1.1`)
- **`VFXRibbonBuilder`:** Store `std::unordered_map<VFXRibbonTrailKey, uint32_t, TrailKeyHash> m_KeyToSlot` mapping keys in `O(1)` amortized time with free-slot recycling, and convert `TrailState::Samples` into a preallocated circular buffer (`head`, `count`, `capacity = MaxNodesPerTrail`) eliminating `erase(begin())` shifts (`<= 0.1 ms` at `1,000` trails × `64` nodes).
- **`ParticlePool`:** Core 2D channels (`Positions`, `Velocities`, `Colors`, `Sizes`, `Rotations`, `Ages`, `Lifetimes`, `UVs`, `UIDs`) allocate eagerly; 3D orientation/scale and `CustomData` vectors stay empty (`0 B`) until first `Has3DTransform` / non-zero `CustomData` write, with `Kill()` conditionally swapping only allocated auxiliary channels.

### 4.2 Zero-Recompile `ExposedParam` CBV & `VFXCompileQueue` (`M29E-B1.1`, `M29E-A0.2`)
- **Slot Table Contract:** `VFXEffectCompiler::CompileEmitter()` emits a deterministic mapping table `std::vector<VFXExposedParamBinding>` assigning each `ExposedParam` in `ParticleEffectDefinition` to `(SlotIndex [0..15], ComponentMask, DefaultVec4)`. Changing default or override values mutates `u_VFXExposedParams[slot]` at runtime without bumping `StructuralHash` or re-invoking DXC.
- **Worker Pool Unification:** `VFXCompileQueue` replaces its private `std::thread` with `enkiTS` task submission while preserving `SemanticRevision` coalescing and `CancelSession()` guarantees.

### 4.3 Stage-Batched GPU Simulation & Wave Prefix-Sum (`M29E-B1.2`, `M29E-B2.1`)
- **Stage Batching:** Within a single `VFXSimulationPass::Record()`, record all active GPU emitters across `PrepareTickCS` → `1` global compute barrier → `UpdateAndCompactCS` (`DispatchIndirect`) → `1` barrier → `ReserveSpawnCS` → `1` barrier → `SpawnCS` → `1` barrier → `FinalizeIndirectCS` (`DispatchIndirect`), slashing global barrier count from `~5 * N` to `<= 4` per frame.
- **Wave Prefix-Sum & Descriptor Caching:** `VFXGpuUberCS.hlsl` uses SM 6.0 `WaveActiveCountBits` / `WavePrefixCountBits` (with shared-memory subgroup fallback) so at most 1 lane per wave/group issues `InterlockedAdd` on `g_Counters[1]` and `g_FreeCount[0]`. Stable pools retain cached UAV descriptor sets across frames instead of rebuilding `UpdateBufferRange` every tick.

### 4.4 GPU Radix Sort & `space3` Clustered Lighting (`M29E-C1.1`, `M29E-C1.2`)
- **Radix Sort Contract:** `VFXViewPrepareCS.hlsl` compacts visible particle keys during `ViewCullAndKeyCS` (discarding frustum-culled entries before sorting), writes an indirect dispatch count for visible items, and runs a 4-pass 8-bit parallel radix sort (`histogram` → `prefix scan` → `scatter`) producing identical back-to-front ordering in `<= 12` dispatches with bounded preallocated scratch slices.
- **Clustered Lighting Contract:** [`VFXParticleUber.hlsl`](../../../Engine/Resources/Shaders/VFXParticleUber.hlsl) consumes M23/M29B `space3` clustered light buffers (`g_ClusteredLightGrid`, `g_ClusteredLightIndices`, `g_ClusteredLights`) under `<= 64` Root DWORDs (`0` push constants), capping or matching D3D12/Vulkan visual output (`PSNR >= 40 dB`) without brute-force 32-light per-pixel loops.

### 4.5 Explicit Non-Goals & Coordinated Boundaries
- **Deferred to [M39 Visual FX 2.0](../MILESTONE_39_VFX_SYSTEM_2_0/ARCHITECTURE.md):** GPU `CurlNoise`, GPU `ForceFields`, GPU Depth-Buffer & Analytic Collision, 1D Curve/Gradient LUT Atlas + `SampleCurve`/`SampleGradient` lowering, GPU Ribbons, GPU-to-GPU Sub-Emitters, `RateOverDistance`/`Prewarm` on GPU, Half-Res/Quarter-Res Offscreen Particles + Bilateral Upsample, Dynamic Particle Lights, Motion-Vector Flipbooks, 3D `.fga` Vector Fields, GPU Mesh/Skeletal Surface Sampling, and `Beam`/`Decal` outputs.
- **Owned by [M29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md):** Mechanical splitting of [`VFXTranslucentPass.cpp`](../../../Engine/SceneRendering/src/Passes/VFXTranslucentPass.cpp) (`2,750` lines) and scheduling `VFXSimulationPass` onto hardware `AsyncComputeQueue`.
