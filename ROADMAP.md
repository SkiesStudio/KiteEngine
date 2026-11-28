# AxleEngine Master Development Roadmap

This is the canonical master execution roadmap for AxleEngine.
The engine lifecycle spans **Milestones 01 through 26**. Each milestone manages its sequential phases or execution checkpoints.

Task checklists, checkpoints and verification criteria live in each milestone's `PLAN.md` under [docs/milestones](docs/milestones/README.md). Its companion `ARCHITECTURE.md` establishes subsystem ownership, data contracts and platform limits.

---

## 1. Master Milestones Directory

| Milestone | Milestone Name | Scope & Status | Technical Documents |
| :---: | :--- | :--- | :---: |
| **01** | **Core Foundations & Physics Integration** | **Completed:** Physics engine setup, UI telemetry overlay, scene transforms, vehicle mechanics (Phases 1–4). | [Plan](docs/milestones/MILESTONE_01_FOUNDATIONS/PLAN.md) · [Architecture](docs/milestones/MILESTONE_01_FOUNDATIONS/ARCHITECTURE.md) |
| **02** | **Simulation Lifecycle & Viewport Tooling** | **Completed:** Play/Pause/Stop simulation loop, 3D viewport navigation, transform gizmos, obstacle playground (Phases 5–7). | [Plan](docs/milestones/MILESTONE_02_SIMULATION_VIEWPORT/PLAN.md) · [Architecture](docs/milestones/MILESTONE_02_SIMULATION_VIEWPORT/ARCHITECTURE.md) |
| **03** | **Asset Pipeline, Serialization & Scripting** | **Completed:** Assimp asset ingest, JSON serialization, PBR materials, `.axle` assemblies, C++ scripting (Phases 8–13). | [Plan](docs/milestones/MILESTONE_03_ASSETS_SERIALIZATION_SCRIPTING/PLAN.md) · [Architecture](docs/milestones/MILESTONE_03_ASSETS_SERIALIZATION_SCRIPTING/ARCHITECTURE.md) |
| **04** | **Scene Graph, Hot-Reloading & Multithreading** | **Completed:** EnTT ECS hierarchy, hierarchy tree UI, reflection inspector, script hot-reload DLL, enkiTS jobs (Phases 14–19). | [Plan](docs/milestones/MILESTONE_04_SCENE_GRAPH_MULTITHREADING/PLAN.md) · [Architecture](docs/milestones/MILESTONE_04_SCENE_GRAPH_MULTITHREADING/ARCHITECTURE.md) |
| **05** | **Component Architecture & Standalone Runtime** | **Completed:** Component vehicle architecture, decoupled renderer, standalone `AxleRuntime.exe`, VFS cooker (Phases 20–23). | [Plan](docs/milestones/MILESTONE_05_COMPONENT_ARCHITECTURE_RUNTIME/PLAN.md) · [Architecture](docs/milestones/MILESTONE_05_COMPONENT_ARCHITECTURE_RUNTIME/ARCHITECTURE.md) |
| **06** | **High-Fidelity Rendering, PBR & Audio** | **Completed:** Material flyweight, soft shadows, HDR skybox IBL, miniaudio 3D spatial acoustics (Phases 24–28). | [Plan](docs/milestones/MILESTONE_06_RENDERING_PBR_AUDIO/PLAN.md) · [Architecture](docs/milestones/MILESTONE_06_RENDERING_PBR_AUDIO/ARCHITECTURE.md) |
| **07** | **Terrain, Spline Tracks & Skeletal Systems** | **Completed:** Spline track & terrain modular plugins, skeletal animation CPU evaluation (Phases 29–30). | [Plan](docs/milestones/MILESTONE_07_TERRAIN_SPLINES_ANIMATION/PLAN.md) · [Architecture](docs/milestones/MILESTONE_07_TERRAIN_SPLINES_ANIMATION/ARCHITECTURE.md) |
| **08** | **Visual Effects, Modern RHI & Cross-Platform** | **Completed:** CPU particle system, NVIDIA NRI modern RHI (D3D12/Vulkan), Forward+ viewport, Canvas2D UI (Phases 31–34). | [Plan](docs/milestones/MILESTONE_08_VFX_RHI_CROSSPLATFORM/PLAN.md) · [Architecture](docs/milestones/MILESTONE_08_VFX_RHI_CROSSPLATFORM/ARCHITECTURE.md) |
| **09** | **Production Hardening & Unified Asset Architecture** | **Completed:** Vulkan 1.3 backend parity, unified `.axleasset` format, raw media ingestion pipeline (Phases 35–37). | [Plan](docs/milestones/MILESTONE_09_PRODUCTION_HARDENING_VULKAN/PLAN.md) · [Architecture](docs/milestones/MILESTONE_09_PRODUCTION_HARDENING_VULKAN/ARCHITECTURE.md) |
| **10** | **Complete Visual Tooling Ecosystem Foundations** | **Completed:** Visual material studio, embedded 3D material preview, dynamic HLSL shader reflection (Phases 38–40). | [Plan](docs/milestones/MILESTONE_10_TOOLING_ECOSYSTEM/PLAN.md) · [Architecture](docs/milestones/MILESTONE_10_TOOLING_ECOSYSTEM/ARCHITECTURE.md) |
| **11** | **Modern RHI-Primary Rendering Foundation** | **Completed:** RHI-primary rendering architecture, GPU safety, device lifetime management (Phase 41). | [Plan](docs/milestones/MILESTONE_11_RHI_PRIMARY_FOUNDATION/PLAN.md) · [Architecture](docs/milestones/MILESTONE_11_RHI_PRIMARY_FOUNDATION/ARCHITECTURE.md) |
| **12** | **Architecture Foundation & Boundary Hardening** | **Completed:** Zero-allowance layer enforcement, enkiTS multithreading, Jolt physics decoupling, NRI device epochs, `RenderWorld` snapshot, Plugin SDK, VFS identity, pak cooker.<br>**Open Gates:** 3 final release acceptance gates (Phase 42.10). | [Plan](docs/milestones/MILESTONE_12_ARCHITECTURE_FOUNDATION/PLAN.md) · [Architecture](docs/milestones/MILESTONE_12_ARCHITECTURE_FOUNDATION/ARCHITECTURE.md) |
| **13** | **Render Concurrency & Shader Compilation Pipeline** | **Completed:** Decoupled Render Thread, transient VRAM memory aliasing, DXC Material Graph compiler & pipeline caching (Phases 43.1–43.2).<br>**Deferred:** Asynchronous parallel command recording rollout qualified in M25 (Phase 43.3). | [Plan](docs/milestones/MILESTONE_13_RENDER_CONCURRENCY/PLAN.md) · [Architecture](docs/milestones/MILESTONE_13_RENDER_CONCURRENCY/ARCHITECTURE.md) |
| **14** | **Render Architecture Refactor** | **Accepted:** U0-U9 final source, ownership contracts, RenderGraph/resource lifetime, service seams, backend/fallback policy, migration tooling and M15 handoff. M15 feature fidelity remains deferred. | [Plan](docs/milestones/MILESTONE_14_RENDER_ARCHITECTURE/PLAN.md) · [Architecture](docs/milestones/MILESTONE_14_RENDER_ARCHITECTURE/ARCHITECTURE.md) · [U9 review](docs/reviews/M14_U9_FINAL_ACCEPTANCE_REVIEW.md) |
| **15** | **Lighting & Material Fidelity** | **HOLD:** Raster lighting, reflections, fog, DDGI, post/temporal and the renderer refactor. U11-E closes the raster baseline (Phase 45). | [Plan](docs/milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md) · [Architecture](docs/milestones/MILESTONE_15_LIGHTING_MATERIALS/ARCHITECTURE.md) |
| **16** | **Material Graph Studio & Ray Tracing** | **MAT-A..E Accepted (`6b189a10`); Ray Tracing (`RT-01`..`RT-09`) Deferred:** Material Graph Studio and D3D12/Vulkan advanced raster material parity (`MAT-E`) are accepted and frozen; hardware Ray Tracing (`RT-01`..`RT-09`) is deferred per user prioritization and will resume on its own later release boundary. | [Plan](docs/milestones/MILESTONE_16_RAY_TRACING/PLAN.md) · [Architecture](docs/milestones/MILESTONE_16_RAY_TRACING/ARCHITECTURE.md) |
| **17** | **Core Systems Overhaul (Scripting, Canvas2D, Actor & Camera)** | **Completed & Merged on `main` (`2661fc38`; `M17-A1`–`E2` Delivered & Verified; `M17-E3` Independent Closure Tracked Separately):** Clean-slate foundation before M18–M25 (zero backward compat): Stage 1 (`M17-A`–`B`, `A1`–`B2`) purges `OnImGuiRender`, ImGui/script linkage (enforced in `architecture_rules.json`), `<Axle/Vehicle.hpp>` fixture remnants, `UICanvasImGuiRenderer` (all 3 Editor surfaces), and Canvas/Runtime hardcodes while delivering fixed GPU `CanvasRenderer`/`UIDocument`, `SceneRuntimeControl`, UB-free `ScriptStackComponent`, full field persistence, and isolated per-project `Scripts/` compilation (`M17-01`–`M17-06`); Stage 2 (`M17-C`–`E`, `C1`–`E2`) completes `EntityState` (Jolt `RemoveBody`/`AddBody`), 64-layer Jolt + sensor/`CharacterVirtual` events + owner-scoped `SceneEventBus` (ABI v5), DLL-bridged `InputActionMap` + `PawnControlInput`, `PrefabInstanceComponent`, 3-layer Camera + Multi-View/RT + `CameraDirector` host cutover, UE5 Editor UX (`Frustum`, `CameraPiP`, child-aware `Pilot`, `F`/`Alt+Orbit`/`MMB`), and integrated Debug/Release verification (`M17-07`–`M17-13`; Phase 46). | [Plan](docs/milestones/MILESTONE_17_CORE_SYSTEMS/PLAN.md) · [Architecture](docs/milestones/MILESTONE_17_CORE_SYSTEMS/ARCHITECTURE.md) · [Spec](docs/design/CAMERA_AND_ACTOR_ARCHITECTURE.md) |
| **18** | **Canvas2D & In-Game UI Authoring** | **Delivered & Verified (`M18-A1`..`M18-C2`; `bc8b33c5`..`cc6cb45e`; `M18-C3` Independent Closure Pending):** Clean-slate purge of legacy `.axleui` onto canonical `.axleasset` (`AssetKind::Canvas`), immutable `UIDocumentDef` (`uint64_t UINodeUID`) + isolated per-scene `UIInstance` (zero Edit/Play aliasing), unified `RectTransform` + `UICanvasMapping`, `UICanvasSession` visual Canvas Designer Studio (`WorkspaceTabKind::CanvasStudio`), shared `SceneUISystem` with deferred actions & keyboard nav, cross-platform UTF-8 `.ttf`/`.otf` fonts (`ThirdParty/stb`), batched completion-stamped ring `CanvasRenderer`, and packaged VFS Runtime HUD directly atop M17 (zero dependency on deferred M16 RT, Animation, or VFX; Phase 47). | [Plan](docs/milestones/MILESTONE_18_CANVAS2D/PLAN.md) · [Architecture](docs/milestones/MILESTONE_18_CANVAS2D/ARCHITECTURE.md) · [Delivery](docs/reviews/M18_C2_GEMINI_DELIVERY.md) |
| **19** | **Skeletal Animation Studio & Runtime** | **Completed & Self-Reviewed (`M19-A1.1`..`M19-C1.3`; `d8975879`..`e549789f` + Closure Review):** Canonical 5-kind `.axleasset` + 96B `.skelgeom` v3 (purging legacy extensions & hex fallbacks), pure-CPU 2-pass Pose Graph Bytecode VM (`CompiledPoseProgram`) + worker-thread `PoseEvalScratch` (`<= 1024` joints, zero-weight/`MaxLOD` pruning, Inertialization, Custom Float Curves), SM 6.0 `space6` native D3D12/Vulkan skinning (`SkinningRoutePolicy` Compute/Morph seam) & `RenderWorld` picking, two-gate `SceneAnimationSystem` (`PrePhysics` Active Ragdoll seam, sockets, M17-filtered Foot IK, root motion, fixed-tick `SceneEventBus` markers), and unified 4-mode `WorkspaceTabKind::Animation` (`AnimationStudioPanel`: `Rig \| Clip \| Controller \| Retarget`; Phase 48). Deferred M16 Hardware Ray Tracing (`RT-01`..`RT-09`) stays tracked until RT activation. | [Plan](docs/milestones/MILESTONE_19_ANIMATION/PLAN.md) · [Architecture](docs/milestones/MILESTONE_19_ANIMATION/ARCHITECTURE.md) · [Review](docs/reviews/M19_SELF_REVIEW_AND_CLOSURE.md) |
| **20** | **Visual FX Studio & GPU Particles** | **Completed & Self-Reviewed (`M20-A1.1`..`M20-D1.3`; `8103030f`..`a054ded5` + Closure Review):** Pure-CPU `Axle::VFX` split & `.axle_vfx` purge onto `.axleasset` v3, `VFXComponent` + `SceneVFXSystem` (M19 socket lerp & M17 `SceneEventBus`), unified VFX × M16 `MaterialGraph` (`Particle*` stage nodes), SM 6.0 `space7` vertex-pulling (`VFXTranslucentPass`, Billboards, Ribbons, 64B Mesh Particles), `M20-C1` `RenderGraph` pre-pass buffer barriers & shared indirect contract, bounded GPU Compute simulation & per-view GPU sorting (`128K` alpha / `512K` additive), hybrid `VFXProgramIR` Visual Effect Graph, and full-workspace `WorkspaceTabKind::VFX` (`VFXStudioPanel`; Phase 49). Deferred M16 Hardware Ray Tracing (`RT-01`..`RT-09`) stays tracked until RT activation. | [Plan](docs/milestones/MILESTONE_20_VFX/PLAN.md) · [Architecture](docs/milestones/MILESTONE_20_VFX/ARCHITECTURE.md) · [Review](docs/reviews/M20_SELF_REVIEW_AND_CLOSURE.md) · [Scorecard](docs/reviews/M20_D1_2_BENCHMARK_SCORECARD.md) |
| **21** | **Prefab Variants, Asset Cooker, Linter & Packaged Runtime** | **Completed & Self-Reviewed (`M21-A0.1`..`M21-C2.3`; `61fe6f94`..`e8357e00` + Closure Review; Independent Codex Acceptance Pending):** Unified Level 0/3 `SceneComponentCodec`, canonical `.axleasset` `AssetKind::Prefab` nested variants (`3-ID` + `.axlescene` deltas), `PrefabStudioPanel` & zero-disk `SceneTransactionHistory` Undo/Redo (`M21-A0.1`..`A0.5`), pure-CPU/DXC `Engine/Cooker` + `AxleCooker` headless linter (`EditorOnly` subtree pruning, `JSON v1` diagnostics, `SchemaVersion = 2` project migration; `A1`–`A2`), SHA-256 `DerivedCacheStore` + 64-bit `AXDC` (`80B`/`40B`, `.axlebin` `AXDC` v3 M23-ready; `B1`), `BC1`–`BC5`/`BC7` & `RGBA16F` `.axletex` via `ThirdParty/bc7enc_rdo` + `CookManifest` across all consumers (`B2`), content-hash DXC-free `.axleshader` bytecode+reflection prewarm across file/embedded/generated HLSL + Shipping DLL gate + external `nri::PipelineCache` (`B3`), 64-bit lock-free `AXPK` v2 (`LZ4_HC`) + strict package-only VFS + `Engine/Audio` VFS playback + atomic swap (`C1`), and integrated M18+M19+M20 packaged gameplay fixture (`M21-A0.1`..`M21-C2.3`; Phase 50). | [Plan](docs/milestones/MILESTONE_21_COOKER/PLAN.md) · [Architecture](docs/milestones/MILESTONE_21_COOKER/ARCHITECTURE.md) · [Review](docs/reviews/M21_SELF_REVIEW_AND_CLOSURE.md) |
| **22** | **Simulation Scale & Logic LOD** | **Proposed (5 Waves / 8 Batches / 18 Checkpoints `M22-A0.1`..`M22-E1.2`):** `C22-00` `O(N)` hot-path cleanup (`O(1)` UUID/`BodyID` maps, indexed scripts, unified fixed tick), latched gameplay significance tiers (pawns/interest points, not `CameraDirector`), tracked dirty transforms + incremental `ParallelECS` + sparse 3D grid, hot-reload-safe staggered scheduling, dormancy (`EntityState` composition + Jolt `IsBodyAlive`/activation fast paths), sparse presentation history, shared M19 Animation URO cache & ancestor-closed Bone LOD, and read-only Plugin SDK query service; readies CPU headroom ahead of M23 dense GPU benchmarks (Phases 51.0–51.4). | [Plan](docs/milestones/MILESTONE_22_SIMULATION_SCALE/PLAN.md) · [Architecture](docs/milestones/MILESTONE_22_SIMULATION_SCALE/ARCHITECTURE.md) |
| **23** | **Scalable Geometry & Virtual Geometry** | **Proposed:** Starts with Phase `52.0` (`M23-A0` / `C23-00`: extract `Engine/SceneRendering` from `Engine/Scene`, split `CameraDirector` simulation from `SceneViewDispatcher`, and clean legacy `Scene` render seams & eager GPU mesh resolution in codecs/prefabs/undo), followed by cooked autoLOD, GPU-driven geometry and Visibility Buffer (reusing `M20-C1` indirect foundation & `M21` derived cache), Task/Mesh Shaders and shared Clustered Forward+ (Phases 52.0–52.3). | [Plan](docs/milestones/MILESTONE_23_GEOMETRY_VISIBILITY/PLAN.md) · [Architecture](docs/milestones/MILESTONE_23_GEOMETRY_VISIBILITY/ARCHITECTURE.md) |
| **24** | **Advanced Scene Rendering** | **Proposed:** Reflection probe integration/octahedral evaluation, Decal volumes built once on M23's finalized Clustered Forward+ / Visibility Buffer + M16 RT routes, and unified Material Graph route acceptance (`M24-01`–`M24-03`; Phase 53). | [Plan](docs/milestones/MILESTONE_24_SCENE_RENDERING/PLAN.md) · [Architecture](docs/milestones/MILESTONE_24_SCENE_RENDERING/ARCHITECTURE.md) |
| **25** | **Visual Diagnostics, Wind & Navigation** | **Proposed:** Stage 1 (`M25-01`–`M25-04`): CPU/GPU scoped profiler, Editor Profiler & Debug Draw overlay, and `Engine/Scene` `WindField`; Stage 2 (`M25-05`–`M25-08`): `Engine/Navigation` (Recast/Detour), walkable geometry bake (`Scene`/`Physics`/`Terrain`), runtime pathfinding/crowd, and Editor NavMesh tooling (Phase 54). | [Plan](docs/milestones/MILESTONE_25_DIAGNOSTICS_WIND_NAVIGATION/PLAN.md) · [Architecture](docs/milestones/MILESTONE_25_DIAGNOSTICS_WIND_NAVIGATION/ARCHITECTURE.md) |
| **26** | **Performance Profiling, Parity & Master Rollout** | **Proposed:** Canonical M15–M24 benchmark suite, cross-pass telemetry aggregation, multi-backend image parity, device recovery, M13 Phase 43.3 Async Render Thread qualification, final production defaults and scorecard (Phases 55.1–55.6). | [Plan](docs/milestones/MILESTONE_26_PERFORMANCE_ROLLOUT/PLAN.md) · [Architecture](docs/milestones/MILESTONE_26_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) |

---

## 2. High-Level Lifecycle & Strategic Overview

```mermaid
flowchart LR
    subgraph Era1 ["Foundations (M01–M11)"]
        M01_11["M01..M11<br/>Phases 1–41<br/>Core, Physics, ECS, RHI, Tools"]
    end

    subgraph Era2 ["Stabilization (M12–M15)"]
        M12["M12: Architecture<br/>Zero Allowance"]
        M13["M13: Concurrency<br/>Render Thread & DXC"]
        M14["M14: Render Arch<br/>ViewContext & Passes"]
        M15["M15: Lighting<br/>Material Fidelity"]
    end

    subgraph Era3 ["Material Studio, Core Systems & Content Production (M16–M21)"]
        M16["M16: Material Studio (Done)<br/>& Ray Tracing (Deferred)"]
        M17["M17: Core Systems Overhaul (Done)<br/>Scripts, Canvas2D, Actor & Camera"]
        M18["M18: Canvas2D & UI Studio (Done — C3 Pending)<br/>Clean-Slate Refactor atop M17"]
        M19["M19: Animation Studio (Done)"]
        M20["M20: VFX & GPU Particles (Done)<br/>(M20-C1 Indirect)"]
        M21["M21: Prefab Variants,<br/>Scene Undo/Redo & Cooker (Done)"]
    end

    subgraph Era4 ["Scale, Final Scene Rendering & Release (M22–M26)"]
        M22["M22: Simulation Scale<br/>CPU Logic LOD & URO"]
        M23["M23: Geometry, Visibility<br/>& Clustered Forward+"]
        M24["M24: Advanced Scene Rendering<br/>Probes, Decals & Routes"]
        M25["M25: Visual Diagnostics,<br/>Wind & Navigation"]
        M26["M26: Performance, Async RT<br/>& Master Rollout"]
    end

    M01_11 --> M12 --> M13 --> M14 --> M15
    M15 --> M16
    M15 --> M17
    M17 --> M18
    M16 --> M19
    M17 --> M19
    M19 --> M20
    M17 --> M21
    M18 --> M21
    M19 --> M21
    M20 --> M21
    M17 --> M22
    M19 --> M22
    M17 --> M25
    M20 --> M23
    M21 --> M23
    M22 --> M23
    M23 --> M24
    M24 --> M26
    M22 --> M26
    M25 --> M26
```

### 2.1. Historical Foundations (Milestones 01 through 11)
- **Status:** 100% Completed.
- Encapsulates the initial engine build-up from a basic OpenGL/ImGui window to a modern multi-backend architecture utilizing EnTT ECS, Jolt Physics 3D, NVIDIA NRI (Direct3D 12 and Vulkan), and preliminary authoring viewports.

### 2.2. Architectural Hardening & Rendering (Milestones 12 through 15)
- **Status:** M12/M13 baseline completed; M14 architecture accepted; M15 lighting/material fidelity remains held for its own released scope and evidence.
- M14 makes the renderer modular and establishes the `ViewContext`, pass, material, resource-generation and fallback contracts required for reliable lighting fidelity work in M15.

### 2.3. Core Systems Foundation (Milestone 17)

- **Scope & Strategy:** [Milestone 17](docs/milestones/MILESTONE_17_CORE_SYSTEMS/PLAN.md) (detailed in [M17 Architecture](docs/milestones/MILESTONE_17_CORE_SYSTEMS/ARCHITECTURE.md) and [Core System Architecture: Camera, Actor Framework & Script Purity](docs/design/CAMERA_AND_ACTOR_ARCHITECTURE.md)) completes AxleEngine's foundational gameplay, scripting, Canvas2D, Entity/Actor, and 3-layer Camera systems **before** `M18–M25` content and scale milestones using a **zero-backward-compatibility clean cutover** across two explicit stages:
  - **Stage 1 (`M17-A1`..`B2`, `M17-01`–`M17-06`):** Remove `ScriptableEntity::OnImGuiRender()`, `Axle_SetImGuiContext`, ImGui linkage from scripts (permanently enforced in `scripts/architecture_rules.json` + `check_architecture.py`), dead `<Axle/Vehicle.hpp>` fixture scripts (preserving `Plugins/Vehicle/`), `UICanvasImGuiRenderer` across all 3 Editor surfaces (Play, Edit/2D, Designer preview), and Canvas/Runtime hardcodes; fix GPU `CanvasRenderer` (Vulkan layout transition, GL offscreen FBO) and `UIDocument::ProcessInput` (ancestor visibility, deferred action dispatch); establish UB-free `ScriptFieldAccessor`, copy-safe `ScriptStackComponent`, full field persistence + `EntityRef` UUID remap + pre-`FreeLibrary` teardown barrier, isolated per-project `<ProjectRoot>/Scripts/` build + shipping explicit registration, and two-way GPU `Canvas2D` (`SetUI` / owner-scoped `RegisterUIAction`).
  - **Stage 2 (`M17-C`..`E`, `C1`–`E3`, `M17-07`–`M17-13`):** Deliver `EntityStateComponent` (full subsystem sync + Jolt `RemoveBody`/`AddBody`), 32-layer `LayerComponent` (64-layer Jolt `ObjectLayer` + collision matrix + layer/body-filtered `CastRay`/`SphereCast`), `GameplayTagComponent`, Jolt sensor/contact + `CharacterVirtual` callbacks + owner-scoped `SceneEventBus` (ABI v5), DLL-bridged `InputActionMap`, `PlayerControllerComponent` + `PawnControlInputComponent`, `PrefabInstanceComponent` (replacing `AssemblyComponent`), and the 3-layer Camera (`M17-D1` multi-view `RenderService`/`ViewportRect`/`RuntimeRenderTargetRegistry` + `M17-D2` `SpringArm`/`CameraDirector` host cutover + `M17-E1`–`E3` Frustum/dedicated `CameraPiP`/child-aware Pilot/`F`/`Alt+Orbit`/`MMB` Pan + integrated acceptance & Codex closure).
- **Worktree & Ordering:** Developed on parallel worktree `AxleEngine-m17-core` (`feat/m17-core-systems`), leaving pre-existing `AxleEngine-m16` (`feat/m16-studio`) and legacy-named animation branch `feat/m17-cpu` (`AxleEngine-m17`) undisturbed; `M17-09` supplies the base prefab identity anchor consumed directly by `M21-00` (`M21-A0`) prefab variants.

### 2.4. Material Studio, Content Production & Deferred Ray Tracing (Milestones 16 & 18 through 21)

- M15 U11-E accepts the renderer baseline. [M16 Material Graph Studio (`MAT-A`..`MAT-E`)](docs/milestones/MILESTONE_16_RAY_TRACING/PLAN.md#material-graph-studio) is accepted and frozen at `6b189a10`; the **M16 Ray Tracing phase (`RT-01`..`RT-09`) is deferred** per user prioritization until scheduled later.
- **M18 Canvas2D** is **delivered and verified** (`M18-A1`..`M18-C2`; `bc8b33c5`..`cc6cb45e`; independent Codex closure `M18-C3` pending) directly atop completed **M17 Core Systems** (`2661fc38`) with zero dependency on deferred M16 Ray Tracing, Animation, or VFX—having purged legacy `.axleui` onto canonical `.axleasset` (`AssetKind::Canvas`), delivered `UIDocumentDef`/`UIInstance`/`UICanvasSession`/`UICanvasMapping`/UTF-8 TTF fonts/batched ring `CanvasRenderer`, the full multi-tab `WorkspaceTabKind::CanvasStudio`, and the packaged Runtime HUD ([delivery report](docs/reviews/M18_C2_GEMINI_DELIVERY.md)).
- **M19 Animation** and **M20 VFX** build atop M16 `MAT-E` / M17 Core Systems (`SceneEventBus`, layer/body-filtered `PhysicsScene` queries, `EntityStateComponent`, `LatePresentation` socket sync; RT-specific coverage checks remain tied to deferred M16 RT when activated). `M20-C1` produces the shared native compute-to-indirect foundation consumed by M23.
- **M21 (Completed & Self-Reviewed — Clean-Slate v2, 8 Batches / 5 Waves / 21 Checkpoints `M21-A0.1`..`M21-C2.3`; [review](docs/reviews/M21_SELF_REVIEW_AND_CLOSURE.md))** delivers **Phase 50.0 (`M21-A0`) Unified Level 0/3 `SceneComponentCodec`, Canonical `AssetKind::Prefab` Nested Variants (`3-ID` + `.axlescene` Deltas), `PrefabStudioPanel` & Zero-Disk `SceneTransactionHistory` Undo/Redo** (retiring `.axle` `AssemblyNode` atop M17's `PrefabInstanceComponent`), extracts cooking/linting out of `Engine/Asset` into pure-CPU/DXC **`Engine/Cooker` + `Tools/AxleCooker`** (`EditorOnly` subtree pruning, `JSON v1` diagnostics, `ProjectConfig` / `RuntimeBuild` `SchemaVersion = 2`), introduces **64-bit `AXDC` (`80B`/`40B`) sectioned containers & SHA-256 `DerivedCacheStore`** (`.axlebin` `AXDC` v3 reused directly by M23 for `LODS`/`MSHL`/`CDAG`), **`.axletex` `BC1`–`BC5`/`BC7` & `RGBA16F` mip/normal cooking (`ThirdParty/bc7enc_rdo` + `CookManifest` across all image consumers)**, **content-hash DXC-free `.axleshader` bytecode+reflection prewarm across file/embedded/generated HLSL + Shipping DLL gate + external `nri::PipelineCache`**, and **64-bit lock-free `AXPK` v2 (`LZ4_HC`) + strict package-only VFS + `Engine/Audio` VFS playback + atomic directory swap**—validating nested prefab variants together with M18 UI, M19 Animation, and M20 VFX in one integrated packaged `AxleRuntime` pass.

### 2.5. Scalable Simulation, Geometry, Scene Rendering and Release (Milestones 22 through 25)

- **M22 Simulation Scale** is a pure CPU scaling track (**5 Waves / 8 Batches / 18 Atomic Checkpoints `M22-A0.1`..`M22-E1.2`**, Phases `51.0–51.4`, `C22-00`..`C22-09.2`) built atop M17 (`EntityStateComponent`, `SceneEventBus`, `PhysicsScene::SetBodyInSimulation`), M19 (two-gate animation contract), and M21 (Level-0 `SceneComponentCodec` for authored `SimulationPolicyComponent`), obeying strict one-way isolation from rendering ahead of `M23-A0`. It clears `O(N)` baseline bottlenecks (`C22-00`), establishes monotonic tick identity (`C22-01`), introduces tracked dirty transforms, incremental `ParallelECS`, and a sparse 3D spatial grid (`C22-04`), drives opt-in staggered scheduling and dormancy from gameplay observers (`C22-02`, `C22-03`, `C22-05`), optimizes Jolt sync/wake (`C22-07`), adds sparse presentation interpolation (`C22-06`), shared Animation URO caching & ancestor-closed Bone LOD (`C22-09.1`, `C22-09.2`), and exposes read-only decisions via the Plugin SDK (`C22-08`) to provide dense-scene CPU headroom before M23 GPU geometry benchmarks.
- **M23 Scalable Geometry & Virtual Geometry** begins with **Phase 52.0 (`M23-A0` / `C23-00`)** extracting `Engine/SceneRendering` (`Axle::SceneRendering`) from `Engine/Scene`, separating pure-simulation `CameraDirector` (`Engine/Scene`) from GPU `SceneViewDispatcher` (`Engine/SceneRendering`), and cleaning legacy `Scene::Render*` seams & eager GPU mesh resolution in serialization/prefabs/undo; then consumes M15 U11-E, M16 `RT-08D`, M19 skeletal rendering, the `M20-C1` native indirect fixture, M21's derived-product cache & packaged gameplay fixture, and M22 CPU scaling headroom to deliver autoLOD, GPU-driven geometry, Visibility Buffer, Task/Mesh Shaders, and Clustered Forward+.
- **M24 Advanced Scene Rendering** builds reflection probe integration/octahedral evaluation (`M24-01`), decal volumes (`M24-02`), and unified Material Graph route acceptance (`M24-03`) **once** cleanly on top of M23's finalized Clustered Forward+ / Visibility Buffer and M16 RT routes.
- **M25 Performance & Rollout** benchmarks the canonical M15–M24 fixtures, aggregates cross-pass GPU/CPU telemetry, qualifies [M13 Phase 43.3 Async Render Thread](docs/milestones/MILESTONE_13_RENDER_CONCURRENCY/PLAN.md) alongside M22–M24 pipelines, and promotes verified engine defaults across D3D12, Vulkan and supported OpenGL paths.
- Each proposed implementation range requires an explicit release. See the [milestone index](docs/milestones/README.md) for the previous numbering.

---

## 3. Governance & Contribution Principles

1. **Single Source of Authority**: `ROADMAP.md` is the only execution authority. All work is ordered by Milestone and executed through its sequential child Phases.
2. **Dedicated Plan Files**: Granular checklists, work breakdown packages, and commit histories live within each Milestone's [`PLAN.md`](docs/milestones/).
3. **Dedicated Architecture Files**: Every milestone maintains a companion [`ARCHITECTURE.md`](docs/milestones/) defining technical contracts, subsystem models, and fallback policies.
4. **Evidence Archiving**: Verification and test reports are recorded under [`docs/reviews/`](docs/reviews/). Historical design archives live under [`docs/archive/`](docs/archive/).
