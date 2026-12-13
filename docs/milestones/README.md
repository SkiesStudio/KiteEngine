# KiteEngine Milestones Directory

This directory organizes the milestone plans and technical architecture specifications from **M24 through M53** (`M24`–`M26`, `M28`–`M29E`, `M30`–`M36`, `M36B`, `M37`, `M37B`, `M38`–`M53`). Earlier completed milestones (`M01`–`M23`, `M27`) and historical reviews are archived in Git history. Milestones `M01`–`M49` and `M51` (`Waves 0–9`, Part I + Part II) have published completion reports (see [`ROADMAP.md`](../../ROADMAP.md), [`M49_CLOSURE_REPORT.md`](../reviews/M49_CLOSURE_REPORT.md), and [`M51_CLOSURE_REPORT.md`](../reviews/M51_CLOSURE_REPORT.md)); `M50` is in progress with [measured release blockers](../reviews/M50_OPEN_WORLD_SCORECARD.md). M52 is proposed for material quality, performance recovery and authoring. M53 is proposed for material expression, domains and shading fidelity.

Each milestone directory owns two canonical planning documents:

- **`ARCHITECTURE.md`**: Subsystem architectures, Mermaid data-flow diagrams, data contracts, and technology limits.
- **`PLAN.md`**: Granular work breakdown, status checkboxes, child Phases, and verification gates.

Root [`ROADMAP.md`](../../ROADMAP.md) is the master index and single source of truth for milestone execution order.

## Tracked Milestone Specifications (`M24`–`M53`)

| Milestone | Phase | Plan | Architecture |
| --- | :---: | --- | --- |
| M24 RHI-Only Core Refactor, Visual Diagnostics, Profiling & Unified Debug Draw | 53 | [Plan](MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/PLAN.md) | [Architecture](MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/ARCHITECTURE.md) |
| M25 Component Property Reflection, Editor/UI Split & Data-Oriented `PluginServices` | 54 | [Plan](MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/PLAN.md) | [Architecture](MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/ARCHITECTURE.md) |
| M26 Production Nanite Virtual Geometry | 55 | [Plan](MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/PLAN.md) | [Architecture](MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/ARCHITECTURE.md) |
| M28 Advanced Scene Rendering (Probes, Decals & Route Unification) | 57 | [Plan](MILESTONE_28_SCENE_RENDERING/PLAN.md) | [Architecture](MILESTONE_28_SCENE_RENDERING/ARCHITECTURE.md) |
| M29 Cluster-DAG Virtual Shadow Maps & Compute Skeletal Nanite | 58 | [Plan](MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) | [Architecture](MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) |
| M29B Render Architecture Hardening, Concurrency & Transient VRAM *(Post-M29 / Pre-M30, Parallel to M29C–M29E)* | 58B | [Plan](MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/PLAN.md) | [Architecture](MILESTONE_29B_RENDER_HARDENING_AND_CONCURRENCY/ARCHITECTURE.md) |
| M29C Animation Performance, Compression & Modularity *(Post-M29, Parallel to M29B, M29D–M29E)* | 58C | [Plan](MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/PLAN.md) | [Architecture](MILESTONE_29C_ANIMATION_PERFORMANCE_AND_COMPRESSION/ARCHITECTURE.md) |
| M29D Physics Performance, Concurrency & Open-World Scale Hardening *(Post-M27/M32, Parallel to M29B, M29C, M29E)* | 58D | [Plan](MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/PLAN.md) | [Architecture](MILESTONE_29D_PHYSICS_PERFORMANCE_AND_SCALE/ARCHITECTURE.md) |
| M29E VFX Performance, Concurrency & GPU Compute Hardening *(Post-M20/M32, Parallel to M29B–M29D)* | 58E | [Plan](MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/PLAN.md) | [Architecture](MILESTONE_29E_VFX_PERFORMANCE_AND_HARDENING/ARCHITECTURE.md) |
| M30 Performance Profiling, Parity & Master Rollout | 59 | [Plan](MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) | [Architecture](MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) |
| M31 Navigation System & `Plugins/AI` Foundation *(Post-M30 Rollout)* | 60 | [Plan](MILESTONE_31_NAVIGATION/PLAN.md) | [Architecture](MILESTONE_31_NAVIGATION/ARCHITECTURE.md) |
| M32 Unified Deterministic Wind & `Plugins/Weather` Foundation *(Post-M30 Rollout)* | 61 | [Plan](MILESTONE_32_WIND_ENVIRONMENT/PLAN.md) | [Architecture](MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) |
| M33 Production World Authoring: SDK-Native Terrain & Spline Ecosystem *(Post-M31/M32 — Zero Hard M26–M30 Deps)* | 62 | [Plan](MILESTONE_33_TERRAIN_AND_SPLINE/PLAN.md) | [Architecture](MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md) |
| M34 Advanced Open-World Authoring: Non-Destructive Terrain Layers, Road/River Networks & World Streaming *(Post-M33)* | 63 | [Plan](MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/PLAN.md) | [Architecture](MILESTONE_34_ADVANCED_WORLD_AND_STREAMING/ARCHITECTURE.md) |
| M35 Production Foliage & Vegetation Ecosystem (`Plugins/Foliage`, Hierarchical Wind, Grass Interaction & Impostors) *(Post-M33)* | 64 | [Plan](MILESTONE_35_FOLIAGE_AND_VEGETATION/PLAN.md) | [Architecture](MILESTONE_35_FOLIAGE_AND_VEGETATION/ARCHITECTURE.md) |
| M36 Material System 2.0 (`MaterialInstance`, `MaterialFunction`, 70+ Nodes, `Cutout` VisBuffer & Mip Texture Streaming) *(Post-M26/M28/M33 Wave 0)* | 65 | [Plan](MILESTONE_36_MATERIAL_SYSTEM_2_0/PLAN.md) | [Architecture](MILESTONE_36_MATERIAL_SYSTEM_2_0/ARCHITECTURE.md) |
| M36B Pre-M37 Render Hardening, VSM/Vulkan Optimization, Reversed-Z & RDG Blackboard *(Post-M30/M36 — Strictly Pre-M37)* | 65B | [Plan](MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/PLAN.md) | [Architecture](MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/ARCHITECTURE.md) |
| M37 Open-World Lighting, Atmosphere & Color Pipeline 2.0 *(Post-M28/M29/M30/M32/M36B)* | 66 | [Plan](MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/PLAN.md) | [Architecture](MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md) |
| M37B Post-M37 Render Polish, Shading-Tile Binning, Live `RenderWorker` & Core Hygiene *(Post-M37)* | 66B | [Plan](MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/PLAN.md) | [Architecture](MILESTONE_37B_RENDER_POLISH_AND_CONCURRENCY/ARCHITECTURE.md) |
| M38 Character Animation & Deformation 2.0 *(Era 6 — Post-M29/M29C/M30/M32/M36B/M37B/M40/M43/M44)* | 67 | [Plan](MILESTONE_38_ANIMATION_SYSTEM_2_0/PLAN.md) | [Architecture](MILESTONE_38_ANIMATION_SYSTEM_2_0/ARCHITECTURE.md) |
| M39 Visual FX 2.0 (Full GPU Parity, Depth Collision, Half-Res, Particle Lights & Beams) *(Era 6 — Post-M28/M29B/M29E/M30/M32/M36B/M37/M37B/M40/M43/M44)* | 68 | [Plan](MILESTONE_39_VFX_SYSTEM_2_0/PLAN.md) | [Architecture](MILESTONE_39_VFX_SYSTEM_2_0/ARCHITECTURE.md) |
| M40 Editor UI Architecture Extraction, `nanosvg` Icon Pipeline & High-Depth Visual Overhaul *(Post-M24/M25 — Zero Hard M26–M39 Deps)* | 69 | [Plan](MILESTONE_40_EDITOR_UI_ARCHITECTURE_AND_REDESIGN/PLAN.md) | [Architecture](MILESTONE_40_EDITOR_UI_ARCHITECTURE_AND_REDESIGN/ARCHITECTURE.md) |
| M41 Plugin Editor UI Platform, Activity Rail, Exclusive Viewport Modes & Authoring Tool Drawers *(Post-M40 & M33–M35 — Zero Hard M29–M30/M36–M39 Deps)* | 70 | [Plan](MILESTONE_41_PLUGIN_EDITOR_UI_AND_TOOL_MODES/PLAN.md) | [Architecture](MILESTONE_41_PLUGIN_EDITOR_UI_AND_TOOL_MODES/ARCHITECTURE.md) |
| M42 Spline System 2.0 (Math Correctness, Interactive Viewport Authoring, Chunked Extrusion/Scatter & Runtime Parity) *(Post-M33–M35 & M41 — Zero Hard M29–M30/M36–M39 Deps)* | 71 | [Plan](MILESTONE_42_SPLINE_SYSTEM_2_0/PLAN.md) | [Architecture](MILESTONE_42_SPLINE_SYSTEM_2_0/ARCHITECTURE.md) |
| M43 Terrain 2.0, Infinite Multi-Tile World Partition & Spline Integration *(Post-M29D/M33–M35/M41–M42 — Zero Render-Branch Conflict)* | 72 | [Plan](MILESTONE_43_TERRAIN_2_0_AND_INFINITE_WORLD/PLAN.md) | [Architecture](MILESTONE_43_TERRAIN_2_0_AND_INFINITE_WORLD/ARCHITECTURE.md) |
| M44 Nanite 2.0: Live `VPAG` Streaming, Camera-Relative LWC, Nanite Landscape, Foliage & GPU Tessellation *(Strictly Post-`M36..M37B` + `M43`)* | 73 | [Plan](MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/PLAN.md) | [Architecture](MILESTONE_44_NANITE_2_0_STREAMING_FOLIAGE_TESSELLATION/ARCHITECTURE.md) |
| M45 Foliage 2.0: Persistence, Authoring Brushes, Procedural Grass Rings, GPU Instancing & Octahedral Impostors *(Stage 1 Parallel-Safe Post-`M42`/`M43`; Stage 2 Post-`M36..M37B` w/ `M44`)* | 74 | [Plan](MILESTONE_45_FOLIAGE_2_0/PLAN.md) | [Architecture](MILESTONE_45_FOLIAGE_2_0/ARCHITECTURE.md) |
| M46 Sunlight & SkyAtmosphere 2.0: Physical Photometrics, D3D12 Parity Fixes, Sun-Sky Coupling, Open-World Aerial Perspective & Authoring UX *(Post-`M37`/`M37B`/`M40`/`M43`–`M45`)* | 75 | [Plan](MILESTONE_46_SUNLIGHT_AND_SKY_ATMOSPHERE_2_0/PLAN.md) | [Architecture](MILESTONE_46_SUNLIGHT_AND_SKY_ATMOSPHERE_2_0/ARCHITECTURE.md) |
| M47 Hardware Ray Tracing 2.0: NRI `RayQuery` RHI, `"RTPR"` BLAS/LWC TLAS, RT Shadows/Reflections/`RT-DDGI` & SVGF *(Reopens deferred M16 `RT-01`..`RT-09` post-`M46`)* | 76 | [Plan](MILESTONE_47_HARDWARE_RAY_TRACING/PLAN.md) | [Architecture](MILESTONE_47_HARDWARE_RAY_TRACING/ARCHITECTURE.md) |
| M48 Physical Water System & `Plugins/Water`: Hydrodynamics, Shallow-Water Ripples, Optical Shading & Underwater *(Completed & Verified — [Scorecard](../reviews/M48_PHYSICAL_WATER_SCORECARD.md) · [Closure](../reviews/M48_CLOSURE_REPORT.md))* | 77 | [Plan](MILESTONE_48_PHYSICAL_WATER_SYSTEM/PLAN.md) | [Architecture](MILESTONE_48_PHYSICAL_WATER_SYSTEM/ARCHITECTURE.md) |
| M49 GPU Heightfield Terrain, Staging Ring & Real-Time Deformation *(Completed & Verified — [Scorecard](../reviews/M49_GPU_TERRAIN_SCORECARD.md) · [Closure](../reviews/M49_CLOSURE_REPORT.md))* | 78 | [Plan](MILESTONE_49_GPU_TERRAIN_CLIPMAP_AND_DEFORM/PLAN.md) | [Architecture](MILESTONE_49_GPU_TERRAIN_CLIPMAP_AND_DEFORM/ARCHITECTURE.md) |
| M50 Open-World 5-Tier Culling, Live World Partition Streaming & Static Mesh HLOD *(In progress — Post-`M22`/`M29`/`M43`/`M44`/`M45`/`M49`)* | 79 | [Plan](MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/PLAN.md) | [Architecture](MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/ARCHITECTURE.md) |
| M51 Material System 3.0 · Waves 0–9 delivered · [Scorecard](../reviews/M51_MATERIAL_SYSTEM_SCORECARD.md) · [Closure](../reviews/M51_CLOSURE_REPORT.md) · [Gap review](../reviews/M51_MATERIAL_GAP_REVIEW.md) | 80 | [Plan](MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/PLAN.md) | [Architecture](MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/ARCHITECTURE.md) |
| M52 Material quality, performance and authoring · [Closure report](../reviews/M52_CLOSURE_REPORT.md) ([matrix](../reviews/M52_COMPATIBILITY_MATRIX.md), Wave 2 visual review on hold) · 24/24 implementation checkpoints · promotion on hold | 81 | [Plan](MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/PLAN.md) | [Architecture](MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/ARCHITECTURE.md) |
| M53 Material expression, domains and shading fidelity · Proposed · 0/30 commits | 82 | [Plan](MILESTONE_53_MATERIAL_EXPRESSION_DOMAINS_AND_SHADING/PLAN.md) | [Architecture](MILESTONE_53_MATERIAL_EXPRESSION_DOMAINS_AND_SHADING/ARCHITECTURE.md) |

## Previous Numbering Traceability

| Previous milestone or requirement family | Current owner |
| --- | --- |
| Former M25 Visual Diagnostics (`C25-00A..E`, `C25-01..07`, Phase 54) & `M25-01..03` | **M24 RHI-Only Core Refactor & Visual Diagnostics** (`C24-00A..E`, `C24-01..07`, Phases `53.0`–`53.5`) |
| Former M26 Component Reflection, Editor/UI Split & Batch `PluginServices` (`C26-01..09`, Phase 55) | **M25 Component Property Reflection, Editor/UI Split & Data-Oriented `PluginServices`** (`C25-01..09`, Phases `54.0`–`54.3`) |
| Former M28 Production Nanite Virtual Geometry (`C28-01..18`, Phase 57) | **M26 Production Nanite Virtual Geometry** (`C26-01..18`, Phases `55.0`–`55.5`; `M27 Physics` remains completed at `09bf7f75`, Phase 56) |
| Former M24 Advanced Scene Rendering (`M24-01..03`, `C24-01..09`, Phase 53) | **M28 Advanced Scene Rendering** (`M28-01..03`, `C28-01..09`, Phases `57.0`–`57.3`) — runs cleanly atop `M26` Nanite's two-stage `VisMaterialEvaluate` + `VisDeferredLighting` |
| Former M20 / M26 Performance Rollout (`C20-01..06`, `C26-01..06`, Phase 55) | **M30 Performance and Rollout** (`C30-01..12`, Phases `59.0`–`59.3`; preserving `C30-01..06` themes) |
| Former M28 Waves 5–6 (`C28-14..17` — Virtual Shadow Maps & Compute Skeletal Nanite) | **M29 Cluster-DAG Virtual Shadow Maps & Compute Skeletal Nanite** (`C29-01..14`, Phase 58) |
| Former M25 `M25-05..08` (Navigation System, later M30) & `M25-04` (`WindField`, later M31) | **M31 Navigation System** (`C31-01..10`, Phase 60) & **M32 Unified Wind & Environment** (`C32-01..06`, Phase 61) |
