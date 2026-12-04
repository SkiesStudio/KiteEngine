# Milestone 28 — Advanced Scene Rendering Scorecard

**Milestone:** M28 — Advanced Scene Rendering  
**Benchmark Suite:** `KiteM28AcceptanceAndScorecardTests` (`Tests/src/Test_M28AcceptanceAndScorecard.cpp`)  
**Fixtures Covered:** `M28_ProbeParityAndOctahedral`, `M28_LayeredDecalsAndMasks`, `M28_IntegratedSceneUnification`  
**Packaged Runtime Gate:** `scripts/verify_runtime_export.py --configuration Release` (`5/5 PASS` across `empty`, `vehicle`, `spline`, `terrain`, `project`, `1450.61s`)  
**Status:** Verified PASS across Direct3D 12 and Vulkan 1.3 (`0` `[NRI Error]`)

---

## 1. Hardware & RHI Test Environment

- **GPU Adapter:** `NVIDIA GeForce RTX 3070` (`8232 MB` dedicated VRAM)
- **Backends Verified:**
  - **Direct3D 12 (`ID3D12Device14`):** SM `6.6+`, Hardware Mesh Shaders (`TaskThreads=128`, `MeshThreads=128`, `OutVerts=256`, `OutPrims=256`, `Payload=16384 B`), Bindless Tier 2, Conservative Rasterization Tier 3, Enhanced Resource Barriers, Placed Resource Primitives `AVAILABLE`, Transient Aliasing `PROBE REQUIRED` (`SupportsTransientResourceAliasing = false`).
  - **Vulkan 1.3:** SM `6.6+`, Hardware Mesh Shaders, Bindless Tier 2, Transient Aliasing `PROBE REQUIRED` (`SupportsTransientResourceAliasing = false`).
- **Measurement Protocol:**
  - **1080p Release Production Soak (`--soak --frames 1000 --width 1920 --height 1080 --no-validation`):** `1,000` measured frames on `M28_IntegratedSceneUnification` plus canonical `M28_ProbeParityAndOctahedral` and `M28_LayeredDecalsAndMasks` passes on both Direct3D 12 and Vulkan 1.3 (`472.75s` total).
  - **1080p Release Validated Sanity (`--frames 16 --width 1920 --height 1080`):** Full RHI validation enabled (`411.17s` total, `0` `[NRI Error]`).
  - **Default CTest Sanity (`512x288`, `6` frames, full RHI validation):** Release (`346.40s`, `0` `[NRI Error]`) and Debug (`294.95s`, `0` `[NRI Error]`).
  - *Thermal/Clock Note:* During `M28_LayeredDecalsAndMasks` timing capture, post-DecalBuffer SSR (`EnableSSR = true`) keeps the GPU in active P0 clocks (`64` warmup frames) so isolated decal micro-timings reflect steady-state frame load rather than idle GPU base clocks.
  - *Harness Note:* `CPU p50`/`p95` in headless CTest/standalone soak include synchronous test frame waits and diagnostic readbacks.

---

## 2. Release Production Timing & Quality Scorecard (`1080p`, `--no-validation`, `472.75s`)

Command: `.\build\Tests\Release\KiteM28AcceptanceAndScorecardTests.exe --soak --frames 1000 --width 1920 --height 1080 --no-validation`

### 2.1 Fixture Quality & Memory Summary

| Backend | Res | Fixture | Measured Frames | Quality Metric | Observed Value | Gate | CPU p50 / p95 (ms) | GPU p50 / p95 (ms) | Steady Mem Delta (B) | Status |
|---|---|---|---:|---|---|---|---:|---:|---:|---|
| Direct3D12 | 1080p | `M28_ProbeParityAndOctahedral` | — | Cubemap vs Oct PSNR | `50.9855 dB` | `>= 42.0 dB` | — | — | — | PASS |
| Direct3D12 | 1080p | `M28_LayeredDecalsAndMasks` | — | Vis vs Fwd PSNR | `66.1079 dB` | `>= 40.0 dB` | — | `DecalBufferPass` `0.18944 / 0.402739` | — | PASS |
| Direct3D12 | 1080p | `M28_IntegratedSceneUnification` | `1000` | Vis vs Fwd PSNR | `46.1110 dB` | `>= 40.0 dB` | `45.2194 / 214.141` | `7.75782 / 18.749` | `0` (`879,587,328` -> `879,587,328`) | PASS |
| Vulkan | 1080p | `M28_ProbeParityAndOctahedral` | — | Cubemap vs Oct PSNR | `50.9856 dB` | `>= 42.0 dB` | — | — | — | PASS |
| Vulkan | 1080p | `M28_LayeredDecalsAndMasks` | — | Vis vs Fwd PSNR | `66.1079 dB` | `>= 40.0 dB` | — | `DecalBufferPass` `0.145408 / 0.626227` | — | PASS |
| Vulkan | 1080p | `M28_IntegratedSceneUnification` | `1000` | Vis vs Fwd PSNR | `46.1110 dB` | `>= 40.0 dB` | `31.2788 / 37.5076` | `6.23155 / 12.9684` | `0` (`989,291,184` -> `989,291,184`) | PASS |

### 2.2 Isolated `DecalBufferPass` Breakdown (`M28_LayeredDecalsAndMasks`, `1080p`, `--no-validation`)

Target budget: `DecalBufferPass <= 0.50 ms` (p50) at `1080p`.

| Backend | `DecalTileCull` p50 (ms) | `DecalProject` p50 (ms) | Combined `DecalBufferPass` p50 (ms) | Combined `DecalBufferPass` p95 (ms) | Gate (`p50 <= 0.50 ms`) |
|---|---:|---:|---:|---:|---|
| Direct3D12 | `0.057344` | `0.132096` | `0.189440` | `0.402739` | PASS |
| Vulkan | `0.053696` | `0.090864` | `0.145408` | `0.626227` | PASS |

### 2.3 `1,000`-Frame Integrated Scene Pass Timings (`M28_IntegratedSceneUnification`, `1080p`, `--no-validation`)

| Render Pass | Direct3D12 p50 (ms) | Direct3D12 p95 (ms) | Vulkan p50 (ms) | Vulkan p95 (ms) |
|---|---:|---:|---:|---:|
| `VisBufferStage1Extract` | `0.109568` | `0.212019` | `0.107520` | `0.182272` |
| `PreOpaqueReceiverPrep` | `0.019456` | `0.041984` | `0.012288` | `0.022528` |
| `DecalTileCull` | `0.097280` | `0.161792` | `0.080896` | `0.123904` |
| `DecalProject` | `0.185344` | `0.987955` | `0.142336` | `0.287744` |
| `VisMaterialEvaluate` | `0.414720` | `2.398770` | `0.382656` | `1.402070` |
| `VisDeferredLighting` | `0.986112` | `2.924650` | `0.456704` | `0.889907` |
| `MotionVectorsVisComposite` | `0.035840` | `0.367667` | `0.040960` | `0.316621` |
| `PlanarResolve` | `0.120832` | `1.373340` | `0.129024` | `0.509184` |
| `SSRCompute` | `1.521660` | `2.950600` | `1.312770` | `2.264470` |
| `SSRApply` | `1.365500` | `3.009690` | `1.428480` | `2.242560` |
| `TAAResolve` | `0.386048` | `1.444250` | `0.374784` | `0.826470` |

---

## 3. Validated Runs (`EnableValidation = true`, `0` `[NRI Error]`)

### 3.1 `1080p` Validated Sanity (`--frames 16 --width 1920 --height 1080`, `411.17s`)

| Backend | `DecalBufferPass` p50 (ms) (`TileCull` / `Project`) | Integrated `CPU p50` (ms) | Integrated `GPU p50` (ms) | Steady Mem Delta (B) | `[NRI Error]` |
|---|---:|---:|---:|---:|---:|
| Direct3D12 | `0.541696` (`0.157696` / `0.380416`) | `59.0531` | `15.8536` | `0` | `0` |
| Vulkan | `0.314880` (`0.099328` / `0.215552`) | `35.6484` | `4.55987` | `-589,824` | `0` |

### 3.2 Default CTest Matrix (`512x288`, `6` frames, Release & Debug)

| Configuration | Duration | Backend | Probe PSNR | Decal PSNR | Integrated PSNR | `DecalBufferPass` p50 (ms) | Integrated `GPU p50` (ms) | Steady Mem Delta (B) | `[NRI Error]` |
|---|---:|---|---:|---:|---:|---:|---:|---:|---:|
| Release CTest | `346.40s` | Direct3D12 | `51.7502 dB` | `66.0274 dB` | `50.0412 dB` | `0.102912` (`0.030720` / `0.069632`) | `12.0627` | `0` | `0` |
| Release CTest | `346.40s` | Vulkan | `51.7503 dB` | `66.0274 dB` | `50.0412 dB` | `0.132608` (`0.050176` / `0.081408`) | `5.32890` | `0` | `0` |
| Debug CTest | `294.95s` | Direct3D12 | `51.7502 dB` | `66.0274 dB` | `50.0412 dB` | `0.172032` (`0.039936` / `0.131072`) | `5.37242` | `0` | `0` |
| Debug CTest | `294.95s` | Vulkan | `51.7503 dB` | `66.0274 dB` | `50.0412 dB` | `0.091648` (`0.032768` / `0.058880`) | `6.31654` | `0` | `0` |

---

## 4. Transient Memory & Render-Graph Aliasing

- **Graph Opt-In Completed in M28:** All `5` M28 transient targets in `RenderTransientGraph` (`allowAlias = true`) declare non-overlapping pass lifetimes and pass the offline planner assertions in `KiteM28ContractAndPolicyTests`.
- **Live RHI Allocation Status:** Because `RHIDevice::m_Capabilities.SupportsTransientResourceAliasing` intentionally remains `false` (`PROBE REQUIRED` until hardware placed-heap validation is activated in M29B), `transient_uses_aliasing = 0` at runtime:
  - **Direct3D 12 (`1080p`):** `transient_unaliased_bytes = 192,282,624` (`183.38 MB`), `mem_delta_bytes = 0` over `1,000` frames.
  - **Vulkan 1.3 (`1080p`):** `transient_unaliased_bytes = 192,798,720` (`183.87 MB`), `mem_delta_bytes = 0` over `1,000` frames.
- **Zero-Leak Result:** Both D3D12 and Vulkan sustained `mem_delta_bytes = 0` across all `1,000` steady-state soak frames (`M28_IntegratedSceneUnification`).

---

## 5. Octahedral Probe & Architecture Handoff Decisions (M29 / M30)

1. **Octahedral Probe Default Verdict (`Hold (Cubemap Default)`):** Per `docs/reviews/M28_OCTAHEDRAL_EVALUATION.md`, production reflection probes keep cubemap storage as default while maintaining opt-in octahedral parity (`50.9855 dB` D3D12 / `50.9856 dB` Vulkan `>= 42.0 dB` at `1080p`). Revisit in M29/M30 only if higher-resolution IBL probe atlases encounter memory bandwidth pressure.
2. **Transient Placed-Heap Activation (M29B):** Once `SupportsTransientResourceAliasing` is enabled and validated in M29B, the `5` M28 transient targets already carry `allowAlias = true` and require no render-graph lifetime rework.
3. **Ray-Tracing Unification Path (M16 RT):** Live RT-On reflection/lighting comparisons remain `DEFERRED (pending M16 RT)`; `M28` scene extraction, D-Buffer receiver/layer masks, and unified `VisibilityBuffer` + `CPUForward` view paths are ready to integrate without route divergence.
