# Milestone 26 — Performance Profiling, Parity & Master Rollout Plan

**Status:** Proposed; individual packages released per explicit user instruction.
**Baseline:** Post-OPT-10 stabilized engine code and Phase 42–53 deliverables.
**Supporting Architectural Document:** [`ARCHITECTURE.md`](ARCHITECTURE.md).

---

## 1. Executive Summary

Milestone 26 consolidates measured performance benchmarks, multi-backend visual parity, device recovery stress testing, and official release cutover across KiteEngine (formerly OPT-20). It serves as the authoritative quality gate determining when advanced experimental pipelines—including [M13 Phase 43.3 Asynchronous Render Thread](../MILESTONE_13_RENDER_CONCURRENCY/PLAN.md), M16 Ray Tracing, M22 Simulation Scale, M23/M28 GPU-Driven Geometry & Nanite Virtual Geometry, M24 Advanced Scene Rendering, [M25 Visual Diagnostics](../MILESTONE_25_VISUAL_DIAGNOSTICS/PLAN.md), M27 Physics, and [M29 Virtual Shadow Maps & Compute Skeletal Nanite](../MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md)—are promoted to engine-wide defaults (while post-rollout `M30` Navigation and `M31` Wind follow alongside `Plugins/AI` and `Plugins/Weather`). Reuse the [M15–M16 material & RT fixtures](../MILESTONE_16_RAY_TRACING/PLAN.md), [M19 128-actor skeletal & M20 dense GPU VFX fixtures](../MILESTONE_20_VFX/PLAN.md), [M21 gameplay, prefab-variant & packaging fixture](../MILESTONE_21_COOKER/PLAN.md), accepted M22/M23/M27/M28/M29 CPU and GPU scale evidence, and [M24 scene rendering route matrix](../MILESTONE_24_SCENE_RENDERING/PLAN.md). Measure BCn profile, archive compression and shader prewarm tuning against those accepted package products.

---

## 2. Completed Work Packages

*(None yet — Milestone 26 is an unreleased, proposed milestone).*

---

## 3. Checklist (Phase 55, formerly OPT-20)

- [ ] **Phase 55.1: Benchmark Matrix & Standardized Environments (C26-01)** — Define standardized benchmark suite built from canonical live fixtures (`M15_Showcase` / `MaterialReference.kitescene`, `M16` Material Graph Studio set, `M19` 128-actor skeletal fixture, `M20` dense GPU VFX fixture, `M21` packaged integrated gameplay + Prefab Variants fixture, `M23`/`M28` dense & `10M+`-triangle Nanite geometry/streaming fixtures, `M24` Decals/Probes, `M25` Visual Diagnostics, `M27` Physics, and `M29` VSM & Skeletal Nanite fixtures); deterministic spline camera paths with fixed time-step loops; resolution presets: 1080p, 1440p, 4K across Standard, High, and Ultra quality tiers.
- [ ] **Phase 55.2: Image Quality & Cross-Backend Parity (C26-02)** — Capture baseline golden images across D3D12, Vulkan, and OpenGL backends; implement automated image comparison tool computing PSNR, SSIM, and maximum channel error; verify fallback image parity on simulated lower-tier capability profiles.
- [ ] **Phase 55.3: Cross-Pass Performance Telemetry Aggregation (C26-03)** — Aggregate M15/M25's verified NRI GPU timestamp queries across all M15–M29 passes (Clustered Light Culling, GPU/BVH Culling, Nanite SW/HW VisBuffer, `VisMaterialEvaluate` & `VisDeferredLighting`, Virtual Shadow Maps, `VPAG` Streaming, Skeletal Skinning, GPU VFX, RT Shadows/Reflections, Decals, Shadow Depth, Lighting, Post-Processing) into a unified benchmark scorecard; collect CPU main-thread, worker-job, simulation-LOD, and frame-time percentile statistics (p50, p95, p99, max); record VRAM commit and transient heap aliasing efficiency metrics.
- [ ] **Phase 55.4: Reliability, Device Recovery & Boundary Stress (C26-04)** — Implement automated stress tests for window resizing, fullscreen toggling, and DPI switching; add simulated GPU device-loss recovery validation on D3D12 and Vulkan; run long-soak stability runs (1,000+ continuous frame loops) checking zero memory leaks and clean descriptor disposal.
- [ ] **Phase 55.5: Cutover, Async Render Thread Qualification & Cleanup (C26-05)** — Qualify [M13 Phase 43.3 Asynchronous / Parallel Render Thread](../MILESTONE_13_RENDER_CONCURRENCY/PLAN.md) alongside M22–M29 pipelines for default promotion against measured frame-time, stability and soak budgets; deprecate temporary fallback shims and obsolete prototype code paths; update public API documentation and Editor tooltips to reflect promoted defaults; strip debug profiling overhead from final Release builds.
- [ ] **Phase 55.6: Acceptance & Master Release Closure (C26-06)** — Execute complete multi-configuration test matrix (Debug + Release, D3D12 + Vulkan + OpenGL); verify architectural rule compliance (`check_architecture.py` passes 100%); compile final release delivery report and publish performance scorecard.

---

## 4. Review and Evidence Requirements

1. **Reproducibility:** Every performance metric must specify hardware environment, resolution, backend, and commit hash.
2. **Quality Verification:** Any performance gain that degrades image quality beyond defined tolerances (PSNR `< 40 dB`) fails acceptance.
3. **Traceability:** Delivery reports are archived in `docs/reviews/` under standard naming conventions.
