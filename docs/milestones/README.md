# AxleEngine Milestones Directory

This directory organizes all milestone-level plans and technical architecture documents across the entire engine lifecycle:

Every milestone (01 through 25) owns two canonical planning documents:

- **`ARCHITECTURE.md`**: Subsystem architectures, Mermaid data-flow diagrams, data contracts, and technology limits.
- **`PLAN.md`**: Granular work breakdown, status checkboxes, child Phases, and review criteria.

The root [ROADMAP.md](../../ROADMAP.md) is the master index and single source of authority for milestone execution order.

## Milestones after M16

| Milestone | Plan | Architecture |
| --- | --- | --- |
| M17 Core Systems Overhaul (Scripting, Canvas2D, Actor & Camera) | [Plan](MILESTONE_17_CORE_SYSTEMS/PLAN.md) | [Architecture](MILESTONE_17_CORE_SYSTEMS/ARCHITECTURE.md) |
| M18 Animation | [Plan](MILESTONE_18_ANIMATION/PLAN.md) | [Architecture](MILESTONE_18_ANIMATION/ARCHITECTURE.md) |
| M19 VFX | [Plan](MILESTONE_19_VFX/PLAN.md) | [Architecture](MILESTONE_19_VFX/ARCHITECTURE.md) |
| M20 Canvas2D | [Plan](MILESTONE_20_CANVAS2D/PLAN.md) | [Architecture](MILESTONE_20_CANVAS2D/ARCHITECTURE.md) |
| M21 Cooker and Linter | [Plan](MILESTONE_21_COOKER/PLAN.md) | [Architecture](MILESTONE_21_COOKER/ARCHITECTURE.md) |
| M22 Geometry and Visibility | [Plan](MILESTONE_22_GEOMETRY_VISIBILITY/PLAN.md) | [Architecture](MILESTONE_22_GEOMETRY_VISIBILITY/ARCHITECTURE.md) |
| M23 Simulation Scale | [Plan](MILESTONE_23_SIMULATION_SCALE/PLAN.md) | [Architecture](MILESTONE_23_SIMULATION_SCALE/ARCHITECTURE.md) |
| M24 Material Graph and Scene Tools | [Plan](MILESTONE_24_MATERIAL_GRAPH_TOOLING/PLAN.md) | [Architecture](MILESTONE_24_MATERIAL_GRAPH_TOOLING/ARCHITECTURE.md) |
| M25 Performance and Rollout | [Plan](MILESTONE_25_PERFORMANCE_ROLLOUT/PLAN.md) | [Architecture](MILESTONE_25_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) |

## Previous numbering

| Previous milestone or requirement family | Current owner |
| --- | --- |
| Former M17–M24 (Animation through Performance, Phases 46–53) before inserting M17 Core Systems | Shifted +1 to M18–M25 (Phases 47–54); legacy branch/worktree/commit labels (`feat/m17-cpu`, `AxleEngine-m17`, `M17 Batch 1..5`) retain original identifiers |
| Former M17 Geometry, `M17-*` batches and `C17-*` leaves | M22 Geometry, `M22-*` batches and `C22-*` leaves with the same suffixes |
| Former M18 Simulation Scale, `C15-01..09` in Phase 47 | M23 Simulation Scale, `C23-01..09` in Phase 52 |
| Former M19 Phase 48.1 Animation (and prior M17) | M18 Animation (`M18-01..08`) |
| Former M19 Phase 48.2 VFX (and prior M18) | M19 VFX (`M19-01..11`) |
| Former M19 Phase 48.3 Material Graph and scene tools | [M16 Material Graph Studio](MILESTONE_16_RAY_TRACING/PLAN.md#material-graph-studio) owns Studio and advanced raster surfaces (former `M23-01..02` and `M15-U12`). M24 owns scene integration (`M24-03..06`). |
| Former M19 Phase 48.4 Cooker and linter (and prior M20) | M21 Cooker and Linter (`M21-01..07`) |
| Former M20 Performance Rollout, `C20-01..06` (and prior M24) | M25 Performance and Rollout, `C25-01..06` |

Historical reviews, commits and exchange messages retain their original identifiers. M20 Canvas2D builds on the authored in-game UI from historical M08 Phase 34.
