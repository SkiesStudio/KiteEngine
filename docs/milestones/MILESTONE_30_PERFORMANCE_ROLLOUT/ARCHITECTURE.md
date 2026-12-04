# Milestone 30 — Performance and Rollout Architecture

## 1. Target and Scope

Phase 59 serves as the final qualification, stabilization, and release gating layer of KiteEngine (formerly M26 / OPT-20). Its primary objective is to convert verified experimental and hardened rendering, animation, physics & VFX capabilities (such as M13 Phase 43.3 / [M29B Render Architecture Hardening, Concurrency & Transient VRAM](../MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md) — `IRenderFeature` modularity, Zero-String `RenderWorld` 2.0 + Delta GPU Upload, Unified RDG + Physical Transient VRAM Aliasing, Async Render Thread `RenderWorker`, `AsyncComputeQueue` + `AsyncCopyQueue`, hitch-free Async PSOs, `InternalRenderExtent`/`OutputDisplayExtent` DRS Render Scale, and GPU Crash Breadcrumbs — plus [M29C Animation Performance, Compression & Modularity](../MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/ARCHITECTURE.md) `KTDC ANIM`, `48 B` `SkeletalVertex`, parallel Foot IK, and SIMD SoA crowd pose throughput, [M29D Physics Performance, Concurrency & Open-World Scale Hardening](../MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/ARCHITECTURE.md) lock-free `PhysicsContactCollector`, coalesced `MarkBroadPhaseDirty()`, zero-alloc contact dispatch, batched wind, 4-layer BroadPhase, `OpenWorld` scale presets & `DOUBLE_PRECISION` qualification, and [M29E VFX Performance, Concurrency & GPU Compute Hardening](../MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/ARCHITECTURE.md) `enkiTS` CPU VFX, `O(1)` ribbons, live `ExposedParam` CBV, stage-batched `DispatchIndirect` GPU sim, `128K` GPU Radix Sort & `space3` clustered VFX — along with M16 Ray Tracing, M22 Simulation LOD, M23/M26 GPU-driven Geometry & Nanite Virtual Geometry, M28 Decals/Octahedral Probes, M24 RHI-only Core Refactor + Visual Diagnostics, M25 Property Reflection + Data-Oriented Batch `PluginServices`, M27 Physics, and M29 Virtual Shadow Maps & Compute Skeletal Nanite) into stable, production-grade engine defaults and calibrated [`RenderQualityPreset`](../../../Engine/Renderer/include/Kite/RenderQualityPreset.hpp) profiles (`Low` / `Medium` / `High` / `Ultra` promoting `ToneMapping` with AgX/ACES options, `TAA`, `GTAO`, `ContactShadows`, `Bloom`, `ExposureHistogram`, `ClusteredLighting`, `BindlessMaterials`, and M29 `VSM` where supported) across D3D12 and Vulkan 1.3 without introducing regressions in image quality, fallback behavior, resource lifetimes, or application startup. (Post-rollout world/plugin systems [`M31`](../MILESTONE_31_NAVIGATION/ARCHITECTURE.md) Navigation and [`M32`](../MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) Wind execute after M30 alongside `Plugins/AI` and `Plugins/Weather`; benchmark handoffs also feed [`M36 Material System 2.0`](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md), [`M37 Open-World Lighting, Atmosphere & Color Pipeline 2.0`](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md), [`M38 Character Animation & Deformation 2.0`](../MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md), and [`M39 Visual FX 2.0`](../MILESTONE_39_VFX_SYSTEM_2_0/ARCHITECTURE.md).)

Rollout is an authoritative architectural decision layer: features are promoted based on reproducible, empirical measurements across supported hardware tiers, rather than arbitrary assumptions.

---

## 2. Architecture and Subsystem Boundaries

```mermaid
flowchart TD
    Bench["C30-01: Canonical M15-M29E Benchmark Matrix"] --> Metrics["C30-03: Cross-Pass Frame-Time & Memory Telemetry"]
    Image["C30-02: Multi-Backend RHI Parity (D3D12 vs Vulkan 1.3)"] --> QualityGate["Quality & Parity Gating"]
    Stress["C30-04: Multi-Queue Device Recovery & Lifetime Stress"] --> StabilityGate["Stability & Reliability Gating"]
    Metrics --> Cutover["C30-05 / C30-06: Production Cutover, Async RT/Multi-Queue Qualification & Promotion"]
    QualityGate --> Cutover
    StabilityGate --> Cutover
    Cutover --> StableDefaults["Stable Engine & Editor Release Defaults"]
```

### 2.1. Telemetry Aggregation and Benchmarking Framework (`C30-01`, `C30-03`)
- **Standardized Canonical Scene Matrix:** Benchmarking executes against reproducible live fixtures (`M15_Showcase` / `MaterialReference`, `M16` Material Graph Studio set, `M19` 128-actor skeletal fixture, `M20`/`M29E` `128K` Radix Sort & Clustered dense GPU VFX fixtures, `M21` packaged integrated gameplay + Prefab Variants fixture, `M23`/`M26` dense & `10M+`-triangle Nanite geometry/streaming fixtures, `M28` Decals/Probes, `M24` Visual Diagnostics/Profiling, `M25` Batch PluginServices scale fixture, `M27`/`M29D` Dense Physics `2,000+` active colliding bodies & `10,000+` static chunks, `M29` VSM & Skeletal Nanite, `M29B` Zero-String Extraction / Multi-Queue / Aliasing, and `M29C` `500`-actor SIMD Crowd & `48 B` Vertex / `KTDC ANIM` stress fixtures).
- **Deterministic Camera Paths:** Automated flying camera splines ensure identical viewpoint sequences across runs, eliminating human interaction variance.
- **Percentile Frame Metrics:** Measurements capture minimum, median (p50), 95th percentile (p95), 99th percentile (p99), and maximum frame times for CPU main thread, `RenderWorld` extraction, command recording (gating optional `RHIPrimaryCommandBatch` view-splitting on `> 3.0 ms`), worker threads, simulation LOD, physics step/contact dispatch, CPU/GPU VFX throughput, and GPU execution.
- **Cross-Pass Hardware-Isolated Profiling:** Aggregates M15/M24's verified native NRI GPU timestamp queries (calibrated against `CommandQueue::GetTimestampFrequency()`) and `ProfilerSession::ExportSummaryJson` across all M15–M29E passes (including `AsyncComputeQueue` overlap, `AsyncCopyQueue` DMA streaming, `M29C` SIMD crowd evaluation, `M29D` lock-free Jolt `PhysicsScene::Step` / `TrackedTempAllocator` headroom & `M29E` stage-batched GPU VFX / `128K` Radix Sort) into one machine-readable scorecard. CPU profiling uses monotonic `std::chrono::steady_clock` with nanosecond precision.
- **Memory Tracking:** Tracks VRAM commit/reservation, transient heap aliasing efficiency, and `MemoryTelemetryRegistry` `PhysicalBacking` vs `LogicalBreakdown` allocations per frame.

### 2.2. Multi-Backend RHI Image Parity (`C30-02`)
- **Cross-Backend Golden Comparison:** Renders identical scenes across the two native RHI backends: **Direct3D 12** and **Vulkan 1.3** (legacy OpenGL compatibility having been retired in M24).
- **Automated Differential Analysis:**
  - Peak Signal-to-Noise Ratio (PSNR): $\text{PSNR} \ge 40.0\text{ dB}$ for equivalent PBR lighting passes.
  - Structural Similarity Index (SSIM): $\text{SSIM} \ge 0.985$.
  - Exact maximum channel error thresholds ($\Delta \text{RGB} \le 4/255$) to distinguish precision differences from functional bugs.
- **Fallback Verification:** Validates that when hardware features (e.g. Mesh Shaders, Ray Tracing, Local Shadow Atlas) are unsupported on a D3D12/Vulkan device profile, the engine falls back gracefully to classical indexed/compute paths with visible diagnostics.

### 2.3. Reliability, Device Recovery, and Stress (`C30-04`)
- **Window and Presentation Stress:** High-frequency viewport resize sweeps, rapid window minimization/restoration, and multi-monitor DPI transitions.
- **Simulated Device Loss:** Injects `DXGI_ERROR_DEVICE_RESET` / `VK_ERROR_DEVICE_LOST` to verify that `RHIDevice` captures M29B GPU Crash Breadcrumbs, tears down transient placed heaps / multi-queue timeline fences / command pools, re-allocates pipelines, and restores scene rendering without fatal process termination.
- **Lifetime & Resource Leaks:** Validates zero dangling GPU descriptor handles, deterministic `EngineSubsystemRegistry` shutdown, leak-free shutdown via MSVC CRT debug heap checks, and zero NRI/D3D12/Vulkan Validation Layer errors across Async Render Thread + Multi-Queue execution.

### 2.4. Production Cutover and Promotion Policy (`C30-05`, `C30-06`)
- **Tiered Promotion Matrix:**
  - *Tier A (Production Default):* Tested on $\ge 2$ GPU vendors across D3D12 and Vulkan 1.3, passes full CTest suite, zero validation errors, 99% frame time $\le 16.6\text{ ms}$ (60 FPS) in benchmark scenes (includes explicit qualification gate for M13/M29B Asynchronous Render Thread, `AsyncComputeQueue` + `AsyncCopyQueue`, Physical Transient VRAM Aliasing, Zero-String `RenderWorld` 2.0, hitch-free Async PSOs, and DRS `RenderScale` promotion, plus calibrated `Low`/`Medium`/`High`/`Ultra` preset defaults enabling `ToneMapping` + AgX/ACES option, `TAA`, `GTAO`, `ContactShadows`, `Bloom`, `ExposureHistogram`, `ClusteredLighting`, `BindlessMaterials`, and M29 `VSM` on High/Ultra).
  - *Tier B (Opt-In / Experimental):* High-end features (e.g. Meshlet DAGs, real-time DDGI, Hardware Ray Tracing) accessible via explicit project settings or command-line flags (`--enable-mesh-shaders`). Post-M30 benchmark findings feed [`M36`](../MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md), [`M37`](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md), [`M38`](../MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md), and [`M39`](../MILESTONE_39_VFX_SYSTEM_2_0/ARCHITECTURE.md) (`CurlNoise`, `DepthCollision`, `ForceFields`, Half-Res, Particle Lights, Vector Fields) atop the `M20`/`M29E` `128K` Radix Sort & Clustered dense GPU VFX fixtures.
  - *Tier C (Hardware-Profile Fallback):* Classical RHI indexed/shadow-cascade fallback paths retained cleanly inside NRI for lower-tier GPUs lacking Mesh Shaders or RT, emitting clear diagnostics.

---

## 3. Technology and Constraints

1. **Hardware Calibration:** Every published measurement must record GPU model, driver version, VRAM capacity, CPU model, OS build, resolution, RHI backend (D3D12 or Vulkan 1.3), and compilation profile (`Debug` vs `Release`).
2. **Deterministic CI/CD Integration:** Performance regression suites must run in headless test environments with fixed execution boundaries to prevent flaky CI results.
3. **No Phantom Optimizations:** Micro-optimizations that degrade readability without measurable frame-time reduction ($\ge 0.2\text{ ms}$) are rejected.
