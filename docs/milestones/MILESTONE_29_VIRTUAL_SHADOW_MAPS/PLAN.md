# Milestone 29 — Cluster-DAG Virtual Shadow Maps & Compute Skeletal Nanite Plan

- **Status:** Proposed — execution starts only at the explicitly released wave, batch, or checkpoint range.
- **Execution Structure:** **5 Release Waves / 10 Batches (`M29-A0`..`M29-E2`) / 16 Atomic Checkpoints (`M29-A0.1` → `M29-E2.2`)** across Phases `58.0`–`58.4`, covering all **14 canonical requirements (`C29-01`..`C29-14`)**.
- **Baseline:** Post-M26 ([Nanite Virtual Geometry](../MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/PLAN.md): quantized `CDAG` v2, Multi-Pass `DispatchIndirect` BVH culling, `FixedSlotPagePool` + `VPAG` streaming, `R64_UINT` / 64-bit `InterlockedMin` SW raster, `R32_UINT` `packedVisID`, and two-stage `VisMaterialEvaluate` + `VisDeferredLighting`) and compatible with [M28 Advanced Scene Rendering](../MILESTONE_28_SCENE_RENDERING/PLAN.md).
- **Architecture Specification:** [`ARCHITECTURE.md`](ARCHITECTURE.md).
- **Watchdog Governance:** Wrap every multi-second build, CTest, native GPU capture, benchmark, and soak command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` per [`GEMINI.md`](../../../GEMINI.md).

---

## 1. Executive Summary, Scope, Non-Goals & Cross-Milestone Handoffs

Milestone 29 delivers **Cluster-DAG Virtual Shadow Maps (VSM)** and **Opt-In Compute-Deformed Skeletal Nanite** directly atop M26's virtualized geometry and two-stage Visibility Buffer architecture:

1. **Wave 0 (`M29-A0`–`A1`, Phase `58.0`) — VSM ABI, Toroidal Clipmaps & Depth-Driven `VSMMarkPages`:** Freeze `VirtualShadowMapData.hpp`, `BackendFeature::{VirtualShadowMaps, ComputeSkeletalNanite}`, and `<= 64`-DWORD Root Signatures; allocate `16K × 16K` virtual shadow page tables (`128 × 128` pages) backed by a bounded `4K × 4K` `R32_UINT` physical page pool (`1,024` physical pages = `64 MB`); implement toroidal page-aligned directional clipmaps and priority-tiered `VSMMarkPages` reading `SceneDepth`.
2. **Wave 1 (`M29-B1`–`B2`, Phase `58.1`) — Page Caching, Dirty Flag Pyramid & Multi-View Cluster-DAG Shadow Raster:** Implement static/dynamic physical page LRU caching, selective invalidation (toroidal scroll strips, M22 `SceneTransformHistory` moved bounds, WPO/skeletal bounds, `VPAG` page upgrades), hierarchical dirty-page flag pyramid, Multi-Pass `DispatchIndirect` VSM shadow culling (+ `VPAG` page feedback), and hybrid 32-bit `InterlockedMin` Standard-Z SW + HW Cluster-DAG tile shadow rasterization (including `Cutout` and `WPO`).
3. **Wave 2 (`M29-C1`–`C2`, Phase `58.2`) — Receiver-Plane Bias, Soft `R32_UINT` Shadow Filtering & Parity Gate:** Implement receiver-plane + normal-offset bias and virtual-space soft shadow filtering (`PCF`/`PCSS`/`SMRT` over `R32_UINT` physical pages) wired into `VisDeferredLighting`, `ForwardPBR`, and `MaterialSurface` with clean M23 CSM/Local Atlas fallback; validate `>= 90%` static & toroidal moving-camera cache hit, local-light overflow safety, and `0` RHI validation errors (`KiteM29VSMTests`).
4. **Wave 3 (`M29-D1`–`D2`, Phase `58.3`) — Opt-In Compute-Deformed Skeletal Nanite (`ComputeDeformedArenaVisBuffer`):** Implement `ComputeSkinningArena` (`VisBufferSkeletalSkin.hlsl`) writing frame-ringed `TransientDeformedArena` (`RHICompletionToken` lifetime), conservative per-cluster AABB/bounding-sphere refits, and dynamic bone-scale error scaling; integrate `kClusterFlagDeformedArena` across HW/SW VisBuffer, `VisMaterialEvaluate` (temporal motion vectors), and VSM shadow rasterization while keeping standard rigs on `space6` Forward+.
5. **Wave 4 (`M29-E1`–`E2`, Phase `58.4`) — VSM/Skeletal Diagnostics, `AssetLinter` `G005`–`G006` & Integrated Scorecard:** Extend `NaniteVisualizeMode` (`VirtualShadowPages`, `VirtualShadowCacheHit`, `SkeletalNaniteClusters`) + Editor controls, add Cooker `AssetLinter` `G005`–`G006`, execute the `10M+`-triangle + VSM + Skeletal Nanite multi-backend Debug/Release scorecard (`KiteM29ScorecardTests`), verify `CPUForward` compatibility fallback and `verify_runtime_export.py` (`KTPK` v2), and archive `M29_VSM_AND_SKELETAL_SCORECARD.md` & `M29_CLOSURE_REPORT.md`.

**Non-Goals:** Hardware Ray Traced shadows (`RT-01`..`RT-09`) remain owned by deferred M16 Ray Tracing *(archived in Git)*; changing M26's static `FixedSlotPagePool` format or breaking M28 DBuffer/Octahedral slots is out of scope.

**Cross-Milestone Handoffs:**
- Consumes M26 `CDAG` v2, Multi-Pass `DispatchIndirect` BVH culling, `FixedSlotPagePool` (`VPAG`), `VisBufferDepthExport` (`SceneDepth`), and `VisDeferredLighting`, plus M22 `SceneTransformHistory` and M19 `g_SkinBonePalette` (`space6`). Keep VSM implementation modular inside dedicated `VirtualShadowMap*` files ahead of [Milestone 29B](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md)'s `IRenderFeature` decomposition.
- Feeds production Virtual Shadow Maps, optional skeletal Nanite, and VSM/Skeletal telemetry along **`M29 → (M29B || M29C) → M30`**: directly into [Milestone 29B (Render Architecture Hardening, Concurrency & Transient VRAM)](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md) (which modularizes `Engine/SceneRendering`, enables physical transient aliasing across VSM targets, and schedules compute/copy queues), [Milestone 29C (Animation Performance, Compression & Modularity)](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/PLAN.md) (`48 B` `SkeletalVertex` unpack parity inside `VisBufferSkeletalSkin.hlsl` + SIMD crowd scaling), [M30 Performance Rollout](../MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md), [Milestone 37](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/PLAN.md) (Rect/Disk Area Light VSM soft shadow extension and coarsest-`CDAG` multi-cascade DDGI raster capture acceleration), and [Milestone 38](../MILESTONE_38_ANIMATION_SYSTEM_2_0/PLAN.md) (GPU Morph Targets & Dual Quaternion Skinning on `ComputeDeformedArenaVisBuffer`).

---

## 2. Release Waves & Atomic Checkpoint Schedule

### Wave 0 — VSM ABI, Toroidal Clipmaps & Depth-Driven `VSMMarkPages` (`M29-A0.1`..`M29-A1.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29-A0.1** | `C29-01` | `VirtualShadowMapData.hpp`, `RenderBackendPolicy.hpp/.cpp`, `GeometryVisibilityPolicy.cpp`, `Tests/` | Freeze `VirtualShadowMapData.hpp` structs/constants (`16K × 16K` virtual pages, `128 × 128` tile size, `4K × 4K` physical `R32_UINT` pool = `1,024` pages), add `BackendFeature::{VirtualShadowMaps, ComputeSkeletalNanite}`, verify `<= 64`-DWORD Root Signatures and zero collision with M28/M26 register spaces (`KiteM29ContractAndPolicyTests`). |
| **M29-A1.1** | `C29-02` | `VirtualShadowMapManager.*`, `VSMClipmapLayout.cpp` | Implement virtual page table allocation (`128 × 128` entries per directional clipmap / local light), bounded `4K × 4K` `R32_UINT` physical page pool, and toroidal page-aligned light-space snapping math (`ClipmapPageOffset`) so camera translation shifts page coordinates modularly without full invalidation. |
| **M29-A1.2** | `C29-02` | `VSMMarkPages.hlsl`, `VirtualShadowMapManager.*` | Implement compute `VSMMarkPages` reading M26 `SceneDepth` (`D32_FLOAT`), projecting visible surface pixels into directional clipmaps + active local spot/point lights, marking `VSMPageRequested` atomically, and enforcing priority-tiered pool allocation with safe coarser-tier degradation on saturation. |

### Wave 1 — Page Caching, Dirty Flag Pyramid & Multi-View Cluster-DAG Shadow Raster (`M29-B1.1`..`M29-B2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29-B1.1** | `C29-03` | `VSMPageCache.*`, `VirtualShadowMapManager.*`, `SceneExtraction.cpp` | Implement physical page LRU allocator, toroidal perimeter strip invalidation, selective dynamic invalidation from M22 `SceneTransformHistory` bounds / `WPO` / `VPAG` page upgrades / light snaps, and dirty tile clearing to `0x3F800000u` (`asuint(1.0f)` Standard-Z). |
| **M29-B1.2** | `C29-03` | `VSMDirtyPyramid.hlsl`, `VSMPageCache.*` | Build the 7-level hierarchical dirty-page flag pyramid (`128×128` -> `1×1`) over `(Requested && Dirty)` pages so BVH nodes/clusters projecting solely onto clean or unrequested pages cull in `O(1)`. |
| **M29-B2.1** | `C29-04` | `VSMClusterCull.hlsl`, `VirtualShadowMapManager.*`, `VirtualGeometryStreamer.*` | Reuse M26's deadlock-free Multi-Pass `DispatchIndirect` BVH traversal across active VSM views (`VSMViewDescriptors`), testing against light frusta + `VSMDirtyFlagPyramid`, emitting `VPAG` `PageRequests` on unstreamed casters and classifying dirty shadow clusters into `VSMSWQueue` & `VSMHWQueue`. |
| **M29-B2.2** | `C29-04` | `VSMClusterRasterSW.hlsl`, `VSMClusterRasterHW.hlsl`, `VirtualShadowMapManager.*` | Implement 32-bit Standard-Z **`InterlockedMin(asuint(depth))`** Compute SW shadow rasterizer for micro-clusters into physical `128×128` `R32_UINT` tiles + HW shadow rasterizer (`MeshShader`/`IndexedIndirect`) for large, `Cutout`, and `WPO` shadow casters. |

### Wave 2 — Receiver-Plane Bias, Soft `R32_UINT` Filtering & Parity Gate (`M29-C1.1`..`M29-C2.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29-C1.1** | `C29-05` | `VSMCommon.hlsli`, `VisDeferredLighting.hlsl`, `ForwardPBR.hlsl`, `MaterialSurface.hlsl`, `ShadowPass.cpp` | Implement receiver-plane + normal-offset depth bias and virtual-space soft filtering (rotated Poisson PCF / optional PCSS & SMRT over `Texture2D<uint>` via `asfloat()`) across `VisDeferredLighting`, `ForwardPBR`, and `MaterialSurface`, with runtime fallback to M23 `RHICascadedShadows`/`RHILocalShadows`. |
| **M29-C1.2** | `C29-05`, `C29-06` | `VirtualShadowMapManager.*`, `VSMPageCache.*`, `SceneRenderSettings.hpp` | Tune directional clipmap transitions, local spot/point VSM page budget & mip-tier downgrade, and dynamic-object invalidation responsiveness across multi-light indoor/outdoor scenes. |
| **M29-C2.1** | `C29-06` | `Tests/` (`KiteM29VSMTests`) | Verify directional toroidal clipmaps + local shadow lights against M23 CSM/Local references on D3D12 & Vulkan (`Debug` & `Release`): static & toroidal moving-camera cache hit `>= 90%`, accurate mover invalidation, zero acne/detachment regressions, safe pool exhaustion, and `0` RHI validation errors. |

### Wave 3 — Opt-In Compute-Deformed Skeletal Nanite (`M29-D1.1`..`M29-D2.1`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29-D1.1** | `C29-07` | `ComputeSkinningArena.*`, `VisBufferSkeletalSkin.hlsl`, `AnimationComponents.hpp`, `SceneComponentCodecs.cpp` | Add pure-CPU `SkeletalMeshComponent::EnableNaniteDeformation` opt-in + codec round-trip; implement frame-ringed `TransientDeformedArena` (`RHICompletionToken` lifetime, isolated from static `VPAG` pool), compute skinning (`g_SkinBonePalette` `space6`) for `t` and `t-1`, conservative cluster AABB/sphere refit, and dynamic bone-scale error scaling. |
| **M29-D1.2** | `C29-08` | `VisBufferMeshShader.hlsl`, `VisBufferSWRaster.hlsl`, `VisMaterialEvaluate.hlsl`, `VSMClusterCull.hlsl`, `VisibilityBufferScenePass.cpp` | Route `kClusterFlagDeformedArena` opt-in rigs into M26 HW/SW VisBuffer raster, `VisMaterialEvaluate` (accurate temporal motion vectors), and M29 VSM shadow rasterization while keeping normal rigs on `space6` Forward+. |
| **M29-D2.1** | `C29-07`, `C29-08` | `Tests/` (`KiteM29SkeletalNaniteTests`, `KiteSkinnedRenderingTests`) | Verify high-poly deformed skeletal meshes with non-uniform bone scaling write valid 32-bit `packedVisID`, accurate temporal motion vectors, and crisp VSM shadows without bind-pose mismatch, cracks, or `space6` regression (`0` validation errors on D3D12 & Vulkan). |

### Wave 4 — VSM/Skeletal Diagnostics, `AssetLinter` `G005`–`G006` & Integrated Scorecard (`M29-E1.1`..`M29-E2.2`)

| Checkpoint | Req IDs | Primary Files / Targets | Concrete Deliverable & Batch Gate |
|---|---|---|---|
| **M29-E1.1** | `C29-09`, `C29-10`, `C29-11` | `NaniteVisualizePass.*`, `AssetLinter.cpp`, `EntityInspector.cpp`, `DebugPanel.cpp`, `RenderDiagnostics.hpp` | Extend `NaniteVisualizeMode` (`VirtualShadowPages`, `VirtualShadowCacheHit`, `SkeletalNaniteClusters`) + Editor Inspector/Viewport controls & `RenderDiagnostics` telemetry; add Cooker `AssetLinter` rules `G005`–`G006`; verify via `KiteM29DiagnosticsAndLintTests` & headless GPU captures. |
| **M29-E2.1** | `C29-12`, `C29-13` | `Tests/` (`KiteM29ScorecardTests`), `verify_runtime_export.py` | Execute `KiteM29ScorecardTests` (`10M+` source triangles + directional/local VSM + opt-in skeletal Nanite across `1,000` frames D3D12 & Vulkan Release + Debug sanity), M23 CSM/Local Atlas downgrade check, `CPUForward` compatibility fallback, `verify_runtime_export.py` (`KTPK` v2), and `check_architecture.py` (`0` violations). |
| **M29-E2.2** | `C29-14` | `docs/reviews/M29_VSM_AND_SKELETAL_SCORECARD.md`, `docs/reviews/M29_CLOSURE_REPORT.md` | Archive `M29_VSM_AND_SKELETAL_SCORECARD.md` and `M29_CLOSURE_REPORT.md` with complete commit ledger, `C29-01`..`C29-14` traceability audit, Debug/Release verification results, and clean handoff into **M29B**, **M29C** & **M30** rollout. |

---

## 3. Granular Phase Checklists (`Phase 58.0`–`58.4`)

### Phase 58.0 — VSM ABI, Toroidal Clipmaps & Depth-Driven `VSMMarkPages` (`Wave 0`)
- [ ] **M29-A0.1 (`C29-01`) — Freeze `VirtualShadowMapData.hpp`, `BackendFeature` & Root Signature Contract:**
  - Define byte-locked VSM virtual page table, toroidal clipmap descriptor, and local-light page metadata; add `VirtualShadowMaps` and `ComputeSkeletalNanite` to `BackendFeature`.
  - **Acceptance:** `KiteM29ContractAndPolicyTests` (`ValidateM23PipelineRootSignature`) verifies `<= 64`-DWORD Root Signatures and zero collision with M28/M26 register spaces.
- [ ] **M29-A1.1 (`C29-02`) — `16K × 16K` Virtual Page Tables, Bounded `4K × 4K` Physical Pool & Toroidal Clipmaps:**
  - Allocate `128 × 128` virtual page tables and bounded `4,096 × 4,096` `R32_UINT` physical page pool (`1,024` tiles); implement page-aligned light snapping and toroidal wraparound offsets.
  - **Acceptance:** Unit tests verify deterministic toroidal coordinate wrapping and bounded physical page accounting across multi-kilometer camera translations.
- [ ] **M29-A1.2 (`C29-02`) — Depth-Driven `VSMMarkPages` & Priority Allocation:**
  - Implement `VSMMarkPages.hlsl` reading `SceneDepth` (`D32_FLOAT`) to mark visible directional clipmap and local-light virtual pages with priority-tiered physical allocation.
  - **Acceptance:** Virtual-to-physical page allocation never overflows bounded pool budgets even when dozens of local lights overlap.

### Phase 58.1 — Page Caching, Dirty Flag Pyramid & Multi-View Cluster-DAG Shadow Raster (`Wave 1`)
- [ ] **M29-B1.1 (`C29-03`) — Static/Dynamic LRU Caching, Selective Invalidation & Standard-Z Tile Clear:**
  - Cache static VSM pages across frames, invalidate selectively on toroidal exposed strips, M22 `SceneTransformHistory` moved AABBs, WPO/skeletal bounds, `VPAG` upgrades, and light snap shifts, and clear dirty tiles to `0x3F800000u` (`1.0f`).
  - **Acceptance:** Static and slowly translating cameras preserve `>= 90%` cached pages while dynamic shadow casters invalidate exact overlapping tiles immediately.
- [ ] **M29-B1.2 (`C29-03`) — Hierarchical Dirty-Page Flag Pyramid (`VSMDirtyPyramid.hlsl`):**
  - Build a 7-level `(Requested && Dirty)` flag mip pyramid enabling `O(1)` subtree/cluster rejection against clean or unrequested VSM pages.
  - **Acceptance:** Clean static pages produce `0` redundant shadow cluster raster dispatches.
- [ ] **M29-B2.1 (`C29-04`) — Multi-View Cluster-DAG Shadow Culling (`VSMClusterCull.hlsl`):**
  - Run M26's Multi-Pass `DispatchIndirect` BVH culling against active VSM light views and `VSMDirtyFlagPyramid`, emitting `VPAG` streaming requests for missing finer shadow LODs and splitting `VSMSWQueue` / `VSMHWQueue`.
  - **Acceptance:** Zero queue corruption across multi-view directional + local shadow culling; resident coarse ancestors cover any in-flight `VPAG` shadow pages.
- [ ] **M29-B2.2 (`C29-04`) — 32-Bit `InterlockedMin` Compute SW + HW Cluster-DAG Shadow Rasterizer:**
  - Rasterize micro-clusters via `InterlockedMin(asuint(depth))` into physical `128 × 128` `R32_UINT` tiles and larger/`Cutout`/`WPO` clusters via HW shadow rasterizer.
  - **Acceptance:** Crisp sub-pixel shadow silhouettes across opaque, `Cutout`, and `WPO` meshes with `0` RHI validation errors on D3D12 & Vulkan.

### Phase 58.2 — Receiver-Plane Bias, Soft `R32_UINT` Filtering & Parity Gate (`Wave 2`)
- [ ] **M29-C1.1 (`C29-05`) — Receiver-Plane Bias, Soft `R32_UINT` PCF/PCSS & Lighting Integration:**
  - Implement receiver-plane + normal-offset depth bias and virtual-space soft filtering over `Texture2D<uint>` (`asfloat()`) inside `VisDeferredLighting.hlsl`, `ForwardPBR.hlsl`, and `MaterialSurface.hlsl`, preserving M23 CSM/Local Atlas fallback.
  - **Acceptance:** Eliminates shadow acne on grazing slopes while matching M23 lighting brightness and color parity.
- [ ] **M29-C1.2 (`C29-05`, `C29-06`) — Multi-Light Local VSM Budgeting & Dynamic Invalidation Tuning:**
  - Validate directional clipmap cascade transitions and local spot/point light page exhaustion fallback (`coarser tier` / `CSM/Local` downgrade) under heavy overlapping light scenes.
  - **Acceptance:** Zero frame hitches or missing shadows under saturated physical page budgets.
- [ ] **M29-C2.1 (`C29-06`) — VSM Multi-Backend Parity & Regression Gate (`KiteM29VSMTests`):**
  - Run automated Debug & Release parity, toroidal moving-camera cache hit (`>= 90%`), mover invalidation, and pool exhaustion tests on D3D12 & Vulkan.
  - **Acceptance:** All VSM parity and stress assertions pass with `0` validation errors.

### Phase 58.3 — Opt-In Compute-Deformed Skeletal Nanite (`Wave 3`)
- [ ] **M29-D1.1 (`C29-07`) — `ComputeSkinningArena`, Cluster AABB Refit & Dynamic Bone-Scale Error Scaling:**
  - Add `SkeletalMeshComponent::EnableNaniteDeformation` + codec round-trip; implement `VisBufferSkeletalSkin.hlsl` into frame-ringed `TransientDeformedArena` (`RHICompletionToken`), conservative cluster bounds refit, and `maxBoneScale` error scaling.
  - **Acceptance:** Extreme joint bending and non-uniform bone scaling maintain watertight cluster error cuts without false culling.
- [ ] **M29-D1.2 (`C29-08`) — Unified Raster, `VisMaterialEvaluate` Motion & VSM Integration (`kClusterFlagDeformedArena`):**
  - Route deformed skeletal clusters through HW/SW VisBuffer, `VisMaterialEvaluate` (accurate `t`/`t-1` motion vectors), and VSM shadow rasterization while keeping non-opt-in rigs on `space6` Forward+.
  - **Acceptance:** Hybrid scenes mixing static Nanite, opt-in skeletal Nanite, and standard `space6` skeletal rigs render seamlessly in one pass.
- [ ] **M29-D2.1 (`C29-07`, `C29-08`) — Skeletal Nanite Verification Gate (`KiteM29SkeletalNaniteTests`):**
  - Verify deformed skeletal `packedVisID`, temporal TAA motion validity, VSM self-shadowing, and `space6` fallback parity on D3D12 & Vulkan in Debug & Release.
  - **Acceptance:** `100%` pass on `KiteM29SkeletalNaniteTests` and `KiteSkinnedRenderingTests`.

### Phase 58.4 — Diagnostics, `AssetLinter` `G005`–`G006` & Integrated Scorecard (`Wave 4`)
- [ ] **M29-E1.1 (`C29-09`, `C29-10`, `C29-11`) — VSM/Skeletal Visualizers, Inspector UX & `AssetLinter` `G005`–`G006`:**
  - Extend `NaniteVisualizeMode` (`VirtualShadowPages`, `VirtualShadowCacheHit`, `SkeletalNaniteClusters`), Editor controls, `RenderDiagnostics` telemetry, and Cooker lint rules `G005`–`G006`.
  - **Acceptance:** `KiteM29DiagnosticsAndLintTests` + headless GPU captures verify all view modes and lint diagnostics.
- [ ] **M29-E2.1 (`C29-12`, `C29-13`) — `10M+`-Triangle + VSM + Skeletal Nanite Multi-Backend Scorecard (`KiteM29ScorecardTests`):**
  - Execute `1,000`-frame D3D12 & Vulkan Release + Debug sanity scorecard (`10M+` triangles + active directional/local VSM + opt-in skeletal Nanite), M23 CSM fallback check, `CPUForward` compatibility fallback, `verify_runtime_export.py` (`KTPK` v2), and `check_architecture.py` (`0` violations).
  - **Acceptance:** Zero RHI validation errors, non-positive steady-state memory delta, and verified VSM cache/frame-time targets.
- [ ] **M29-E2.2 (`C29-14`) — Archive `M29_VSM_AND_SKELETAL_SCORECARD.md` & `M29_CLOSURE_REPORT.md`:**
  - Record final commit ledger, `C29-01`..`C29-14` traceability audit, and handoff into M30 Performance & Master Rollout.

---

## 4. Canonical Requirement Traceability Matrix (`C29-01`..`C29-14`)

| Req ID | Requirement Summary | Owning Checkpoints | Architecture Section | Verification Suite | Status |
|---|---|---|---|---|---|
| `C29-01` | VSM ABI (`VirtualShadowMapData.hpp`), `BackendFeature::{VirtualShadowMaps, ComputeSkeletalNanite}`, & `<= 64`-DWORD Root Sig parity | `M29-A0.1` | §1.2, §1.3 | `KiteM29ContractAndPolicyTests`, `ArchitectureBoundaryChecks` | Pending |
| `C29-02` | `16K × 16K` virtual shadow page tables, bounded `4K × 4K` `R32_UINT` physical pool, toroidal clipmaps & depth-driven `VSMMarkPages` | `M29-A1.1`, `M29-A1.2` | §3.1 | `KiteM29VSMTests` | Pending |
| `C29-03` | Static/dynamic LRU physical caching, selective M22/WPO/light invalidation, Standard-Z tile clear & 7-level dirty-flag pyramid | `M29-B1.1`, `M29-B1.2` | §3.2 | `KiteM29VSMTests` | Pending |
| `C29-04` | Multi-view Multi-Pass `DispatchIndirect` VSM BVH culling (+ `VPAG` feedback) & hybrid 32-bit `InterlockedMin` SW + HW tile shadow raster | `M29-B2.1`, `M29-B2.2` | §3.3 | `KiteM29VSMTests` | Pending |
| `C29-05` | Receiver-plane + normal-offset depth bias & virtual-space soft PCF/PCSS filtering over `R32_UINT` wired to `VisDeferredLighting` & Forward passes | `M29-C1.1`, `M29-C1.2` | §3.4 | `KiteM29VSMTests` | Pending |
| `C29-06` | Multi-backend VSM parity (`>= 90%` static & toroidal moving-camera cache hit, pool exhaustion safety) with clean M23 CSM/Local Atlas fallback | `M29-C1.2`, `M29-C2.1` | §3.4, §4 | `KiteM29VSMTests`, `verify_runtime_export.py` | Pending |
| `C29-07` | Opt-in `ComputeSkinningArena` (`TransientDeformedArena`, conservative cluster AABB refit, bone-scale error multiplier) + pure-CPU codec | `M29-D1.1`, `M29-D2.1` | §3.5 | `KiteM29SkeletalNaniteTests`, `SceneCodecUnitTests` | Pending |
| `C29-08` | `kClusterFlagDeformedArena` routing across HW/SW VisBuffer, `VisMaterialEvaluate` (`t`/`t-1` motion), VSM shadows & `space6` fallback | `M29-D1.2`, `M29-D2.1` | §3.5 | `KiteM29SkeletalNaniteTests`, `KiteSkinnedRenderingTests` | Pending |
| `C29-09` | Editor `NaniteVisualizeMode` VSM & Skeletal diagnostic overlays (`VirtualShadowPages`, `VirtualShadowCacheHit`, `SkeletalNaniteClusters`) | `M29-E1.1` | §3.6 | `KiteM29DiagnosticsAndLintTests` | Pending |
| `C29-10` | Inspector VSM/Skeletal controls & `RenderDiagnostics` VSM cache/pool/deformed-arena telemetry | `M29-E1.1` | §3.6 | `KiteM29DiagnosticsAndLintTests` | Pending |
| `C29-11` | Cooker `AssetLinter` rules `G005`–`G006` enforcing VSM physical budget & opt-in skeletal Nanite deformed arena requirements | `M29-E1.1` | §3.6 | `KiteM29DiagnosticsAndLintTests`, `KiteCookerLintTests` | Pending |
| `C29-12` | Integrated `10M+`-triangle + VSM + Skeletal Nanite 1,000-frame Debug & Release multi-backend scorecard | `M29-E2.1` | §4 | `KiteM29ScorecardTests` | Pending |
| `C29-13` | `CPUForward` / M23 fallback parity, packaged `KTPK` v2 export parity (`verify_runtime_export.py`), & `check_architecture.py` (`0` allowances) | `M29-E2.1` | §1.1, §4 | `verify_runtime_export.py`, `ArchitectureBoundaryChecks` | Pending |
| `C29-14` | Archived `M29_VSM_AND_SKELETAL_SCORECARD.md` & `M29_CLOSURE_REPORT.md` with full `C29-01`..`C29-14` audit | `M29-E2.2` | §1–§4 | `M29_CLOSURE_REPORT.md` | Pending |

---

## 5. Verification Matrix, Watchdog Commands & Scale Scorecard Gates

### 5.1 Required Target Test Suites

- **CPU Unit Suites:** `KiteM29ContractAndPolicyTests`, `KiteM29DiagnosticsAndLintTests`, plus existing `KiteCookerLintTests`, `ArchitectureBoundaryChecks`, `SceneCodecUnitTests`, `PrefabVariantUnitTests`, `SceneUndoUnitTests`.
- **Native GPU & Packaged Parity Suites (`D3D12` & `Vulkan`, Debug & Release):** `KiteM29VSMTests`, `KiteM29SkeletalNaniteTests`, `KiteSkinnedRenderingTests`, `KiteM26RasterAndCullTests`, `KiteM26StreamingTests`, `KiteShaderPrewarmTests`, `KitePackagedProductTests`.
- **Consolidated `10M+`-Triangle VSM & Skeletal Scorecard (`KiteM29ScorecardTests` -> `docs/reviews/M29_VSM_AND_SKELETAL_SCORECARD.md`):**
  - Evaluates `>= 10,000,000` source triangles + directional/local VSM + opt-in skeletal Nanite at `1080p` and `1440p` across `Full M26+M29 (Nanite + VSM + Skeletal)`, `M26 Nanite + M23 CSM/Local`, and `CPUForward` compatibility on D3D12 and Vulkan (`1,000` measured frames, `0` RHI validation errors, `>= 90%` VSM cache reuse, bounded physical pool usage, and non-positive steady-state memory delta).

### 5.2 Mandatory Watchdog Verification Commands

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- cmake --build build --config Debug --parallel 16
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ctest --test-dir build -C Debug -R "^(M29|KiteM29|M26|KiteM26|KiteSkinned|Architecture|KiteCookerLint).*" --output-on-failure
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- cmake --build build --config Release --parallel 16
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- ctest --test-dir build -C Release -R "^(M29|KiteM29|M26|KiteM26|KiteSkinned|Architecture|KiteCookerLint).*" --output-on-failure
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- python scripts/verify_runtime_export.py --configuration Release --output build/agent-runs/m29-export build/Editor/Release/KiteEditor.exe
```

### 5.3 Deliverables
- `docs/reviews/M29_VSM_AND_SKELETAL_SCORECARD.md` — full multi-backend VSM cache hit/invalidation metrics, physical pool telemetry, skeletal compute-skinning timings, and `10M+`-triangle frame numbers.
- `docs/reviews/M29_CLOSURE_REPORT.md` — consolidated commit ledger, `C29-01`..`C29-14` traceability audit, Debug/Release verification results, and explicit `NOT RUN` ledger if any interactive UI checks remain manual.
