# Milestone 44 — Nanite 2.0 Scorecard (`C44-12`)

- **Milestone:** `MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION` (`Phase 73.0`–`73.3`)
- **Commit Baseline:** `8d88b134` (`M44-D2.1`, followed by `M44-D2.2` docs closure)
- **Test Harness:** `KiteM44Nanite2ScorecardTests` (`Tests/src/Test_M44Nanite2Scorecard.cpp`)
- **Hardware Under Test:** NVIDIA GeForce RTX 3070 (`8232 MB` dedicated VRAM) — `Direct3D12` (`ID3D12Device14`) and `Vulkan 1.3`
- **Status:** **PASS** (CPU + GPU Debug w/ NRI Validation + GPU Release 24-frame heavy run + Architecture + Strict VFS Runtime Export; see explicit `NOT RUN` scope at bottom)

---

## 1. 20M+ Virtual Triangle Open-World Scorecard (`±100 km` LWC)

Target workload: `20,742,144` virtual triangles across `4,548` scene instances (`3,994` eligible visibility draws / DAG candidate instances reported in D3D12 JSON telemetry) at `±100 km` LWC world coordinates, exercising live `VPAG` streaming (`VirtualGeometryStreamer`), Nanite Landscape virtual splat pooling (`space9`), programmable SW rasterization (`Cutout`/WPO), GPU spline deformation, and adaptive GPU micro-displacement (`VisBufferTessellateDice.hlsl`).

### 1.1 Release Heavy Run (`--frames 24 --no-validation`, `1280x720`)

Command:
```powershell
build/Tests/Release/KiteM44Nanite2ScorecardTests.exe --gpu --frames 24 --no-validation --export-json build/m44_scorecard_release.json
```
Result: **PASS** (`40.34s` elapsed)

| Metric | Direct3D 12 | Vulkan 1.3 |
|---|---:|---:|
| Resolution | `1280x720` | `1280x720` |
| Virtual Triangles | `20,742,144` | `20,742,144` |
| Instances | `4,548` | `4,548` |
| Frames Captured | `24` (`23` valid GPU timestamp frames) | `24` (`24` valid GPU timestamp frames) |
| Frame Time (`Avg` / `P50` / `P95` ms) | `114.27` / `110.73` / `133.50` | `93.21` / `91.99` / `99.16` |
| GPU Time (`Avg` / `P50` / `P95` ms) | `23.14` / `20.12` / `40.07` | `5.08` / `3.01` / `6.50` |
| JSON `gpuMs` (`min` / `p50` / `p95` / `p99` / `max` / `avg`) | `16.3686` / `19.5011` / `39.8327` / `42.5101` / `43.1974` / `23.1489` | `2.2922` / `2.8938` / `6.4733` / `30.5057` / `37.6770` / `5.0830` |
| JSON `commandRecordMs` (`p50`) | `2.2848` ms | `2.0574` ms |
| Page Pool Used / Budget | `0.50 MB` / `256.00 MB` | `0.50 MB` / `256.00 MB` |
| Resident `VPAG` Pages / Uploaded | `4` / `4` | `4` / `4` |
| `VirtualSplat` Pages Resident | `4` | `4` |
| Tessellated Instances (`TessInst`) | `20` | `20` |
| Steady-State Memory Delta | `0` bytes | `0` bytes |
| Lit Pixels | `533,452` | `533,452` |
| VRAM Committed / Budget (`JSON v2`) | `1,007,190,016` / `7,602,176,000` B | `1,770,987,520` / `7,751,360,512` B |
| Transient Aliasing Ratio (`JSON v2`) | `1.2857` | `1.2857` |

Additional observed Release JSON v2 telemetry notes:
- `build/m44_scorecard_release_d3d12.json` (`"naniteTelemetry"`): `valid = true`, `eligibleVisDraws = 3994`, `dagCandidateInstances = 3994`, `pagePoolUsedBytes = 524288`, `pagePoolBudgetBytes = 268435456`, `residentPages = 4`, `totalPagesRequested = 3`, `totalPagesUploaded = 4`, `virtualSplatResidentPages = 4`, `virtualSplatCapacityPages = 256`, `virtualSplatBytes = 2113536`, `tessellatedInstanceCount = 20`, `tessellationDiceQueueBytes = 65680`.
- `build/m44_scorecard_release_vulkan.json` pass breakdown (`p50Ms`): `VisBufferSWRaster = 0.3578`, `VisMaterialEvaluate = 0.1709`, `VisDeferredLighting = 0.4977`, `VSMClusterCull = 2.3402`, `VSMShadowRaster = 0.9058` (`"naniteTelemetry"` was `valid = false` in the second exported JSON after D3D12 shutdown/restart, whereas `[SCORECARD]` stdout counters above confirmed `ResidentPages = 4`, `VirtualSplatPages = 4`, `TessInst = 20`).

### 1.2 Debug GPU Run (`KiteM44Nanite2ScorecardTests_GPU`, NRI Validation ON, `--frames 4`, `640x360`)

Result: **PASS** (`83.87 sec` via CTest, `0` NRI/RHI validation errors)

| Backend | Avg / P50 / P95 Frame (ms) | Avg / P50 / P95 GPU (ms) | Pool Used / Budget | Resident / Uploaded | VirtualSplat / TessInst | Steady Delta / Lit Pixels |
|---|---:|---:|---:|---:|---:|---|
| Direct3D 12 | `1537.19` / `1538.64` / `1540.99` | `9.56` / `13.91` / `17.56` | `0.38 MB` / `256.00 MB` | `2` / `2` | `4` / `20` | `0` B / `133,953` |
| Vulkan 1.3 | `1506.84` / `1507.97` / `1510.65` | `14.65` / `15.25` / `19.05` | `0.38 MB` / `256.00 MB` | `2` / `2` | `4` / `20` | `0` B / `133,953` |

---

## 2. Sub-Feature GPU & Toolchain Gates Verified

| Check | Direct3D 12 | Vulkan 1.3 | Result |
|---|---|---|---|
| Adaptive GPU Tessellation (`Image` vs `BufferFallback` parity) | `Image(lit=16002) + BufferFallback(lit=16002)` | `Image(lit=16002) + BufferFallback(lit=16002)` | **PASS** |
| Nanite Visualizers (`TessellationPatches=10`, `VirtualSplatPages=11`, `StreamingResidency=12`) | Distinct non-black overlays | Distinct non-black overlays | **PASS** |
| Release Sequential GPU Regressions (`KiteM44*`, `KiteM26*`, `KiteM29*`, `KiteM36B*`, `KiteM37B*`) | `24/24` PASS | `24/24` PASS | **PASS** |
| Debug CPU Test Suite (`ctest -C Debug -L cpu -j 8`) | `48/48` PASS (CPU) | N/A | **PASS** |
| Architecture Boundary Check (`python scripts/check_architecture.py --root .`) | `1142` files, `36` CMake files, `0` violations | N/A | **PASS** |
| Strict VFS Release Exports (`verify_runtime_export.py` across `empty`, `vehicle`, `spline`, `terrain`, `project`) | `5/5` exit `0` (`missing-package` exit `1`) | `5/5` exit `0` | **PASS** |

---

## 3. Scope Not Covered (`NOT RUN`)

- **Interactive Editor GUI Inspection:** Manual visual inspection of `ProfilerPanel` (`Nanite Telemetry`) and Viewport `Nanite Visualize` dropdown modes `10..12` interactively inside running `KiteEditor.exe` is `NOT RUN`.
- **Second-Vendor GPU Hardware:** Standalone execution on AMD RDNA or Intel Arc GPUs is `NOT RUN` (all GPU passes above ran on NVIDIA GeForce RTX 3070).
