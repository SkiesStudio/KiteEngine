# M54 · Render and Material Performance Hardening, Bindless Unification & Terrain RVT

**Phase 83** · [Roadmap](../../../ROADMAP.md) · [Architecture](ARCHITECTURE.md) · [M50 plan](../MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/PLAN.md) · [M52 plan](../MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/PLAN.md) · [M53 plan](../MILESTONE_53_MATERIAL_EXPRESSION_DOMAINS_AND_SHADING/PLAN.md)

**In progress · 14/24 commits (Wave 0 complete: `P01` `c58eddf5`, `P02` `6323cd9d`, `P03` `c9c61a5f`; Wave 1 complete: `P04` `c66baa93`, `P05` `bdb66b69`, `P06` `17d505b5`, `P07` `260eba2e`, `35eaa0d7`, `e6f5abc5`, `P08` `b1f2b7c7`; Wave 2 complete: `P09` `a85ba1ed`, `P10` `faaf7555`, `P11` `25d7335d`, `P12` `c7dfde64`, `P13` `2cc719fb`, `P14` HEAD).** Milestone 54 systematically eliminates the remaining CPU extraction bottlenecks blocking `M50`, removes the dual-track `space0` descriptor/CBV overhead for custom `MaterialGraph` and Terrain assets via `space9` bindless unification + persistent GPU parameter storage, reconciles `RenderRollout` with live `RenderWorker` and real transient VRAM aliasing, and adds Terrain Runtime Virtual Texturing (RVT) so 4–8 layer terrains scale cleanly to `1440p`/`4K`. It strictly avoids overlapping `M53`'s material domains, custom HLSL, or character/water shading models.

*(Wave 0 baseline evidence recorded at [`evidence/wave0_baseline.json`](evidence/wave0_baseline.json); Wave 1 M50 `1080p` verification recorded at [`evidence/wave1_m50_results.json`](evidence/wave1_m50_results.json); Wave 2 Sandbox bindless/terrain verification recorded at [`evidence/wave2_bindless_terrain_results.json`](evidence/wave2_bindless_terrain_results.json).)*

---

## 1. Prerequisites and Execution Order

- **Non-overlap rule:** `M54` owns performance architecture, RHI/RDG resource flow, CPU extraction, bindless material storage, and Terrain RVT caching. Expression nodes, `Domain` schema v2 (`PostProcess`, `Decal`, `LightFunction`, `UI`, `Volume`), and shading models (`SubsurfaceProfile`, `Eye`, `Hair`, `SingleLayerWater`) remain owned by `M53`.
- **Commit discipline:** Each row (`P01`–`P24`) corresponds to one focused, reviewable local commit with automated CPU/GPU tests registered under `KiteM54*Tests` (labeled `m54` plus `cpu` or `gpu`) verifying D3D12 (DXIL) and Vulkan 1.3 (SPIR-V) parity.
- **Safety invariants:** Keep `256 B` `GPUInstanceData` byte-locked, keep all D3D12 root signatures `<= 64` DWORDs, keep every C++ `.cpp` translation unit `<= 1,000` lines, and preserve `KTPK` v2 `StrictPackageMode` shipping parity (`0` runtime DXC compiles).

| Wave | Priority | Checkpoints | Commits | Required Outcome |
|---|---|---|---:|---|
| **0 · Baselines & Telemetry** | P0 | `P01`–`P03` | 3 | **Completed (`c58eddf5`, `6323cd9d`, `c9c61a5f`)**: Sub-stage extraction/prep/VRAM scopes, frozen baselines, zero steady-state prep allocs |
| **1 · Open-World CPU Hardening** | P0 | `P04`–`P08` | 5 | **Completed (`c66baa93`, `bdb66b69`, `17d505b5`, `260eba2e` + `35eaa0d7`/`e6f5abc5`, `b1f2b7c7`)**: Cached procedural resolve, incremental hierarchy/delta `SceneExtraction` (`extract p95` `3.26`/`3.44 ms`), `<= 1.5 ms` pump cap (`pump p99 <= 1.94 ms`), async proxy decode; Vulkan M50 `1080p` passes (`p95 13.28 ms`), D3D12 `p95 17.84 ms` (`-38.7%`, remaining `+1.17 ms` in `RenderView` carried to Waves 2–3) |
| **2 · Bindless & Instanced Terrain** | P0 | `P09`–`P14` | 6 | **Completed (`a85ba1ed`, `faaf7555`, `25d7335d`, `c7dfde64`, `2cc719fb`, `P14`)**: `space9` `Texture2DArray`, persistent `g_MaterialGraphParamHeap` SSBO, `16 B` root constants + view-shared `space0`/persistent `space9` sets, 1-draw instanced/indirect terrain (`1chunkSpace0=1`, `16chunkSpace0=1`, `BatchedCalls=1`, `CollapsedDraws=15`, Sandbox `SurfaceNormals CPU 0.0471 ms`, `PrepareQueue 0.1326 ms`, `DescUpdate 0.0265 ms`, `0` `[NRI Error]`) |
| **3 · Render Policy & VRAM Aliasing** | P1 | `P15`–`P18` | 4 | Non-history transient aliasing (`>= 30%` VRAM saved), unified `RenderWorker` rollout, `ParallelRecording` gate, `1,000`-frame soak |
| **4 · Terrain RVT** | P1 | `P19`–`P22` | 4 | `TerrainRVTPagePool`, budgeted dirty-tile baking, `O(1)` RVT `TerrainSplatBlend` fast path (`<= 1.0 ms` @ `1440p` 8-layer) |
| **5 · Shipping & Closure** | P0 | `P23`–`P24` | 2 | `ShaderPrewarmer`, `5/5` `verify_runtime_export.py`, `KITE_ARCH_CHECK PASS`, scorecard & closure report |

---

## 2. Commits and Acceptance (`P01`–`P24`)

### Wave 0 · Instrumentation & Frozen Baselines (3/3 Commits Complete)

| ID | Commit Scope | Evidence Required Before Merge |
|---|---|---|
| [x] `P01` (`c58eddf5`) | Add sub-stage profiler scopes in `SceneExtraction*`, `SceneDrawListBuilder*`, `WorldPartitionSystem`, and `RHISceneRendererPasses_TransientSchedule` separating proxy decode, upload, material resolve, and transient target allocation. | Verified in `m54_p01_sculpted` & `m54_p01_flat` captures (`0` visual diff vs baseline `meanLuma = 0.543011` / `0.553351`), `KITE_ARCH_CHECK PASS`. |
| [x] `P02` (`6323cd9d`) | Freeze pre-M54 machine-readable baselines (`scripts/test_m54.py` + `KiteM54PerformanceContractsTests`) across NoTerrain, Checkerboard, 2-Layer/8-Layer Terrain, and M50 `1080p` traversal on D3D12 & Vulkan. | `evidence/wave0_baseline.json` committed; `KiteM54PerformanceContractsTests` (`1/1`) & `unittest scripts/test_m54.py` (`2/2`) PASS. |
| [x] `P03` | Audit and eliminate per-frame heap allocations in steady-state `SceneDrawListBuilder::BuildQueues` / `PrepareQueueResources` via persistent `FrameScratch`, persistent `ParamPatchTables`, and zero-copy `PackedConstants.Buffers` iteration. | Verified via `KiteEditor` `m54_p03_sculpted`, `KiteM54PerformanceContractsTests`, `KiteM29VSMTests`, `TerrainGPUParityTests`, `KiteM51TessellationAndTerrainSyncTests*`, and `KITE_ARCH_CHECK PASS`. |

### Wave 1 · Open-World CPU Extraction & Streaming Hardening (5/5 Commits Complete)

| ID | Commit Scope | Evidence Required Before Merge |
|---|---|---|
| [x] `P04` (`c66baa93`) | Cache `ResolveProceduralMaterialRecord` in [`SceneExtraction_Entities.cpp`](../../../Engine/SceneRendering/src/SceneExtraction_Entities.cpp#L65-L130) by `(MaterialPath, ContentRevision, TextureBindingHash)` eliminating repeated disk inspection and temporary `MaterialComponent::SyncToRHI()`. | Verified via `KITE_ARCH_CHECK PASS`, Release build, `TerrainGPUParityTests`, `KiteM51TessellationAndTerrainSyncTests*` (D3D12+Vulkan), `KiteM54PerformanceContractsTests`. |
| [x] `P05` (`bdb66b69`) | Implement dirty-tracked persistent entity transform/bounds extraction slots (`EntityExtractSlots`) + rig-free fast path in `SceneExtraction` / `SceneExtraction_Visibility`. | Verified via `KITE_ARCH_CHECK PASS`, `KiteM54PerformanceContractsTests`, `KiteM50CullingContractsAndBroadphaseTests`, `KiteM50OpenWorldScaleScorecardTests`, `KiteM29BExtractionAndDeltaUploadTests` (D3D12+Vulkan). |
| [x] `P06` (`17d505b5`) | Enforce a `<= 1.5 ms/frame` time-sliced deadline + EMA group-cost guard in `WorldPartitionSystem_Lifecycle` (`Mutate`) and optimize `OptimizeBroadPhase` triggers. | Verified via `KITE_ARCH_CHECK PASS`, `KiteM54PerformanceContractsTests`, `KiteM50WorldPartitionStreamingTests`, `KiteM50OpenWorldScaleScorecardTests`. |
| [x] `P07` (`260eba2e`) | Split `StaticHLODResources::DecodePayload` onto `JobSystem` async tasks (`<= 4` dispatches, `<= 1` RHI upload per frame) before publishing cell readiness receipts. | Verified via `KITE_ARCH_CHECK PASS`, CPU `KiteM50*`, and `KiteM50OpenWorldScaleScorecardTests_GPU_D3D12` & `_Vulkan` (`2/2` PASS). |
| [x] `P08` (`35eaa0d7`, `e6f5abc5`, `b1f2b7c7`) | Add `KiteM54ExtractionAndStreamingTests`, eliminate per-entity `HierarchyDirty` rebuilds / `ProxyMembers` miss scans / over-reservation (`exact visibleReserve`), and archive M50 `1080p` Wave 1 trial results (`evidence/wave1_m50_results.json`). | `5/5` CPU tests PASS; Vulkan M50 `1080p` PASS (`p95 13.28 ms`, `p99 13.95 ms`, `pump p99 1.93 ms`, `0 >50ms`); D3D12 clears `pump p99 1.94 ms`, `p99 20.71 ms`, `0 >50ms`, and `p95 17.84 ms` (`-38.7%`, `+1.17 ms` gap in `RenderView` carried to Waves 2–3). |

### Wave 2 · Unified Bindless Custom `MaterialGraph` & Instanced Terrain (6/6 Commits Complete)

| ID | Commit Scope | Evidence Required Before Merge |
|---|---|---|
| [x] `P09` (`a85ba1ed`) | Extend `RHIBindlessRegistry` (`space9`) with a `Texture2DArray` bindless descriptor table + `1x1x1` fallback at slot `0` across D3D12 & Vulkan. | `<= 64`-DWORD root signatures preserved; bindless array table validates cleanly with NRI Validation ON on both backends. |
| [x] `P10` (`faaf7555`) | Extend `BindlessEligibility` in `MaterialGraphProgram` and `MaterialGraphRuntime` to route `Texture2DArray`-backed graphs (`M_TerrainSplat`, layered graphs) onto `space9` bindless. | `M_TerrainSplat` compiles and binds on `space9` bindless parity path on DXIL & SPIR-V with zero visual drift (`PSNR >= 45 dB`). |
| [x] `P11` (`25d7335d`) | Introduce Persistent Custom Material Parameter SSBO (`ByteAddressBuffer`/`StructuredBuffer`) with dirty-slot delta upload, replacing transient per-frame custom CBVs in `SceneDrawListBuilder_SortAndPrepare.cpp`. | Steady-state custom CBV allocation count drops to `0`; live parameter and scalar override mutations update GPU slots cleanly within 1 frame. |
| [x] `P12` (`c7dfde64`) | Pass `MaterialSlotIndex` via root constants / per-instance metadata for bindless custom forward draws, removing per-frame `space0` `DescriptorSet` allocation and `RHIResourceService` validation churn. | `RHI::DescriptorUpdate` calls stay flat when adding custom `MaterialGraph` meshes or terrain chunks; `0` stale descriptor handles across create/edit/destroy. |
| [x] `P13` (`2cc719fb`) | Add instanced draw batching for terrain chunks sharing `M_TerrainSplat` (per-instance `Model` + `ChunkSliceIndex` buffer collapsing `16+` chunk draws into `1` instanced draw in `SurfaceNormalPrepass` & `OpaqueAndSky`). | `16` terrain chunks execute in `1` instanced draw call in both prepass and opaque forward pass with identical depth/normal/color output. |
| [x] `P14` (`HEAD`) | Add `KiteM54BindlessMaterialAndTerrainTests` (CPU + D3D12/Vulkan GPU parity + Sandbox `Test.kitescene` benchmark), keep `SubsurfaceObjectKey == 0` for non-SSS `MaterialGraph` draws, and persist `m_CustomSpace9Sets` / reusable sets across frames in `SceneDrawListBuilder`. | `5/5` CPU + `3/3` GPU parity tests PASS (`0` `[NRI Error]`); `16`-chunk `M_TerrainSplat` `1chunkSpace0=1` / `16chunkSpace0=1`, `BatchedCalls=1`, `CollapsedDraws=15`, D3D12<->Vulkan `Terrain16=92.04 dB`, `PathAInstanced=120 dB`; Sandbox `SurfaceNormals CPU=0.0471 ms`, `PrepareQueue=0.1326 ms`, `DescUpdate=0.0265 ms` (`evidence/wave2_bindless_terrain_results.json`). |

### Wave 3 · Product Render Policy, Live `RenderWorker` & Transient VRAM Aliasing (4 Commits)

| ID | Commit Scope | Evidence Required Before Merge |
|---|---|---|
| `P15` | Migrate eligible non-history intermediate scene render targets in `RHISceneRendererPasses_TransientSchedule.cpp` to `RenderGraph` v2 placed/aliased transient memory. | `MemoryTelemetry` proves `>= 30%` reduction in transient target VRAM peak at `1080p` and `1440p` on D3D12 & Vulkan with `PSNR = 120 dB` output identity. |
| `P16` | Reconcile [`RenderRollout.cpp`](../../../Engine/SceneRendering/src/RenderRollout.cpp) with M37B's live pipelined `RenderWorker` default across `KiteEditor` and `KiteRuntime`, keeping `--sync-render` as the deterministic opt-out fallback. | Both pipelined default and `--sync-render` modes start cleanly, update resize/DPI/ImGui safely, and report accurate `RENDER_PRODUCT_POLICY` telemetry. |
| `P17` | Evaluate `ParallelCommandRecording` on post-Wave 1–2 Open-World `1080p`: enable scoped parallel recording if `CommandRecordMs p95 > 2.0 ms`, otherwise retire dead `ParallelRecording` policy scaffolding cleanly. | Measured A/B `CommandRecordMs` archive justifies either activation or removal with zero half-wired policy flags left behind. |
| `P18` | Add `KiteM54RenderPolicyAndAliasingTests` + run `1,000`-frame D3D12/Vulkan soak and `ScopedRHIFault` `DEVICE_LOST` recovery with aliasing + `RenderWorker` enabled. | `0` `[NRI Error]`, `0 B` VRAM delta over 1,000 frames, clean `DeviceEpoch` recovery after injected fault. |

### Wave 4 · Terrain Runtime Virtual Texturing (RVT) (4 Commits)

| ID | Commit Scope | Evidence Required Before Merge |
|---|---|---|
| `P19` | Implement `TerrainRVTPagePool` (LWC camera-centered virtual page tables + LRU physical `Albedo/Roughness` and `Normal/ORM` atlases) mirroring VSM/`VirtualSplatPagePool` residency discipline. | Unit + GPU residency tests pass page allocation, LRU eviction, LWC origin rebase (`±50 km`), and `0` VRAM growth over camera orbits. |
| `P20` | Implement budgeted per-frame dirty/new RVT page splat baking pass and hook M33/M43 sculpt strokes and spline carves to invalidate touched RVT tile bounds. | Max bake budget per frame respected (`<= 1.5 ms`); live sculpt/carve updates terrain pixels cleanly within budgeted frames. |
| `P21` | Add `O(1)` RVT cache sampling fast path to `TerrainSplatBlend` in [`BuiltinMaterialLowerings.cpp`](../../../Engine/Asset/src/BuiltinMaterialLowerings.cpp) with automatic seamless fallback to direct splat when uncached or disabled. | Visual parity (`PSNR >= 40 dB`) between direct 8-layer splat and cached RVT; zero black/stale tiles on rapid camera cuts. |
| `P22` | Add `KiteM54TerrainRVTTests` (CPU + D3D12/Vulkan GPU parity + 8-layer `1440p` Terrain benchmark). | 8-layer `1440p` Terrain `OpaqueAndSky` GPU `<= 1.0 ms` in steady state on RTX 3070 D3D12 & Vulkan; `0` `[NRI Error]`. |

### Wave 5 · Shipping Integration & Closure (2 Commits)

| ID | Commit Scope | Evidence Required Before Merge |
|---|---|---|
| `P23` | Register `ShaderPrewarmer::AuditM54HardeningShaders`, verify `python scripts/check_architecture.py --root .`, run `verify_runtime_export.py` (`5/5` `StrictPackageMode`), and verify pre-M54 legacy scenes. | `KITE_ARCH_CHECK PASS` (`0` violations), every `.cpp` TU `<= 1,000` lines, `5/5` Shipping export cases pass with `0` runtime DXC compiles, legacy scenes unchanged. |
| `P24` | Publish `docs/reviews/M54_PERFORMANCE_HARDENING_SCORECARD.md` and `docs/reviews/M54_CLOSURE_REPORT.md` indexing all `P01`–`P23` commits, before/after tables, and explicit `NOT RUN` ledger items. | All 24 checkpoints checked with commit SHAs and artifacts; `ROADMAP.md` and [`docs/milestones/README.md`](../README.md) promoted cleanly. |

---

## 3. Promotion Checklist

- [ ] **Open-World Pacing** — M50 `1080p` High traversal meets `p95 <= 16.67 ms`, `p99 <= 25.0 ms`, `pump p99 <= 2.0 ms`, `0` frames `> 50 ms` on D3D12 & Vulkan.
- [ ] **Material & Terrain Cost** — Textured Terrain `prep <= 0.55 ms`, `+0` custom `Desc` per chunk, 8-layer `1440p` RVT `OpaqueAndSky <= 1.0 ms`.
- [ ] **VRAM & Rollout Policy** — Transient aliasing saves `>= 30%` non-history VRAM; `RenderRollout` reflects live product configuration with `0` dead flags.
- [ ] **Compatibility & Shipping** — `check_architecture.py` `0` violations, `TU <= 1,000` lines, `5/5` `verify_runtime_export.py`, `1,000`-frame zero-leak D3D12/Vulkan soaks pass; manual GUI / untested GPU vendors marked `NOT RUN` if absent.

## 4. Out of Scope (Owned Elsewhere)

- Material domains (`DeferredDecal` graphs, `PostProcess`, `LightFunction`, `UI`, `Volume`), `TextureObject`, `Custom HLSL`, `SubsurfaceProfile`, `Eye`, `Hair`, `SingleLayerWater`, and `ShaderComplexity` view mode remain in **`M53`**.
- Manual artist visual sign-off for `M52 Wave 2` remains tracked independently in [`M52_CLOSURE_REPORT.md`](../../reviews/M52_CLOSURE_REPORT.md).
