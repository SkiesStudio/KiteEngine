# KiteEngine Milestones Directory

This directory organizes the active upcoming milestone plans and technical architecture specifications (`M24`–`M26`, `M28`–`M32`). Completed milestones (`M01`–`M23`, `M27`) and historical reviews are archived in Git history.

Each active milestone owns two canonical planning documents:

- **`ARCHITECTURE.md`**: Subsystem architectures, Mermaid data-flow diagrams, data contracts, and technology limits.
- **`PLAN.md`**: Granular work breakdown, status checkboxes, child Phases, and verification gates.

Root [`ROADMAP.md`](../../ROADMAP.md) is the master index and single source of truth for milestone execution order.

## Active Milestones (`M24`–`M32`)

| Milestone | Phase | Plan | Architecture |
| --- | :---: | --- | --- |
| M24 Advanced Scene Rendering (Probes, Decals & Route Unification) | 53 | [Plan](MILESTONE_24_SCENE_RENDERING/PLAN.md) | [Architecture](MILESTONE_24_SCENE_RENDERING/ARCHITECTURE.md) |
| M25 RHI-Only Core Refactor, Visual Diagnostics, Profiling & Unified Debug Draw | 54 | [Plan](MILESTONE_25_VISUAL_DIAGNOSTICS/PLAN.md) | [Architecture](MILESTONE_25_VISUAL_DIAGNOSTICS/ARCHITECTURE.md) |
| M26 Component Property Reflection, Editor/UI Split & Data-Oriented `PluginServices` | 55 | [Plan](MILESTONE_26_REFLECTION_EDITOR_PLUGIN_REFACTOR/PLAN.md) | [Architecture](MILESTONE_26_REFLECTION_EDITOR_PLUGIN_REFACTOR/ARCHITECTURE.md) |
| M28 Production Nanite Virtual Geometry | 57 | [Plan](MILESTONE_28_NANITE_VIRTUAL_GEOMETRY/PLAN.md) | [Architecture](MILESTONE_28_NANITE_VIRTUAL_GEOMETRY/ARCHITECTURE.md) |
| M29 Cluster-DAG Virtual Shadow Maps & Compute Skeletal Nanite | 58 | [Plan](MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) | [Architecture](MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) |
| M30 Performance Profiling, Parity & Master Rollout | 59 | [Plan](MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) | [Architecture](MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) |
| M31 Navigation System & `Plugins/AI` Foundation *(Post-M30 Rollout)* | 60 | [Plan](MILESTONE_31_NAVIGATION/PLAN.md) | [Architecture](MILESTONE_31_NAVIGATION/ARCHITECTURE.md) |
| M32 Unified Deterministic Wind & `Plugins/Weather` Foundation *(Post-M30 Rollout)* | 61 | [Plan](MILESTONE_32_WIND_ENVIRONMENT/PLAN.md) | [Architecture](MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) |

## Previous Numbering Traceability

| Previous milestone or requirement family | Current owner |
| --- | --- |
| Former M20 / M26 Performance Rollout (`C20-01..06`, `C26-01..06`, Phase 55) | **M30 Performance and Rollout** (`C30-01..06`, Phase 59) — shifted after M25–M29; **M26** now owns Component Property Reflection, Editor/UI Decomposition & Data-Oriented `PluginServices` (`C26-01..09`, Phase 55) |
| Former M28 Waves 5–6 (`C28-14..17` — Virtual Shadow Maps & Compute Skeletal Nanite) | **M29 Cluster-DAG Virtual Shadow Maps & Compute Skeletal Nanite** (`C29-01..14`, Phase 58) |
| Former M25 `M25-05..08` (Navigation System, later M30) & `M25-04` (`WindField`, later M31) | **M31 Navigation System** (`C31-01..10`, Phase 60) & **M32 Unified Wind & Environment** (`C32-01..06`, Phase 61) — separated from **M25 RHI-Only Core Refactor & Visual Diagnostics** (`C25-00A..E`, `C25-01..07`, Phases `54.0`–`54.3`) |
