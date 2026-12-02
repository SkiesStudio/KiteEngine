# KiteEngine Milestones Directory

This directory organizes all milestone-level plans and technical architecture documents across the entire engine lifecycle:

Every milestone (01 through 32) owns two canonical planning documents:

- **`ARCHITECTURE.md`**: Subsystem architectures, Mermaid data-flow diagrams, data contracts, and technology limits.
- **`PLAN.md`**: Granular work breakdown, status checkboxes, child Phases, and review criteria.

The root [ROADMAP.md](../../ROADMAP.md) is the master index and single source of authority for milestone execution order.

## Milestones after M16

| Milestone | Phase | Plan | Architecture |
| --- | :---: | --- | --- |
| M17 Core Systems Overhaul (Scripting, Canvas2D, Actor & Camera) | 46 | [Plan](MILESTONE_17_CORE_SYSTEMS/PLAN.md) | [Architecture](MILESTONE_17_CORE_SYSTEMS/ARCHITECTURE.md) |
| M18 Canvas2D & In-Game UI Authoring | 47 | [Plan](MILESTONE_18_CANVAS2D/PLAN.md) | [Architecture](MILESTONE_18_CANVAS2D/ARCHITECTURE.md) |
| M19 Skeletal Animation Studio & Runtime | 48 | [Plan](MILESTONE_19_ANIMATION/PLAN.md) | [Architecture](MILESTONE_19_ANIMATION/ARCHITECTURE.md) |
| M20 Visual FX Studio & GPU Particles | 49 | [Plan](MILESTONE_20_VFX/PLAN.md) | [Architecture](MILESTONE_20_VFX/ARCHITECTURE.md) |
| M21 Prefab Variants, Asset Cooker, Linter & Packaged Runtime | 50 | [Plan](MILESTONE_21_COOKER/PLAN.md) | [Architecture](MILESTONE_21_COOKER/ARCHITECTURE.md) |
| M22 Simulation Scale & Logic LOD | 51 | [Plan](MILESTONE_22_SIMULATION_SCALE/PLAN.md) | [Architecture](MILESTONE_22_SIMULATION_SCALE/ARCHITECTURE.md) |
| M23 Scalable Geometry & Virtual Geometry | 52 | [Plan](MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md) | [Architecture](MILESTONE_23_GEOMETRY_VISIBILITY/ARCHITECTURE.md) |
| M24 Advanced Scene Rendering (Probes, Decals & Route Unification) | 53 | [Plan](MILESTONE_24_SCENE_RENDERING/PLAN.md) | [Architecture](MILESTONE_24_SCENE_RENDERING/ARCHITECTURE.md) |
| M25 RHI-Only Core Refactor, Visual Diagnostics, Profiling & Unified Debug Draw | 54 | [Plan](MILESTONE_25_VISUAL_DIAGNOSTICS/PLAN.md) | [Architecture](MILESTONE_25_VISUAL_DIAGNOSTICS/ARCHITECTURE.md) |
| M26 Component Property Reflection, Editor/UI Split & Data-Oriented `PluginServices` | 55 | [Plan](MILESTONE_26_REFLECTION_EDITOR_PLUGIN_REFACTOR/PLAN.md) | [Architecture](MILESTONE_26_REFLECTION_EDITOR_PLUGIN_REFACTOR/ARCHITECTURE.md) |
| M27 Physics Architecture, Production Hardening & Full 3D Simulation | 56 | [Plan](MILESTONE_27_PHYSICS/PLAN.md) | [Architecture](MILESTONE_27_PHYSICS/ARCHITECTURE.md) |
| M28 Production Nanite Virtual Geometry | 57 | [Plan](MILESTONE_28_NANITE_VIRTUAL_GEOMETRY/PLAN.md) | [Architecture](MILESTONE_28_NANITE_VIRTUAL_GEOMETRY/ARCHITECTURE.md) |
| M29 Cluster-DAG Virtual Shadow Maps & Compute Skeletal Nanite | 58 | [Plan](MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) | [Architecture](MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) |
| M30 Performance Profiling, Parity & Master Rollout | 59 | [Plan](MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) | [Architecture](MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) |
| M31 Navigation System & `Plugins/AI` Foundation *(Post-M30 Rollout)* | 60 | [Plan](MILESTONE_31_NAVIGATION/PLAN.md) | [Architecture](MILESTONE_31_NAVIGATION/ARCHITECTURE.md) |
| M32 Unified Deterministic Wind & `Plugins/Weather` Foundation *(Post-M30 Rollout)* | 61 | [Plan](MILESTONE_32_WIND_ENVIRONMENT/PLAN.md) | [Architecture](MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) |

## Previous numbering

| Previous milestone or requirement family | Current owner |
| --- | --- |
| Former M20 Canvas2D (`M20-01..07`, Phase 49) | **M18 Canvas2D** (`M18-01..07`, Phase 47) — clean-slate `.kiteasset` (`AssetKind::Canvas`) refactor & Visual Studio immediately after completed M17 (zero dependency on deferred M16 RT, Animation, or VFX) |
| Former M18 Animation (`M18-01..08`, Phase 47; originally M17 / M19 Phase 48.1) | **M19 Animation** (`M19-01..08`, Phase 48); legacy branch/worktree/commit labels (`feat/m17-cpu`, `KiteEngine-m17`, `M17 Batch 1..5`) retain original identifiers |
| Former M19 VFX (`M19-01..11`, Phase 48; originally M18 / M19 Phase 48.2) | **M20 VFX** (`M20-01..11`, Phase 49) |
| Former M24-05 Prefab Variants | **M21 Phase 50.0 (`M21-00` / `M21-A0`)** — unified with Editor Scene Undo/Redo and M21 dependency traversal/linting |
| Former M21 Cooker & Linter (originally M20 / M19 Phase 48.4) | **M21 Prefab Variants, Cooker & Linter** (`M21-00..07`, Phase 50) |
| Former M23 Simulation Scale (`C23-01..09`, Phase 52; originally M18 / `C15-01..09`) | **M22 Simulation Scale** (`C22-01..09`, Phase 51) — pure CPU track moved ahead of M23 dense GPU benchmarks |
| Former M22 Geometry & Visibility (`M22-*`, `C22-01..18`, Phase 51; originally M17 / `C17-*`) | **M23 Geometry & Visibility** (`M23-*`, `C23-01..18`, Phase 52) |
| Former M24 Material Graph & Scene Tooling (`M24-01..06`, Phase 53; originally M19 Phase 48.3) | [M16 Material Graph Studio](MILESTONE_16_RAY_TRACING/PLAN.md#material-graph-studio) owns Studio and advanced raster surfaces (former `M24-01..02` / `M15-U12`); `M21-00` owns Prefab Variants (former `M24-05`); **M24 Advanced Scene Rendering** (`MILESTONE_24_SCENE_RENDERING`, `M24-01..03`) owns Reflection Probes, Decal Volumes and final M23 route unification (former `M24-03, 04, 06`). |
| Former M20 / M26 Performance Rollout (`C20-01..06`, `C26-01..06`, Phase 55) | **M30 Performance and Rollout** (`C30-01..06`, Phase 59) — shifted after M25–M29; **M26** now owns Component Property Reflection, Editor/UI Decomposition & Data-Oriented `PluginServices` (`C26-01..09`, Phase 55) |
| Former M28 Waves 5–6 (`C28-14..17` — Virtual Shadow Maps & Compute Skeletal Nanite) | **M29 Cluster-DAG Virtual Shadow Maps & Compute Skeletal Nanite** (`C29-01..14`, Phase 58) — separated from M28 Nanite Virtual Geometry so static/programmable virtual geometry stabilizes ahead of shadow virtualization and M24 Probes/Decals |
| Former M25 `M25-05..08` (Navigation System, later M30) & `M25-04` (`WindField`, later M31) | **M31 Navigation System** (`C31-01..10`, Phase 60) & **M32 Unified Wind & Environment** (`C32-01..06`, Phase 61) — separated from **M25 RHI-Only Core Refactor & Visual Diagnostics** (`C25-00A..E`, `C25-01..07`, Phases `54.0`–`54.3`) so core RHI/DLL/Shader/Subsystem hardening and profiling execute before M26/M28/M30 while Navigation & Wind execute post-M30 alongside `Plugins/AI` and `Plugins/Weather` |

Historical reviews, commits and exchange messages retain their original identifiers. M18 Canvas2D builds on M17's clean GPU Canvas2D cutover and historical M08 Phase 34.
