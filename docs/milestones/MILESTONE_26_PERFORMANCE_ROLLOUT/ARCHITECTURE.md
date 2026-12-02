# Milestone 26 — Performance and Rollout Architecture

## 1. Target and Scope

Phase 55 serves as the final qualification, stabilization, and release gating layer of KiteEngine. Its primary objective is to convert verified experimental features (such as M13 Phase 43.3 Async Render Thread, M16 Ray Tracing, M22 Simulation LOD, M23/M28 GPU-driven Geometry & Nanite Virtual Geometry, M24 Decals/Octahedral Probes, M25 Visual Diagnostics/Profiling, M27 Physics, and M29 Virtual Shadow Maps & Compute Skeletal Nanite) into stable, production-grade engine defaults without introducing regressions in image quality, fallback behavior, resource lifetimes, or application startup. (Post-rollout world/plugin systems `M30` Navigation and `M31` Wind execute after M26 alongside `Plugins/AI` and `Plugins/Weather`.)

Rollout is an authoritative architectural decision layer: features are promoted based on reproducible, empirical measurements across supported hardware tiers, rather than arbitrary assumptions.

---

## 2. Architecture and Subsystem Boundaries

```mermaid
flowchart TD
    Bench["C26-01: Canonical M15-M29 Benchmark Matrix"] --> Metrics["C26-03: Cross-Pass Frame-Time & Memory Telemetry"]
    Image["C26-02: Multi-Backend Image Parity"] --> QualityGate["Quality & Parity Gating"]
    Stress["C26-04: Device Recovery & Lifetime Stress"] --> StabilityGate["Stability & Reliability Gating"]
    Metrics --> Cutover["C26-05 / C26-06: Production Cutover, Async RT Qualification & Promotion"]
    QualityGate --> Cutover
    StabilityGate --> Cutover
    Cutover --> StableDefaults["Stable Engine & Editor Release Defaults"]
```

### 2.1. Telemetry Aggregation and Benchmarking Framework (`C26-01`, `C26-03`)
- **Standardized Canonical Scene Matrix:** Benchmarking executes against reproducible live fixtures (`M15_Showcase` / `MaterialReference`, `M16` Material Graph Studio set, `M19` 128-actor skeletal fixture, `M20` dense GPU VFX fixture, `M21` packaged integrated gameplay + Prefab Variants fixture, `M23`/`M28` dense & `10M+`-triangle Nanite geometry/streaming fixtures, `M24` Decals/Probes, `M25` Visual Diagnostics/Profiling, `M27` Physics, and `M29` VSM & Skeletal Nanite fixtures).
- **Deterministic Camera Paths:** Automated flying camera splines ensure identical viewpoint sequences across runs, eliminating human interaction variance.
- **Percentile Frame Metrics:** Measurements capture minimum, median (p50), 95th percentile (p95), 99th percentile (p99), and maximum frame times for CPU main thread, worker threads, simulation LOD, and GPU execution.
- **Cross-Pass Hardware-Isolated Profiling:** Aggregates M15/M25's verified native NRI GPU timestamp queries (calibrated against `CommandQueue::GetTimestampFrequency()`) across all M15–M29 passes into one machine-readable scorecard. CPU profiling uses monotonic `std::chrono::steady_clock` with nanosecond precision.
- **Memory Tracking:** Tracks VRAM commit/reservation, transient heap aliasing efficiency, and host heap allocations per frame.

### 2.2. Multi-Backend Image Parity (`C26-02`)
- **Cross-Backend Golden Comparison:** Renders identical scenes on Direct3D 12, Vulkan 1.3, and legacy OpenGL 4.5.
- **Automated Differential Analysis:**
  - Peak Signal-to-Noise Ratio (PSNR): $\text{PSNR} \ge 40.0\text{ dB}$ for equivalent PBR lighting passes.
  - Structural Similarity Index (SSIM): $\text{SSIM} \ge 0.985$.
  - Exact maximum channel error thresholds ($\Delta \text{RGB} \le 4/255$) to distinguish precision differences from functional bugs.
- **Fallback Verification:** Validates that when hardware features (e.g. Mesh Shaders, Ray Tracing, Local Shadow Atlas) are unsupported, the engine falls back gracefully to classical indexed draws or analytical lighting with visible diagnostics.

### 2.3. Reliability, Device Recovery, and Stress (`C26-04`)
- **Window and Presentation Stress:** High-frequency viewport resize sweeps, rapid window minimization/restoration, and multi-monitor DPI transitions.
- **Simulated Device Loss:** Injects `DXGI_ERROR_DEVICE_RESET` / `VK_ERROR_DEVICE_LOST` to verify that `RHIDevice` tears down transient command pools, re-allocates pipelines, and restores scene rendering without fatal process termination.
- **Lifetime & Resource Leaks:** Validates zero dangling GPU descriptor handles, leak-free shutdown via MSVC CRT debug heap checks, and zero NRI/Vulkan Validation Layer errors.

### 2.4. Production Cutover and Promotion Policy (`C26-05`, `C26-06`)
- **Tiered Promotion Matrix:**
  - *Tier A (Production Default):* Tested on $\ge 2$ GPU vendors, passes full CTest suite, zero validation errors, 99% frame time $\le 16.6\text{ ms}$ (60 FPS) in benchmark scenes (includes explicit qualification gate for M13 Phase 43.3 Asynchronous Render Thread default promotion).
  - *Tier B (Opt-In / Experimental):* High-end features (e.g. Meshlet DAGs, real-time DDGI, Hardware Ray Tracing) accessible via explicit project settings or command-line flags (`--enable-mesh-shaders`).
  - *Tier C (Deprecated / Fallback):* Legacy paths maintained strictly for compatibility (e.g. OpenGL Forward renderer), emitting clear diagnostics.

---

## 3. Technology and Constraints

1. **Hardware Calibration:** Every published measurement must record GPU model, driver version, VRAM capacity, CPU model, OS build, resolution, and compilation profile (`Debug` vs `Release`).
2. **Deterministic CI/CD Integration:** Performance regression suites must run in headless test environments with fixed execution boundaries to prevent flaky CI results.
3. **No Phantom Optimizations:** Micro-optimizations that degrade readability without measurable frame-time reduction ($\ge 0.2\text{ ms}$) are rejected.
