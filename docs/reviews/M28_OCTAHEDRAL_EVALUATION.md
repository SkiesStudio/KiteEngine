# M28 Post-M26 Octahedral Reflection Probe Evaluation Report

- **Date:** 2026-12-05
- **Baseline Commit:** `5d534ff2` (post-M26 two-stage `VisMaterialEvaluate` + `VisDeferredLighting` and M28 `D0.1`–`D0.3b` convergence)
- **Hardware:** NVIDIA GeForce RTX 3070 (8232 MB Dedicated VRAM)
- **APIs Tested:** Direct3D 12 (`ID3D12Device14`) and Vulkan `1.3` / `1.4`
- **Harness:** `KiteM28OctahedralEvalTests.exe --full-eval --no-validation` (`Tests/src/Test_M28OctahedralEval.cpp`)
- **Resolution & Schedule:** `1920x1080`, fixed-camera ABBA (`Cubemap -> Octahedral -> Octahedral -> Cubemap`), `N = 60` timed frames per configuration (`2` warmup frames per switch), PBR chrome roughness sweep `[0.04, 0.25, 0.55, 0.85]` illuminated by dynamic `128x128` 6-mip box reflection probe with parallax correction on M26's two-stage `VisibilityIndexed` (`VisMaterialEvaluate` + `VisDeferredLighting`) pipeline.

---

## 1. Frozen Acceptance Gates (`MILESTONE_28_SCENE_RENDERING/PLAN.md`)

To promote `ReflectionProbeStorageMode::Octahedral` as the `Auto` default over M15's cubemap storage (`ReflectionProbeStorageMode::Cubemap`), **all 5 quantitative gates must pass on both Direct3D 12 and Vulkan**:

| Gate | Threshold |
| :--- | :--- |
| Visual fidelity vs M15 cubemap reference | `PSNR >= 42.0 dB` |
| Seam continuity delta (horizontal/vertical midline gradient delta) | `<= 0.015` |
| Resident probe cache VRAM saving (`Cube N -> Oct 2*N`) | `>= 25.0%` |
| Dynamic prefilter compute delta (`Oct` vs `Cube`) | `<= +15.0%` |
| 1080p sampling delta (`VisDeferredLighting` P50) | `<= +0.10 ms` |

---

## 2. Directly Measured Post-M26 ABBA Results (`1920x1080` Release)

| Metric | Direct3D 12 | Vulkan | Frozen Threshold | Pass (D3D12 / VK) |
| :--- | ---: | ---: | :--- | :--- |
| **Geometry / Shading Route** | `VisibilityTaskMesh`/`VisibilityIndexed` | `VisibilityTaskMesh`/`VisibilityIndexed` | M26 Two-Stage VisDeferredLighting | **PASS / PASS** |
| **PSNR (Octahedral vs Cubemap)** | **54.4003 dB** | **54.3993 dB** | `>= 42.0 dB` | **PASS / PASS** |
| **Seam Gradient Delta** | **0.0007416** | **0.0007417** | `<= 0.015` | **PASS / PASS** |
| **Cubemap Probe Cache Bytes** | `1,047,552 B` (1023 KiB) | `1,047,552 B` (1023 KiB) | Baseline (`128^2 x 6 x 6 mips`) | — |
| **Octahedral Probe Cache Bytes** | `698,368 B` (682 KiB) | `698,368 B` (682 KiB) | `Oct 2*N` with 1-texel border gutters | — |
| **Resident VRAM Saving** | **33.33%** (`349,184 B`) | **33.33%** (`349,184 B`) | `>= 25.0%` | **PASS / PASS** |
| **Octahedral Fallbacks Triggered** | `0` (`octProbes=1`) | `0` (`octProbes=1`) | `0` unexpected fallbacks | **PASS / PASS** |
| **Prefilter P50 (`Cubemap -> Oct`)** | `17.4627 -> 17.6240 ms` (**+0.92%**) | `22.3412 -> 22.3868 ms` (**+0.20%**) | `<= +15.0%` | **PASS / PASS** |
| **1080p `VisDeferredLighting` P50 (`Cube -> Oct`)** | `2.05568 -> 3.05510 ms` (**+0.9994 ms**) | `1.32301 -> 0.92979 ms` (**-0.3932 ms**) | `<= +0.10 ms` | **FAIL (D3D12) / PASS (VK)** |
| **1080p GPU Frame P50 (`Cube -> Oct`)** | `4.89984 -> 6.67699 ms` (`+1.7772 ms`) | `4.48461 -> 4.30899 ms` (`-0.1756 ms`) | Informational | — |
| **1080p CPU WaitIdle P50 (`Cube -> Oct`)** | `17.0531 -> 17.0766 ms` (`+0.0235 ms`) | `14.5297 -> 13.9015 ms` (`-0.6282 ms`) | Informational | — |

### Additional Sanity Check (`256x256` Release & Validated Debug CTest)
- **Release `256x256` CTest (`KiteM28OctahedralEvalTests`):**
  - D3D12: `PSNR = 50.8732 dB`, `seamGradDelta = 0.001395`, `VisDeferredLighting = 0.1654 -> 0.4137 ms` (`+0.248 ms`)
  - Vulkan: `PSNR = 50.8731 dB`, `seamGradDelta = 0.001395`, `VisDeferredLighting = 0.2555 -> 0.2570 ms` (`+0.002 ms`)
- **Debug Validation (`KiteM28OctahedralEvalTests`):** `0` NRI/D3D12/Vulkan validation errors on both backends (`PSNR = 50.87 dB`).

---

## 3. Decision & Verdict

- **Verdict:** **`Hold (Cubemap Default)`**
- **Rationale:**
  - `ReflectionProbeStorageMode::Octahedral` cleanly achieves exceptional visual fidelity (`54.40 dB` PSNR), negligible seam discontinuity (`0.00074`), substantial probe VRAM reduction (`-33.33%`), neutral prefilter cost (`+0.92%` D3D12 / `+0.20%` Vulkan), and a net speedup in Vulkan `VisDeferredLighting` (`-0.39 ms` at 1080p).
  - However, on **Direct3D 12** at `1920x1080`, sampling the 2D octahedral texture array inside `VisDeferredLighting` incurs a **+0.9994 ms** P50 regression (`2.05568 ms -> 3.05510 ms`), exceeding the strict `<= +0.10 ms` gate. Because promotion requires passing all 5 gates on **both** D3D12 and Vulkan, `ReflectionProbeStorageMode::Auto` remains mapped to **`Cubemap` by default**.
  - Explicit opt-in (`ReflectionProbeStorageMode::Octahedral`) remains production-ready, validation-clean, and available for memory-constrained projects or Vulkan-first targets. D3D12 octahedral sampling divergence/ALU cost is deferred for follow-up profiling in Milestone 30.
