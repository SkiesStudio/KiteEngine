# Milestone 26 Closure Report

**Milestone:** M26 — Production Nanite Virtual Geometry  
**Branch:** `main`  
**Status:** Verified & Complete (`25/25` Checkpoints, `C26-01`..`C26-18`)

---

## 1. Checkpoint Commit Log (`25/25`)

| Wave | Checkpoint | Commit | Summary |
|---|---|---|---|
| **0** | **M26-A0.1** | `61308f3d` | Persistent bindless material cache (`MaxMaterials = 8192`), single-pass opaque batch prep (`< 1.5 ms`), and multi-material submesh support. |
| **0** | **M26-A0.2a** | `7da6f71e` | Bounded `ThirdParty/NRI` `R64_UINT`/int64 atomic patch, granular RHI capability probes, and `RenderBackendPolicy` / `GeometryVisibilityPolicy` wiring. |
| **0** | **M26-A0.2b** | `187ffb63` | SM 6.6+ int64 atomic shader support, `CSClearVisBuffer64`, and live D3D12/Vulkan validation probes (`KiteM26Int64AtomicProbesTests`). |
| **0** | **M26-A1.1** | `7214d294` | Unified 32-bit `R32_UINT` `packedVisID` Visibility Buffer with shared-vertex Mesh Shader and per-triangle culling (`KiteM26MeshShaderAndVisIDTests`). |
| **1** | **M26-B1.1a** | `f3949b9e` | `RenderTransientGraph` extended GBuffer targets (`AlbedoMetal`, `NormalRough`, `EmissiveSSS`) and `VisMaterialEvaluate` compute pass. |
| **1** | **M26-B1.1b** | `16fa4bf4` | `VisDeferredLighting` pass splitting VisBuffer resolve into two-stage deferred pipeline with Forward-pixel skip and M28 `u11..u12` slot preservation. |
| **1** | **M26-B1.2** | `ffa1f8b6` | Bindless `MaterialGraph` compute VisBuffer resolve (`g_MaterialGraphParamHeap`) and `ShaderPrewarmer` `.kiteshader` parity. |
| **1** | **M26-B2.1** | `39df9831` | Alpha-tested `SurfaceType::Cutout` programmable VisBuffer raster PSOs (`VS`/`PS` and `MS`/`PS`) emitting unified 32-bit `packedVisID`. |
| **1** | **M26-B2.2a** | `56ac8f8a` | `MaterialGraph` `WorldPositionOffset` pin, M25 reflected `MaxWPOExtent` bounds inflation, and WPO VisBuffer raster PSOs. |
| **1** | **M26-B2.2b** | `f1f51c7f` | Dual-time (`t`/`t-1`) WPO resolve, temporal motion vectors, and analytic/finite-difference UV derivative parity (`KiteM26ResolveAndMaterialsTests`). |
| **2** | **M26-C1.1** | `6f2e69cb` | Crack-free quantized cluster vertex encoding and `CDAG` v2 schema (`>= 3.5x` compression). |
| **2** | **M26-C1.2** | `eb3d5728` | Deterministic N-ary Cluster BVH and `1M+`-triangle cooker scaling (`KiteM26ClusterCookerTests`). |
| **2** | **M26-C2.1** | `6df972fa` | Deadlock-free Multi-Pass `DispatchIndirect` BVH GPU traversal (`NodeQueueA <-> B`, `>= 65,536` instances, `>= 524,288` clusters). |
| **2** | **M26-C2.2** | `8e7ad6dd` | Subtree Two-Phase conservative `max()` Hi-Z occlusion and normal-cone culling feeding `SW`/`HW`/`Programmable` cluster queues. |
| **3** | **M26-D1.1** | `15bc4548` | Standard-Z `InterlockedMin` 64-bit compute SW micro-polygon rasterizer (`R64_UINT` + `RWByteAddressBuffer` 8x8 fallback). |
| **3** | **M26-D1.2** | `df9b4d87` | Unified HW/SW `VisBufferDepthExport`, post-M28 pass ordering (`Stage1Extract` -> `DecalBufferPass`), and quantized `Stage1Extract`. |
| **3** | **M26-D2.1** | `50e5e4ce` | HW/SW watertight seam parity (`0` holes), `1.60x–2.22x` sub-pixel speedup, and clean Vulkan resolve layout (`KiteM26RasterAndCullTests`). |
| **4** | **M26-E1.1** | `0e335e39` | Offline `VPAG` partitioning (`Root` + LZ4 `64–128 KB` `Streaming Pages`), store-only `KTPK` v2 packaging, and `O(1)` range I/O. |
| **4** | **M26-E1.2** | `3e76516b` | `FixedSlotPagePool` (`128 KB` slots), M24 `MemoryTelemetryRegistry`, GPU `PageRequest` feedback ring, and async `JobSystem` + `NRIStreamer` uploads. |
| **4** | **M26-E1.3** | `2ceb72b5` | Dependency-checked atomic GPU `PageTable` fixup, resident ancestor fallback (`0` holes), and weighted LRU eviction. |
| **4** | **M26-E2.1** | `9a05d8b3` | Streaming stress, mid-stream unload leak checks, and simulated device-reset recovery (`KiteM26StreamingTests`). |
| **5** | **M26-F1.1** | `c96f808d` | `NaniteVisualizePass` (`6` debug overlays), M25 decomposed Editor viewport controls, and `RenderDiagnostics` / M24 `ProfilerPanel` telemetry. |
| **5** | **M26-F1.2** | `8d3210b4` | Cooker `AssetLinter` Nanite rules `G001`–`G004` and project `GenerateVirtualGeometryPages` / `NanitePagePoolBudgetMB` settings (`KiteCookerLintTests`). |
| **5** | **M26-F2.1** | `7c90673c` | `10.61M`-triangle multi-backend `KiteM26NaniteScorecardTests` (`24/24` D3D12+VK), SPIR-V `PerPrimitiveEXT` fix, full Release/Debug CTest & export verification. |
| **5** | **M26-F2.2** | Current commit | Archived `M26_NANITE_SCORECARD.md`, `M26_CLOSURE_REPORT.md`, finalized `PLAN.md` (`25/25`) and `ROADMAP.md`. |

---

## 2. Canonical Requirement Traceability (`C26-01`..`C26-18`)

| Req ID | Requirement Summary | Owning Checkpoints | Verification Suite(s) | Observed Result |
|---|---|---|---|---|
| `C26-01` | Persistent bindless material cache (`MaxMaterials=8192`), multi-material submesh, single-pass opaque batch prep | `M26-A0.1` | `KiteM26ContractAndPolicyTests` | **PASS** (Debug `72.75s`, Release `68.80s`) |
| `C26-02` | Bounded `ThirdParty/NRI` `R64_UINT`/int64 patch, RHI probes, SM 6.6+, `<= 64`-DWORD root sig, M28 `u11..u12` parity | `M26-A0.2a`, `M26-A0.2b` | `KiteM26ContractAndPolicyTests`, `KiteM26Int64AtomicProbesTests`, `ArchitectureBoundaryChecks` | **PASS** (Debug `5.08s`, Release `4.51s`, `0` arch violations) |
| `C26-03` | Single-workgroup shared-vertex Mesh Shader (`<=64` verts/`<=126` tris), culling & unified 32-bit `packedVisID` | `M26-A1.1` | `KiteM26MeshShaderAndVisIDTests` | **PASS** (Debug `53.30s`, Release `55.49s`) |
| `C26-04` | Two-stage deferred resolve (`VisMaterialEvaluate` + `VisDeferredLighting`), extended GBuffer & Forward-pixel skip | `M26-B1.1a`, `M26-B1.1b` | `KiteM26ResolveAndMaterialsTests` | **PASS** (Debug `252.10s`, Release `201.51s`) |
| `C26-05` | Bindless `MaterialGraph` compute lowering + `ShaderPrewarmer` `.kiteshader` parity | `M26-B1.2` | `KiteM26ResolveAndMaterialsTests`, `verify_runtime_export.py` | **PASS** (`422` `.kiteshader` prewarmed D3D12+VK) |
| `C26-B2` (`C26-06`) | Alpha-tested `SurfaceType::Cutout` programmable VisBuffer raster PSOs | `M26-B2.1` | `KiteM26ResolveAndMaterialsTests` | **PASS** (`0` `[NRI Error]`) |
| `C26-07` | `WorldPositionOffset` pin, M25 `MaxWPOExtent` inflation, dual-time `t`/`t-1` WPO resolve | `M26-B2.2a`, `M26-B2.2b` | `KiteM26ResolveAndMaterialsTests` | **PASS** (Debug & Release, D3D12 + Vulkan) |
| `C26-08` | Crack-free quantized `CDAG` v2 (`>=3.5x`) and deterministic N-ary Cluster BVH (`1M+` tris/mesh) | `M26-C1.1`, `M26-C1.2` | `KiteM26ClusterCookerTests` | **PASS** (Debug `26.59s`, Release `5.48s`) |
| `C26-09` | Deadlock-free Multi-Pass `DispatchIndirect` BVH traversal (`>=65,536` instances, `>=524,288` clusters) | `M26-C2.1` | `KiteM26RasterAndCullTests` | **PASS** (`16k`/`65k`->`425,984` clusters, `0` errors) |
| `C26-10` | Subtree Two-Phase conservative Hi-Z + normal-cone culling to `SW`/`HW`/`Prog` queues | `M26-C2.2` | `KiteM26RasterAndCullTests` | **PASS** (Hi-Z disocclusion & cone parity, `0` errors) |
| `C26-11` | `CSClearVisBuffer64` + 64-bit `InterlockedMin` SW raster (`R64_UINT` + Buffer64 8x8 fallback) | `M26-D1.1`, `M26-D2.1` | `KiteM26RasterAndCullTests`, `KiteM26NaniteScorecardTests` | **PASS** (`1.60x–2.22x` SW sub-pixel speedup, `100%` parity) |
| `C26-12` | Unified HW/SW `VisBufferDepthExport` & post-M28 `Stage1Extract`/`DecalBufferPass` ordering | `M26-D1.2`, `M26-D2.1` | `KiteM26RasterAndCullTests` | **PASS** (Debug `100.38s`, Release `64.57s`) |
| `C26-13` | `KTDC` v3 `VPAG` (`Root` + `64–128 KB` LZ4 `Streaming Pages`), store-only `KTPK` v2, `TryReadEntryRange` | `M26-E1.1`, `M26-E2.1` | `KiteM26StreamingTests`, `KiteM26NaniteScorecardTests` | **PASS** (`13,528 KB` store-only `scorecard.ktpk`) |
| `C26-14` | Dedicated `FixedSlotPagePool`, GPU `PageRequest` ring, async `NRIStreamer`, atomic fixup & weighted LRU | `M26-E1.2`, `M26-E1.3`, `M26-E2.1` | `KiteM26StreamingTests` | **PASS** (Debug `38.43s`, Release `16.99s`; `0` leaks, device reset parity) |
| `C26-15` | `NaniteVisualizeMode` (`6` diagnostic overlays) & Editor viewport controls | `M26-F1.1` | `KiteM26DiagnosticsAndLintTests` | **PASS** (D3D12 + Vulkan headless GPU verification) |
| `C26-16` | Cooker `AssetLinter` `G001`–`G004` + `RenderDiagnostics` telemetry | `M26-F1.1`, `M26-F1.2` | `KiteM26DiagnosticsAndLintTests`, `KiteCookerLintTests`, `KiteRenderDiagnosticsTests` | **PASS** (Debug `313.60s`/`1.28s`/`0.07s`, Release `139.42s`/`0.39s`/`0.05s`) |
| `C26-17` | `10M+`-triangle 1,000-frame multi-backend scorecard, `CPUForward` fallback & packaged export parity | `M26-F2.1` | `KiteM26NaniteScorecardTests`, `verify_runtime_export.py` | **PASS** (`24/24` D3D12+VK, `4.60x–5.71x` resolve speedup, `5/5` exports) |
| `C26-18` | Archived `M26_NANITE_SCORECARD.md` & `M26_CLOSURE_REPORT.md` audit | `M26-F2.2` | `check_architecture.py` | **PASS** (`0` violations) |

---

## 3. Verification Summary

1. **Architecture Boundary Check (`python scripts/run_with_watchdog.py --inactivity-timeout 120 -- python scripts/check_architecture.py --root .`):**
   - **PASS:** `Files scanned: 830; CMake files: 34; KITE_ARCH_CHECK PASS` (`0` violations).
2. **Release CTest (`16/16` PASS, `0` `[NRI Error]`):**
   - Full CTest Tests #1–#15: `15/15` PASS (`ArchitectureBoundaryChecks` `3.33s`, `KiteEngineHostBoundaryTests` `0.37s`, `KiteRenderDiagnosticsTests` `0.05s`, `KiteProfilerCoreTests` `0.06s`, `ReflectionAndSerializationTests` `0.20s`, `PluginBatchPerformanceTests` `0.44s`, `KiteM26ContractAndPolicyTests` `68.80s`, `KiteM26Int64AtomicProbesTests` `4.51s`, `KiteM26MeshShaderAndVisIDTests` `55.49s`, `KiteM26ResolveAndMaterialsTests` `201.51s`, `KiteM26ClusterCookerTests` `5.48s`, `KiteM26RasterAndCullTests` `64.57s`, `KiteM26StreamingTests` `16.99s`, `KiteM26DiagnosticsAndLintTests` `139.42s`, `KiteCookerLintTests` `0.39s`).
   - Isolated Test #16 (`ctest -R "^KiteM26NaniteScorecardTests$"` with `TIMEOUT 1200`): `1/1` PASS (`596.14s`, `0` `[NRI Error]`).
3. **Standalone Release Scorecard (`KiteM26NaniteScorecardTests.exe`, `10,608,640` source triangles):**
   - Validated (`EnableValidation = true`): `24/24` cells PASS (`0` `[NRI Error]`).
   - Production timing (`--no-validation`): `24/24` cells PASS (`FullNanite_R64` `1080p` D3D12 `GPU p50 = 10.313 ms` / `Resolve = 4.263 ms`, Vulkan `GPU p50 = 12.161 ms` / `Resolve = 3.431 ms`, `Pool Peak = 4.38 MB <= 64 MB`, `Steady Mem Delta = 0 B`).
4. **Debug CTest (`16/16` PASS — `8/8` CPU parallel `-j 4` + `8/8` GPU sequential `-j 1`, `0` `[NRI Error]`):**
   - CPU (`26.61s` wall): `ArchitectureBoundaryChecks` `3.53s`, `KiteEngineHostBoundaryTests` `0.41s`, `KiteRenderDiagnosticsTests` `0.07s`, `KiteProfilerCoreTests` `0.11s`, `ReflectionAndSerializationTests` `2.00s`, `PluginBatchPerformanceTests` `10.95s`, `KiteM26ClusterCookerTests` `26.59s`, `KiteCookerLintTests` `1.28s`.
   - GPU (`1199.57s` wall): `KiteM26ContractAndPolicyTests` `72.75s`, `KiteM26Int64AtomicProbesTests` `5.08s`, `KiteM26MeshShaderAndVisIDTests` `53.30s`, `KiteM26ResolveAndMaterialsTests` `252.10s`, `KiteM26RasterAndCullTests` `100.38s`, `KiteM26StreamingTests` `38.43s`, `KiteM26DiagnosticsAndLintTests` `313.60s`, `KiteM26NaniteScorecardTests` `363.87s`.
5. **Shipping Runtime Export Gate (`scripts/verify_runtime_export.py --configuration Release`):**
   - **5/5 PASS** across export, preflight, binary import audit (`KiteScripts.dll` / `KiteUI` / `KiteEditor` absent), D3D12 & Vulkan detached runtime launch, and missing-package negative check:
     - `empty` & `vehicle`: PASS (`build/agent-runs/m26-export/results.json`).
     - `spline`, `terrain`, & `project` (`--cases spline terrain project`): PASS (`595.34s`, `build/agent-runs/m26-export-part2/results.json`, `Selected static Runtime exports and detached native startup: PASS`).

---

## 4. Explicit `NOT RUN` Ledger

- **Live Windowed Interactive `KiteEditor.exe` Manual Desktop GUI Verification — `NOT RUN`:**
  - Interactive manual mouse/keyboard desktop session clicking the Viewport `Nanite:` visualization mode dropdown (`Triangles`, `Clusters`, `DAGLevels`, `HW vs SW`, `Overdraw`, `PageStreaming`) and visually inspecting the live `ProfilerPanel` Nanite telemetry rows on screen was not launched manually.
  - Underlying backend rendering, visualization mode switching, and `RenderDiagnostics` telemetry population are headlessly verified on both Direct3D 12 and Vulkan via `KiteM26DiagnosticsAndLintTests` and `KiteRenderDiagnosticsTests`.

---

## 5. Clean Handoff State to M28, M29, and M30

- **To M28 (`Advanced Scene Rendering`):** Preserved `space4`/`space8`/`space2` (`u11..u12` & reflection/fog/DDGI) ABI slots and two-stage `VisMaterialEvaluate` -> `DecalBufferPass` / `VisDeferredLighting` ordering across both DXIL and SPIR-V.
- **To M29 (`Virtual Shadow Maps & Compute Skeletal Nanite`):** `CDAG` v2 quantized cluster streaming (`KTDC` `VPAG` + `FixedSlotPagePool`), multi-pass `DispatchIndirect` BVH traversal, `InterlockedMin` 64-bit/32-bit compute SW rasterization, and unified `VisBufferDepthExport` are ready for VSM page invalidation and skeletal cluster refits.
- **To M30 (`Performance Profiling, Parity & Master Rollout`):** `KiteM26NaniteScorecardTests` (`--frames`, `--no-validation`, `--backend`, `--report-file`) and M24 `RenderDiagnostics`/`MemoryTelemetryRegistry` hooks provide turnkey automated D3D12 vs Vulkan scorecard regression coverage.
