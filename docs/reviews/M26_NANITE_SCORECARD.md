# Milestone 26 — Production Nanite Virtual Geometry Scorecard

**Milestone:** M26 — Production Nanite Virtual Geometry  
**Benchmark Suite:** `KiteM26NaniteScorecardTests` (`Tests/src/Test_M26NaniteScorecard.cpp`)  
**Scene Scale:** `10,608,640` source triangles across `300` instances (`ScorecardTerrain160`, `ScorecardTorus`, `ScorecardDome96`)  
**Packaged Archive:** Store-only `KTPK` v2 (`scorecard.ktpk`, `3` entries, `13,528 KB` total) with `64 MB` `FixedSlotPagePool` (`MaxInFlightIOJobs = 12`, `MaxPageUploadsPerFrame = 16`)  
**Status:** Verified `24/24` cells PASS across Direct3D 12 and Vulkan 1.3 (`0` `[NRI Error]`)

---

## 1. Hardware & RHI Test Environment

- **GPU Adapter:** `NVIDIA GeForce RTX 3070` (`8232 MB` dedicated VRAM)
- **Backends Verified:**
  - **Direct3D 12 (`ID3D12Device14`):** SM `6.6+`, Hardware Mesh Shaders (`TaskThreads=128`, `MeshThreads=128`, `OutVerts=256`, `OutPrims=256`, `Payload=16384 B`), Bindless Tier 2, Conservative Rasterization Tier 3, Enhanced Resource Barriers, Int64 Atomics (`Buffer=YES`, `Image=YES`, `Shared=YES`, `R64_UINT Storage=YES`).
  - **Vulkan 1.3:** SM `6.6+`, Hardware Mesh Shaders (`SPV_EXT_mesh_shader`, explicit fragment `PerPrimitiveEXT`), Int64 Atomics (`Buffer=YES`, `Image=YES`, `Shared=YES`, `R64_UINT Storage=YES`).
- **Measurement Protocol:**
  - Primary soak (`FullNanite_R64` at `1080p`) runs `1,000` measured frames in Release (`30` in Debug sanity).
  - Fallback & resolution matrix cells (`FullNanite_Buf64`, `HW_MeshOnly`, `IndexedVisibility`, `GPUIndirectLOD`, `CPUForward` at `1080p` & `1440p`, plus `1440p FullNanite_R64`) run `40` measured frames in Release (`10` in Debug sanity).
  - *Harness Note:* `CPU p50`/`p95` include the headless test harness synchronous per-frame wait, diagnostic counter readback, and frame pixel verification setup; unthrottled GPU execution performance is measured both with validation enabled and with `--no-validation`.

---

## 2. Release Production Timing Scorecard (`--no-validation`, `build/Tests/Release/KiteM26NaniteScorecardTests.exe --no-validation`)

| Backend | Res | Route | Frames | CPU p50 (ms) | CPU p95 (ms) | GPU p50 (ms) | DAG+Cull (ms) | HW+SW Rast (ms) | MatEval+Light (ms) | Pool Peak (MB) | Steady Mem Delta (B) | Status |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| Direct3D12 | 1080p | FullNanite_R64 | 1000 | 124.298 | 127.425 | 10.313 | 0.642 | 2.721 | 4.263 | 4.38 | 0 | PASS |
| Direct3D12 | 1080p | FullNanite_Buf64 | 40 | 125.245 | 127.480 | 10.556 | 0.611 | 2.988 | 5.216 | 4.38 | 0 | PASS |
| Direct3D12 | 1080p | HW_MeshOnly | 40 | 125.054 | 126.970 | 10.193 | 0.609 | 2.419 | 4.636 | 4.38 | 0 | PASS |
| Direct3D12 | 1080p | IndexedVisibility | 40 | 125.058 | 126.607 | 10.006 | 0.676 | 0.457 | 6.280 | 4.38 | 0 | PASS |
| Direct3D12 | 1080p | GPUIndirectLOD | 40 | 121.779 | 123.619 | 13.422 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Direct3D12 | 1080p | CPUForward | 40 | 120.042 | 122.131 | 21.938 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Direct3D12 | 1440p | FullNanite_R64 | 40 | 125.825 | 127.313 | 11.022 | 0.489 | 2.705 | 5.932 | 4.38 | 0 | PASS |
| Direct3D12 | 1440p | FullNanite_Buf64 | 40 | 125.971 | 127.288 | 14.225 | 0.520 | 4.460 | 6.946 | 4.38 | 0 | PASS |
| Direct3D12 | 1440p | HW_MeshOnly | 40 | 125.553 | 126.892 | 12.394 | 0.504 | 2.193 | 7.033 | 4.38 | 0 | PASS |
| Direct3D12 | 1440p | IndexedVisibility | 40 | 126.427 | 129.461 | 11.381 | 0.514 | 1.235 | 7.316 | 4.38 | 0 | PASS |
| Direct3D12 | 1440p | GPUIndirectLOD | 40 | 122.042 | 126.531 | 14.479 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Direct3D12 | 1440p | CPUForward | 40 | 120.939 | 123.084 | 9.710 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Vulkan | 1080p | FullNanite_R64 | 1000 | 203.849 | 209.467 | 12.161 | 1.371 | 4.353 | 3.431 | 4.38 | 0 | PASS |
| Vulkan | 1080p | FullNanite_Buf64 | 40 | 204.461 | 208.130 | 16.092 | 1.205 | 5.882 | 4.437 | 4.38 | 0 | PASS |
| Vulkan | 1080p | HW_MeshOnly | 40 | 204.583 | 213.592 | 5.443 | 0.608 | 1.971 | 1.490 | 4.38 | 0 | PASS |
| Vulkan | 1080p | IndexedVisibility | 40 | 204.970 | 208.083 | 9.430 | 1.275 | 0.527 | 4.480 | 4.38 | 0 | PASS |
| Vulkan | 1080p | GPUIndirectLOD | 40 | 204.564 | 208.149 | 18.792 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Vulkan | 1080p | CPUForward | 40 | 201.173 | 205.386 | 20.169 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Vulkan | 1440p | FullNanite_R64 | 40 | 204.624 | 207.564 | 12.586 | 1.168 | 4.940 | 5.294 | 4.38 | 0 | PASS |
| Vulkan | 1440p | FullNanite_Buf64 | 40 | 203.539 | 207.941 | 14.864 | 1.188 | 6.741 | 5.738 | 4.38 | 0 | PASS |
| Vulkan | 1440p | HW_MeshOnly | 40 | 204.252 | 208.203 | 12.092 | 1.041 | 3.241 | 5.946 | 4.38 | 0 | PASS |
| Vulkan | 1440p | IndexedVisibility | 40 | 204.650 | 207.840 | 13.534 | 1.140 | 0.725 | 7.204 | 4.38 | 0 | PASS |
| Vulkan | 1440p | GPUIndirectLOD | 40 | 204.649 | 206.685 | 25.006 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Vulkan | 1440p | CPUForward | 40 | 201.507 | 204.652 | 27.223 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |

---

## 3. Release Validated Run (`EnableValidation = true`, `0` `[NRI Error]`)

Executed both standalone (`610.03s`) and under CTest (`596.14s`, `TIMEOUT 1200`) with full RHI validation layers enabled on Direct3D 12 and Vulkan 1.3 (`0` `[NRI Error]`):

| Backend | Res | Route | Frames | CPU p50 (ms) | CPU p95 (ms) | GPU p50 (ms) | DAG+Cull (ms) | HW+SW Rast (ms) | MatEval+Light (ms) | Pool Peak (MB) | Steady Mem Delta (B) | Status |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| Direct3D12 | 1080p | FullNanite_R64 | 1000 | 118.943 | 122.362 | 21.774 | 1.514 | 5.099 | 8.884 | 4.38 | 0 | PASS |
| Direct3D12 | 1080p | FullNanite_Buf64 | 40 | 120.452 | 122.819 | 23.077 | 1.529 | 6.116 | 9.142 | 4.38 | 0 | PASS |
| Direct3D12 | 1080p | HW_MeshOnly | 40 | 119.479 | 122.669 | 20.322 | 1.361 | 5.213 | 8.885 | 4.38 | 0 | PASS |
| Direct3D12 | 1080p | IndexedVisibility | 40 | 120.489 | 122.464 | 16.110 | 1.358 | 0.984 | 8.881 | 4.38 | 0 | PASS |
| Direct3D12 | 1080p | GPUIndirectLOD | 40 | 113.908 | 115.644 | 30.888 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Direct3D12 | 1080p | CPUForward | 40 | 114.472 | 116.559 | 36.011 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Direct3D12 | 1440p | FullNanite_R64 | 40 | 122.294 | 125.710 | 26.435 | 1.463 | 6.081 | 12.937 | 4.38 | 0 | PASS |
| Direct3D12 | 1440p | FullNanite_Buf64 | 40 | 121.145 | 123.072 | 32.745 | 1.453 | 7.769 | 13.374 | 4.38 | 0 | PASS |
| Direct3D12 | 1440p | HW_MeshOnly | 40 | 120.894 | 129.157 | 24.054 | 1.335 | 4.380 | 12.892 | 4.38 | 0 | PASS |
| Direct3D12 | 1440p | IndexedVisibility | 40 | 120.461 | 123.414 | 21.534 | 1.320 | 1.430 | 12.710 | 4.38 | 0 | PASS |
| Direct3D12 | 1440p | GPUIndirectLOD | 40 | 114.135 | 121.429 | 33.759 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Direct3D12 | 1440p | CPUForward | 40 | 114.336 | 117.897 | 25.394 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Vulkan | 1080p | FullNanite_R64 | 1000 | 196.250 | 214.330 | 14.480 | 1.691 | 5.483 | 4.034 | 4.38 | 0 | PASS |
| Vulkan | 1080p | FullNanite_Buf64 | 40 | 196.274 | 202.847 | 19.091 | 1.839 | 8.046 | 4.071 | 4.38 | 0 | PASS |
| Vulkan | 1080p | HW_MeshOnly | 40 | 197.647 | 207.943 | 15.618 | 1.615 | 5.050 | 4.304 | 4.38 | 0 | PASS |
| Vulkan | 1080p | IndexedVisibility | 40 | 199.976 | 209.855 | 9.138 | 1.442 | 0.777 | 4.005 | 4.38 | 0 | PASS |
| Vulkan | 1080p | GPUIndirectLOD | 40 | 196.280 | 205.931 | 31.715 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Vulkan | 1080p | CPUForward | 40 | 195.004 | 203.897 | 32.028 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Vulkan | 1440p | FullNanite_R64 | 40 | 200.092 | 205.822 | 21.744 | 1.657 | 6.775 | 7.389 | 4.38 | 0 | PASS |
| Vulkan | 1440p | FullNanite_Buf64 | 40 | 199.422 | 206.095 | 26.583 | 1.796 | 9.934 | 8.315 | 4.38 | 0 | PASS |
| Vulkan | 1440p | HW_MeshOnly | 40 | 196.301 | 203.626 | 21.510 | 1.650 | 6.505 | 7.862 | 4.38 | 0 | PASS |
| Vulkan | 1440p | IndexedVisibility | 40 | 198.940 | 204.726 | 16.931 | 1.689 | 0.969 | 8.744 | 4.38 | 0 | PASS |
| Vulkan | 1440p | GPUIndirectLOD | 40 | 197.884 | 202.504 | 49.102 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |
| Vulkan | 1440p | CPUForward | 40 | 194.181 | 200.471 | 49.590 | 0.000 | 0.000 | 0.000 | 4.38 | 0 | PASS |

---

## 4. Key Speedup, Streaming Cap & Fallback Parity Summary

1. **Resolve Speedup vs M23 v1 Baseline (`19.6 ms` at `1080p`):**
   - **Direct3D 12 (`--no-validation`):** Two-stage `VisMaterialEvaluate + VisDeferredLighting` runs in **`4.263 ms`** (`8.884 ms` validated) — **`4.60x` speedup** (`2.21x` validated) over M23 v1 Visibility Buffer (`19.6 ms`).
   - **Vulkan 1.3 (`--no-validation`):** `VisMaterialEvaluate + VisDeferredLighting` runs in **`3.431 ms`** (`4.034 ms` validated) — **`5.71x` speedup** (`4.86x` validated) over M23 v1.
2. **Whole-Frame Nanite vs `CPUForward` & `GPUIndirectLOD` (`10.61M` source triangles at `1080p`, `--no-validation`):**
   - **Direct3D 12:** `FullNanite_R64` (`10.313 ms`) vs `CPUForward` (`21.938 ms`) -> **`2.13x` GPU speedup**; vs `GPUIndirectLOD` (`13.422 ms`) -> **`1.30x` GPU speedup**.
   - **Vulkan 1.3:** `FullNanite_R64` (`12.161 ms`) vs `CPUForward` (`20.169 ms`) -> **`1.66x` GPU speedup**; vs `GPUIndirectLOD` (`18.792 ms`) -> **`1.55x` GPU speedup**.
3. **Sub-Pixel Software Rasterizer Speedup (`KiteM26RasterAndCullTests`, `3.15M` sub-pixel triangles at `1280x720`):**
   - **Direct3D 12 Release:** `1.99x` (`R64_UINT`) / `1.60x` (`RWByteAddressBuffer` fallback) over HW rasterization (`100%` watertight edge parity, `0` holes, `maxDepthErr <= 5.96e-8`).
   - **Vulkan 1.3 Release:** `1.73x–1.79x` (`R64_UINT`) / `1.90x–2.22x` (`Buf64`) over HW rasterization.
4. **Streaming Budget & Steady-State Memory Compliance:**
   - Dedicated `FixedSlotPagePool` Peak Usage across `1,000` frames at `10.61M` source tris: **`4.38 MB <= 64.00 MB`** cap (`35` resident `128 KB` slots), **`0` WaitIdle drains**, and **`Steady Mem Delta = 0 B`** across all `24/24` Release & Debug cells.
5. **Fallback Matrix Parity:**
   - All `6` policy routes (`FullNanite_R64`, `FullNanite_Buf64`, `HW_MeshOnly`, `IndexedVisibility`, `GPUIndirectLOD`, `CPUForward`) rendered `> 5%` verified non-black coverage (`1080p`: `391,847–392,006` px; `1440p`: `697,044–697,383` px) with `0` `[NRI Error]` on both Direct3D 12 and Vulkan.

---

## 5. Debug CTest Sanity Run (`build/Tests/Debug/KiteM26NaniteScorecardTests.exe`, `363.87 sec`)

- **Configuration:** Validated Debug build (`SoakFrames = 30`, `MatrixFrames = 10`), D3D12 + Vulkan 1.3, `0` `[NRI Error]`:
  - `Direct3D12 | 1080p | FullNanite_R64`: `30` frames, `GPU p50 = 12.851 ms` (`DAG+Cull = 1.113 ms`, `HW+SW Rast = 3.078 ms`, `MatEval+Light = 6.180 ms`), `Pool Peak = 4.38 MB`, `Steady Mem Delta = 0 B`, **PASS**
  - `Vulkan | 1080p | FullNanite_R64`: `30` frames, `GPU p50 = 2.270 ms` (`DAG+Cull = 0.246 ms`, `HW+SW Rast = 0.674 ms`, `MatEval+Light = 0.465 ms`), `Pool Peak = 4.38 MB`, `Steady Mem Delta = 0 B`, **PASS**
  - All remaining `22/22` Debug matrix cells across `FullNanite_Buf64`, `HW_MeshOnly`, `IndexedVisibility`, `GPUIndirectLOD`, and `CPUForward` (`1080p` & `1440p`): **PASS** (`Pool Peak = 4.38 MB`, `Steady Mem Delta = 0 B`).
