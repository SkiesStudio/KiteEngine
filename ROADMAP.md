# KiteEngine Master Development Roadmap

This is the canonical master execution roadmap for KiteEngine.
The engine lifecycle spans **Milestones 01 through 33**. Each milestone manages its sequential phases or execution checkpoints.

Task checklists, checkpoints and verification criteria live in each milestone's `PLAN.md` under [docs/milestones](docs/milestones/README.md). Its companion `ARCHITECTURE.md` establishes subsystem ownership, data contracts and platform limits.

---

## 1. Master Milestones Directory

| Milestone | Milestone Name | Scope & Status | Technical Documents |
| :---: | :--- | :--- | :---: |
| **01** | **Core Foundations & Physics Integration** | **Completed:** Physics engine setup, UI telemetry overlay, scene transforms, vehicle mechanics (Phases 1–4). | Archived in Git |
| **02** | **Simulation Lifecycle & Viewport Tooling** | **Completed:** Play/Pause/Stop simulation loop, 3D viewport navigation, transform gizmos, obstacle playground (Phases 5–7). | Archived in Git |
| **03** | **Asset Pipeline, Serialization & Scripting** | **Completed:** Assimp asset ingest, JSON serialization, PBR materials, `.kite` assemblies, C++ scripting (Phases 8–13). | Archived in Git |
| **04** | **Scene Graph, Hot-Reloading & Multithreading** | **Completed:** EnTT ECS hierarchy, hierarchy tree UI, reflection inspector, script hot-reload DLL, enkiTS jobs (Phases 14–19). | Archived in Git |
| **05** | **Component Architecture & Standalone Runtime** | **Completed:** Component vehicle architecture, decoupled renderer, standalone `KiteRuntime.exe`, VFS cooker (Phases 20–23). | Archived in Git |
| **06** | **High-Fidelity Rendering, PBR & Audio** | **Completed:** Material flyweight, soft shadows, HDR skybox IBL, miniaudio 3D spatial acoustics (Phases 24–28). | Archived in Git |
| **07** | **Terrain, Spline Tracks & Skeletal Systems** | **Completed:** Spline track & terrain modular plugins, skeletal animation CPU evaluation (Phases 29–30). | Archived in Git |
| **08** | **Visual Effects, Modern RHI & Cross-Platform** | **Completed:** CPU particle system, NVIDIA NRI modern RHI (D3D12/Vulkan), Forward+ viewport, Canvas2D UI (Phases 31–34). | Archived in Git |
| **09** | **Production Hardening & Unified Asset Architecture** | **Completed:** Vulkan 1.3 backend parity, unified `.kiteasset` format, raw media ingestion pipeline (Phases 35–37). | Archived in Git |
| **10** | **Complete Visual Tooling Ecosystem Foundations** | **Completed:** Visual material studio, embedded 3D material preview, dynamic HLSL shader reflection (Phases 38–40). | Archived in Git |
| **11** | **Modern RHI-Primary Rendering Foundation** | **Completed:** RHI-primary rendering architecture, GPU safety, device lifetime management (Phase 41). | Archived in Git |
| **12** | **Architecture Foundation & Boundary Hardening** | **Completed:** Zero-allowance layer enforcement, enkiTS multithreading, Jolt physics decoupling, NRI device epochs, `RenderWorld` snapshot, Plugin SDK, VFS identity, pak cooker (Phase 42). | Archived in Git |
| **13** | **Render Concurrency & Shader Compilation Pipeline** | **Completed:** Decoupled Render Thread, transient VRAM memory aliasing, DXC Material Graph compiler & pipeline caching (Phases 43.1–43.2).<br>**Deferred:** Asynchronous parallel command recording rollout qualified in M30 (Phase 43.3). | Archived in Git |
| **14** | **Render Architecture Refactor** | **Accepted:** U0-U9 final source, ownership contracts, RenderGraph/resource lifetime, service seams, backend/fallback policy, migration tooling and M15 handoff. M15 feature fidelity remains deferred. | Archived in Git |
| **15** | **Lighting & Material Fidelity** | **HOLD:** Raster lighting, reflections, fog, DDGI, post/temporal and the renderer refactor. U11-E closes the raster baseline (Phase 45). | Archived in Git |
| **16** | **Material Graph Studio & Ray Tracing** | **MAT-A..E Accepted (`6b189a10`); Ray Tracing (`RT-01`..`RT-09`) Deferred:** Material Graph Studio and D3D12/Vulkan advanced raster material parity (`MAT-E`) are accepted and frozen; hardware Ray Tracing (`RT-01`..`RT-09`) is deferred per user prioritization and will resume on its own later release boundary. | Archived in Git |
| **17** | **Core Systems Overhaul (Scripting, Canvas2D, Actor & Camera)** | **Completed & Merged on `main` (`2661fc38`; `M17-A1`–`E2` Delivered & Verified):** Clean-slate foundation (`OnImGuiRender` purged, ABI v5, `EntityStateComponent`, 64-layer Jolt, `SceneEventBus`, 3-layer Camera, `CameraPiP`, Phase 46). | Archived in Git |
| **18** | **Canvas2D & In-Game UI Authoring** | **Delivered & Verified (`M18-A1`..`M18-C2`; `bc8b33c5`..`cc6cb45e`):** Clean-slate `.kiteasset` (`AssetKind::Canvas`), `UIDocumentDef`/`UIInstance`, `UICanvasSession`, UTF-8 TTF fonts, batched ring `CanvasRenderer`, and packaged Runtime HUD (Phase 47). | Archived in Git |
| **19** | **Skeletal Animation Studio & Runtime** | **Completed & Self-Reviewed (`M19-A1.1`..`M19-C1.3`; `d8975879`..`e549789f`):** Canonical `.skelgeom` v3, pure-CPU Pose Graph Bytecode VM (`CompiledPoseProgram`), SM 6.0 `space6` skinning, `SceneAnimationSystem`, and `AnimationStudioPanel` (Phase 48). | Archived in Git |
| **20** | **Visual FX Studio & GPU Particles** | **Completed & Self-Reviewed (`M20-A1.1`..`M20-D1.3`; `8103030f`..`a054ded5`):** Pure-CPU `Kite::VFX`, `VFXComponent`, VFX × `MaterialGraph`, `space7` vertex-pulling, `M20-C1` indirect GPU compute, `VFXProgramIR`, and `VFXStudioPanel` (Phase 49). | Archived in Git |
| **21** | **Prefab Variants, Asset Cooker, Linter & Packaged Runtime** | **Completed & Self-Reviewed (`M21-A0.1`..`M21-C2.3`; `61fe6f94`..`e8357e00`):** Unified `SceneComponentCodec`, nested `AssetKind::Prefab` variants, `SceneTransactionHistory` Undo/Redo, `Engine/Cooker` + `KiteCooker`, `KTDC` v3 + `DerivedCacheStore`, `.kitetex` BCn, `.kiteshader`, and `KTPK` v2 strict VFS (Phase 50). | Archived in Git |
| **22** | **Simulation Scale & Logic LOD** | **Completed & Self-Reviewed (`M22-A0.1`..`M22-E1.2`; `cdabbde3`..`9fa37624`):** Pure CPU scaling track (`O(N)` cleanup, significance tiers, `ParallelECS`, due-bucket scheduler, dormancy, Animation URO/Bone LOD, **58.8x** Release sparse-tick speedup; Phases 51.0–51.4). | Archived in Git |
| **23** | **Scalable Geometry & Virtual Geometry** | **Completed & Verified (`186b52d9`):** Extracted `Engine/SceneRendering` & `Engine/MaterialGraphCompiler`, `UnifiedGeometryArena` (`space8`), GPU culling (`48.3x` draw reduction), Two-Phase Hi-Z & Cluster DAG, Visibility Buffer + `space9` bindless, Clustered Forward+ `space3` (Phases 52.0–52.3). | Archived in Git |
| **24** | **RHI-Only Core Refactor, Visual Diagnostics, Profiling & Unified Debug Draw** | **Completed & Self-Verified (`2d825143`..`7a94bbeb`; `M24-A0.1`–`M24-F1.3`; Phases `53.0`–`53.5`):** Wave 0 100% RHI-native cutover (complete purge of OpenGL Compatibility/`glad`/`KiteBCnDecode` in `Renderer`, 12 `.vert`/`.frag`); Wave 1 clean-slate `OBJECT` L0–L4 -> Dual-Mode `Kite::Engine` (`KiteEngine.dll` + `KiteScripts.dll`, monolithic static Shipping `KiteRuntime.exe`, `UI2D` split, `PluginServices` moved to Level 5, non-SDK plugin prototypes retired); Wave 2 `IDxcIncludeHandler` Shader VFS + Editor hot-reload (extending `VfsDxcIncludeHandler` + `ShaderPrewarmer` parity, purging 74 `string(REPLACE)` + 21 `configure_file` lines / 21 shader templates), `EngineSubsystemRegistry` DAG, `RenderService.hpp` decoupling, monotonic `ProfilerFrameIndex`, Main-view timestamp isolation (`512` queries), `RenderGraph` observer & `RHICommandBuffer` counters; Wave 3 lock-free SPSC CPU profiler + thread-safe `InternName()` pool + `240`-frame ring + `MemoryTelemetryRegistry` (`PhysicalBacking` vs `LogicalBreakdown`, `TrackedTempAllocator`, `GetTransientDiagnostics()`) + Chrome Trace & M30 Summary JSON + `KITE_ENABLE_PROFILER=0` TU/export gate; Wave 4 pass-agnostic RHI GPU timestamps + `ProfilerPanel` (full M27 migration); Wave 5 unified depth-tested/X-Ray `ViewportDebugDrawSettings` (`RenderWorld::DebugLines`) & closure feeding M25, M26, M28, M29, and M30. | [Plan](docs/milestones/MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/PLAN.md) · [Architecture](docs/milestones/MILESTONE_24_CORE_REFACTOR_AND_DIAGNOSTICS/ARCHITECTURE.md) · [Closure Report](docs/reviews/M24_CLOSURE_REPORT.md) |
| **25** | **Component Property Reflection, Editor/UI Decomposition & Data-Oriented `PluginServices`** | **Proposed (`3` Waves / `6` Batches / `15` Checkpoints `M25-A0.1`..`M25-C2.2`; Phases `54.0`–`54.3`):** Wave 0 Level-0 `PropertyReflection.hpp` (`TypeDescriptor`, `PropertyMeta`, `KITE_API ReflectionRegistry`) atop `ComponentPropertyTree` + Level-0 `ReflectedComponentCodec<T>` unifying `ComponentCodec.cpp`, `SceneComponentCodecs.cpp` & `PrefabComposer.cpp`; Wave 1 `ReflectedPropertyDrawer` + `ComponentInspectorRegistry` (`EntityInspector.cpp` slimmed) and pure-mechanical decomposition of `EditorLayer.cpp`, `AnimationStudioPanel.cpp`, `VFXEditorPanel.cpp`, `MaterialGraphStudioPanel.cpp`, and `CaptureCoordinator.cpp`; Wave 2 SoA dense type-bucketed `PluginServices` (0 allocs / 0 sorts per phase) + `StructSize`-tiered Batch C-ABI (`UpdateBatch`, `BatchGetTransforms`, `BatchSetTransforms`, `BatchGetLinearVelocities`, `SubmitDebugLines`) feeding M26–M32. | [Plan](docs/milestones/MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/PLAN.md) · [Architecture](docs/milestones/MILESTONE_25_REFLECTION_EDITOR_PLUGIN_REFACTOR/ARCHITECTURE.md) |
| **26** | **Production Nanite Virtual Geometry** | **Proposed (`6` Waves / `12` Batches / `25` Checkpoints `M26-A0.1`..`M26-F2.2`; Phases `55.0`–`55.5`):** Persistent bindless material cache (`< 1.5 ms` isolated CPU), bounded `ThirdParty/NRI` `R64_UINT`/int64 atomic patch, single-workgroup shared-vertex Mesh Shaders + unified 32-bit `R32_UINT` `packedVisID`, two-stage deferred `VisMaterialEvaluate` + `VisDeferredLighting` (extended GBuffer + `MaterialGraph` + `Cutout` + `WPO`), quantized `CDAG` v2 (`>= 3.5x`) + N-ary Cluster BVH & deadlock-free Multi-Pass `DispatchIndirect` traversal, Standard-Z `InterlockedMin` 64-bit Compute SW Raster + `VisBufferDepthExport`, dedicated `FixedSlotPagePool` + `KTDC` `VPAG` (`64–128 KB`) streaming, debug visualizers + `AssetLinter` `G001`–`G004`, and `10M+`-triangle scorecard (feeds M28/M29/M30). | [Plan](docs/milestones/MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/PLAN.md) · [Architecture](docs/milestones/MILESTONE_26_NANITE_VIRTUAL_GEOMETRY/ARCHITECTURE.md) |
| **27** | **Physics Architecture, Production Hardening & Full 3D Simulation** | **Completed & Self-Verified (`09bf7f75`; Phase 56):** Single-source `ScenePhysicsBridge`, `ProjectPhysicsSettings`, `PhysicsHandles.hpp` isolation, `PhysicsMaterial`, `KTDC` `PHYS` cooking, ECS Joints, `SDK::PhysicsServiceId = 4`, `JPH::Ragdoll`, `RVec3` determinism, `RHIPhysicsDebugRenderer`, and 7 physics regression gates. | Archived in Git |
| **28** | **Advanced Scene Rendering** | **Paused at `C28-07.1` (`79c3b90f`; `5` Waves / `10` Batches / `20` Checkpoints `M28-A1`..`M28-E2`; Phases `57.0`–`57.3`):** Waves 0–2 & `C28-07.1` (Octahedral probes, `DecalBufferPass`, shared `ApplyDecalDBuffer`, `DecalCorrespondenceHash[2]`, MaterialGraph route unification) landed on `main`; remaining `C28-07.2`..`C28-09.3` & 2-stage `VisMaterialEvaluate` + `VisDeferredLighting` re-integration resume after `M24`–`M26`. | [Plan](docs/milestones/MILESTONE_28_SCENE_RENDERING/PLAN.md) · [Architecture](docs/milestones/MILESTONE_28_SCENE_RENDERING/ARCHITECTURE.md) |
| **29** | **Cluster-DAG Virtual Shadow Maps & Compute Skeletal Nanite** | **Proposed (`5` Waves / `10` Batches / `16` Checkpoints `M29-A0.1`..`M29-E2.2`; Phase 58):** `16K × 16K` virtual shadow page tables backed by bounded `4K × 4K` `R32_UINT` physical pool, toroidal page-aligned directional clipmaps, depth-driven `VSMMarkPages`, selective LRU caching + 7-level dirty-flag pyramid, Multi-Pass `DispatchIndirect` VSM shadow culling + 32-bit `InterlockedMin` SW & HW tile rasterization, receiver-plane bias + soft `R32_UINT` PCF/PCSS filtering with M23 CSM/Local fallback, opt-in `ComputeDeformedArenaVisBuffer` skeletal Nanite (conservative cluster refit + bone-scale error scaling), VSM/Skeletal visualizers + `AssetLinter` `G005`–`G006`, and integrated `10M+` scorecard (Phases `58.0`–`58.4`). | [Plan](docs/milestones/MILESTONE_29_VIRTUAL_SHADOW_MAPS/PLAN.md) · [Architecture](docs/milestones/MILESTONE_29_VIRTUAL_SHADOW_MAPS/ARCHITECTURE.md) |
| **30** | **Performance Profiling, Parity & Master Rollout** | **Proposed (`Phase 59.1`–`59.6`, formerly M26 / OPT-20):** Canonical M15–M29 benchmark suite, cross-pass telemetry aggregation, multi-backend RHI image parity (D3D12 vs Vulkan 1.3), device recovery, M13 Phase 43.3 Async Render Thread qualification, final production defaults and scorecard. | [Plan](docs/milestones/MILESTONE_30_PERFORMANCE_ROLLOUT/PLAN.md) · [Architecture](docs/milestones/MILESTONE_30_PERFORMANCE_ROLLOUT/ARCHITECTURE.md) |
| **31** | **Navigation System & `Plugins/AI` Foundation** | **Completed & Verified (`feat/m31-navigation`; `3` Waves / `6` Batches / `16` Checkpoints `M31-A0.1a`..`M31-C2.2b`; Phase 60 — Post-M30 Rollout, zero hard M26–M30 deps):** Core LZ4/`SectionedBinaryWriter` exports, vendored `KiteRecastNavigation` (`v1.6.0`, `DT_POLYREF64`), Level-1 `Engine/Navigation` (`Recast`, `Detour`, `DetourTileCache`, `DetourCrowd`, canonical `NavGeometryBuilder`), deterministic multi-agent async tiled baker, dual Cooker (delta-prefab `AssetDSL` + `SceneDataDocument`) & `SceneNavigationBridge` adapters + `CookGraph` reachability + `KTDC` `NAVM` `.kitenav` split-hash cooking & `AssetLinter` `N001`–`N004`, closed-loop `CharacterController` (`DesiredSpeedOverride` + `BypassLocomotionRamp` + active-pawn/`RootMotion` arbitration + `SyncAgentsFromPhysics`), unified M22 Dormancy across crowd & `CharacterController`, C-ABI `RegisterWalkableGeometryProvider` (`Plugins/Terrain` DLL) + `SDK::NavigationServiceId = 5` Batch C-ABI (`Plugins/AI`), and Editor `NavMeshBakerPanel` + `ShowNavMesh` overlay (default off). | [Plan](docs/milestones/MILESTONE_31_NAVIGATION/PLAN.md) · [Architecture](docs/milestones/MILESTONE_31_NAVIGATION/ARCHITECTURE.md) · [Closure](docs/reviews/M31_CLOSURE_REPORT.md) |
| **32** | **Unified Deterministic Wind & `Plugins/Weather` Foundation** | **Proposed (`2` Waves / `4` Batches / `8` Checkpoints `M32-A0.1`..`M32-B2.2`; Phase 61 — Post-M30 Rollout):** Fixed-tick deterministic `WindField` + `GlobalWindComponent` / `WindZoneComponent` (M25 `TypeDescriptor` codecs), `cbuffer EngineWind : register(b12, space0)` (`RenderWindEnvironment`), `SceneWind` Material Graph node wired directly to M26 `WorldPositionOffset` (`< 64` DWORDs / `<= 7` sets), GPU VFX compute + `VFXProgramIR` parity, CPU `ParticleForceFieldManager` / `RigidBody3D::WindDragCoefficient` / `SceneAudioBridge`, `ScriptableEntity::SampleWind` (`ABI v5`), and `SDK::EnvironmentServiceId = 6` (`Plugins/Weather`). | [Plan](docs/milestones/MILESTONE_32_WIND_ENVIRONMENT/PLAN.md) · [Architecture](docs/milestones/MILESTONE_32_WIND_ENVIRONMENT/ARCHITECTURE.md) |
| **33** | **Production World Authoring: SDK-Native Terrain & Spline Ecosystem** | **Proposed (`4` Waves / `8` Batches / `16` Checkpoints `M33-A0.1`..`M33-D2.2`; Phase 62 — Post-M30/M31):** `SceneExtension::ExtractProceduralMeshes` + `SDK::ProceduralGeometryServiceId = 7`, `PhysicsShapeKind::HeightField = 8` + static collider `SDK::PhysicsServiceId = 4` extensions, `SDK::EditorViewportToolServiceId = 8` + chunk-delta Undo (`SceneTransactionHistory::PushCustomCommand`), `NativeSpline` `spline-native-v2` (Catmull-Rom/Bézier/Hermite, C-ABI curve sampler, road extrusion, gizmos, M31 `NavAreaId::Road`), `TerrainAsset` + chunked `KTDC` `TERR` + LOD skirts + `TerrainSplatBlend` PBR node (`< 64` DWORDs) + per-chunk Jolt `HeightFieldShape` (`SurfaceTagId`), viewport sculpting brushes, atomic Spline-to-Terrain carving (`kite.terrain -> kite.spline`), and `TerrainCooker`/`SplineCooker` (`KTDC` `TERR`/`PHYS` in `KTPK` v2) + `AssetLinter` `T001`–`T004`. | [Plan](docs/milestones/MILESTONE_33_TERRAIN_AND_SPLINE/PLAN.md) · [Architecture](docs/milestones/MILESTONE_33_TERRAIN_AND_SPLINE/ARCHITECTURE.md) |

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

    subgraph Era4 ["Core Refactors, Scale, Physics, Nanite, Final Scene Rendering & Release (M22–M30)"]
        M22["M22: Simulation Scale (Done)<br/>CPU Logic LOD & URO"]
        M23["M23: Geometry, Visibility<br/>& Clustered Forward+ (Done)"]
        M24["M24: RHI-Only Core Refactor,<br/>Diagnostics & Debug Draw"]
        M25["M25: Property Reflection,<br/>Editor/UI Split & Batch Plugins"]
        M26["M26: Nanite Virtual Geometry<br/>2-Stage, SW Raster & Streaming"]
        M27["M27: Physics Architecture (Done)<br/>Parity, Shapes, Joints, Ragdoll"]
        M28["M28: Advanced Scene Rendering<br/>Probes, Decals & Routes"]
        M29["M29: Virtual Shadow Maps<br/>& Compute Skeletal Nanite"]
        M30["M30: Performance, Async RT<br/>& Master Rollout"]
    end

    subgraph Era5 ["Post-Rollout World Systems & Plugin Ecosystem (M31–M33)"]
        M31["M31: Navigation System<br/>& Plugins/AI Foundation"]
        M32["M32: Unified Wind<br/>& Plugins/Weather Foundation"]
        M33["M33: Production Terrain<br/>& Spline Ecosystem"]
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
    M20 --> M23
    M21 --> M23
    M22 --> M23
    M21 --> M27
    M22 --> M27
    M22 --> M24
    M23 --> M24
    M27 --> M24
    M24 --> M25
    M25 --> M26
    M23 --> M26
    M26 --> M28
    M26 --> M29
    M28 --> M29
    M24 --> M30
    M25 --> M30
    M26 --> M30
    M27 --> M30
    M28 --> M30
    M29 --> M30
    M22 --> M30
    M30 --> M31
    M21 --> M31
    M22 --> M31
    M27 --> M31
    M30 --> M32
    M26 --> M32
    M20 --> M32
    M25 --> M33
    M26 --> M33
    M27 --> M33
    M30 --> M33
    M31 --> M33
```

### 2.1. Historical Foundations (Milestones 01 through 11)
- **Status:** 100% Completed.
- Encapsulates the initial engine build-up from a basic OpenGL/ImGui window to a modern multi-backend architecture utilizing EnTT ECS, Jolt Physics 3D, NVIDIA NRI (Direct3D 12 and Vulkan), and preliminary authoring viewports.

### 2.2. Architectural Hardening & Rendering (Milestones 12 through 15)
- **Status:** M12/M13 baseline completed; M14 architecture accepted; M15 lighting/material fidelity remains held for its own released scope and evidence.
- M14 makes the renderer modular and establishes the `ViewContext`, pass, material, resource-generation and fallback contracts required for reliable lighting fidelity work in M15.

### 2.3. Core Systems Foundation (Milestone 17)

- **Scope & Strategy:** Milestone 17 (Phase 46) completes KiteEngine's foundational gameplay, scripting, Canvas2D, Entity/Actor, and 3-layer Camera systems **before** `M18–M24` content and scale milestones using a **zero-backward-compatibility clean cutover** across two explicit stages:
  - **Stage 1 (`M17-A1`..`B2`, `M17-01`–`M17-06`):** Remove `ScriptableEntity::OnImGuiRender()`, `Kite_SetImGuiContext`, ImGui linkage from scripts (permanently enforced in `scripts/architecture_rules.json` + `check_architecture.py`), dead `<Kite/Vehicle.hpp>` fixture scripts (preserving `Plugins/Vehicle/`), `UICanvasImGuiRenderer` across all 3 Editor surfaces (Play, Edit/2D, Designer preview), and Canvas/Runtime hardcodes; fix GPU `CanvasRenderer` (Vulkan layout transition, GL offscreen FBO) and `UIDocument::ProcessInput` (ancestor visibility, deferred action dispatch); establish UB-free `ScriptFieldAccessor`, copy-safe `ScriptStackComponent`, full field persistence + `EntityRef` UUID remap + pre-`FreeLibrary` teardown barrier, isolated per-project `<ProjectRoot>/Scripts/` build + shipping explicit registration, and two-way GPU `Canvas2D` (`SetUI` / owner-scoped `RegisterUIAction`).
  - **Stage 2 (`M17-C`..`E`, `C1`–`E3`, `M17-07`–`M17-13`):** Deliver `EntityStateComponent` (full subsystem sync + Jolt `RemoveBody`/`AddBody`), 32-layer `LayerComponent` (64-layer Jolt `ObjectLayer` + collision matrix + layer/body-filtered `CastRay`/`SphereCast`), `GameplayTagComponent`, Jolt sensor/contact + `CharacterVirtual` callbacks + owner-scoped `SceneEventBus` (ABI v5), DLL-bridged `InputActionMap`, `PlayerControllerComponent` + `PawnControlInputComponent`, `PrefabInstanceComponent` (replacing `AssemblyComponent`), and the 3-layer Camera (`M17-D1` multi-view `RenderService`/`ViewportRect`/`RuntimeRenderTargetRegistry` + `M17-D2` `SpringArm`/`CameraDirector` host cutover + `M17-E1`–`E3` Frustum/dedicated `CameraPiP`/child-aware Pilot/`F`/`Alt+Orbit`/`MMB` Pan + integrated acceptance & Codex closure).
- **Worktree & Ordering:** Developed on parallel worktree `KiteEngine-m17-core` (`feat/m17-core-systems`), leaving pre-existing `KiteEngine-m16` (`feat/m16-studio`) and legacy-named animation branch `feat/m17-cpu` (`KiteEngine-m17`) undisturbed; `M17-09` supplies the base prefab identity anchor consumed directly by `M21-00` (`M21-A0`) prefab variants.

### 2.4. Material Studio, Content Production & Deferred Ray Tracing (Milestones 16 & 18 through 21)

- M15 U11-E accepts the renderer baseline. M16 Material Graph Studio (`MAT-A`..`MAT-E`) is accepted and frozen at `6b189a10`; the **M16 Ray Tracing phase (`RT-01`..`RT-09`) is deferred** per user prioritization until scheduled later.
- **M18 Canvas2D** is **delivered and verified** (`M18-A1`..`M18-C2`; `bc8b33c5`..`cc6cb45e`) directly atop completed **M17 Core Systems** (`2661fc38`) with zero dependency on deferred M16 Ray Tracing, Animation, or VFX—having purged legacy `.kiteui` onto canonical `.kiteasset` (`AssetKind::Canvas`), delivered `UIDocumentDef`/`UIInstance`/`UICanvasSession`/`UICanvasMapping`/UTF-8 TTF fonts/batched ring `CanvasRenderer`, the full multi-tab `WorkspaceTabKind::CanvasStudio`, and the packaged Runtime HUD.
- **M19 Animation** and **M20 VFX** build atop M16 `MAT-E` / M17 Core Systems (`SceneEventBus`, layer/body-filtered `PhysicsScene` queries, `EntityStateComponent`, `LatePresentation` socket sync; RT-specific coverage checks remain tied to deferred M16 RT when activated). `M20-C1` produces the shared native compute-to-indirect foundation consumed by M23.
- **M21 (Completed & Self-Reviewed — Clean-Slate v2, 8 Batches / 5 Waves / 21 Checkpoints `M21-A0.1`..`M21-C2.3`)** delivers **Phase 50.0 (`M21-A0`) Unified Level 0/3 `SceneComponentCodec`, Canonical `AssetKind::Prefab` Nested Variants (`3-ID` + `.kitescene` Deltas), `PrefabStudioPanel` & Zero-Disk `SceneTransactionHistory` Undo/Redo** (retiring `.kite` `AssemblyNode` atop M17's `PrefabInstanceComponent`), extracts cooking/linting out of `Engine/Asset` into pure-CPU/DXC **`Engine/Cooker` + `Tools/KiteCooker`** (`EditorOnly` subtree pruning, `JSON v1` diagnostics, `ProjectConfig` / `RuntimeBuild` `SchemaVersion = 2`), introduces **64-bit `KTDC` (`80B`/`40B`) sectioned containers & SHA-256 `DerivedCacheStore`** (`.kitebin` `KTDC` v3 reused directly by M23 for `LODS`/`MSHL`/`CDAG`), **`.kitetex` `BC1`–`BC5`/`BC7` & `RGBA16F` mip/normal cooking (`ThirdParty/bc7enc_rdo` + `CookManifest` across all image consumers)**, **content-hash DXC-free `.kiteshader` bytecode+reflection prewarm across file/embedded/generated HLSL + Shipping DLL gate + external `nri::PipelineCache`**, and **64-bit lock-free `KTPK` v2 (`LZ4_HC`) + strict package-only VFS + `Engine/Audio` VFS playback + atomic directory swap**—validating nested prefab variants together with M18 UI, M19 Animation, and M20 VFX in one integrated packaged `KiteRuntime` pass.

### 2.5. Core Architecture Refactors, Scalable Simulation, Physics, Nanite, Scene Rendering and Release (Milestones 22 through 30)

- **M22 Simulation Scale (Completed & Self-Reviewed — 5 Waves / 8 Batches / 18 Checkpoints `M22-A0.1`..`M22-E1.2`)** is a pure CPU scaling track (Phases `51.0–51.4`, `C22-00`..`C22-09.2`) built atop M17 (`EntityStateComponent`, `SceneEventBus`, `PhysicsScene::SetBodyInSimulation`), M19 (two-gate animation contract), and M21 (Level-0 `SceneComponentCodec` for authored `SimulationPolicyComponent`), obeying strict one-way isolation from rendering ahead of `M23-A0`. It clears `O(N)` baseline bottlenecks (`C22-00`), establishes monotonic tick identity (`C22-01`), introduces tracked dirty transforms, incremental `ParallelECS`, and a sparse 3D spatial grid (`C22-04`), drives opt-in staggered scheduling and dormancy from gameplay observers (`C22-02`, `C22-03`, `C22-05`), optimizes Jolt sync/wake (`C22-07`), adds sparse presentation interpolation (`C22-06`), shared Animation URO caching & ancestor-closed Bone LOD (`C22-09.1`, `C22-09.2`), and exposes read-only decisions via the Plugin SDK (`C22-08`) to provide dense-scene CPU headroom (**58.8x** Release tick reduction at `N=10,000`) before M23 GPU geometry benchmarks.
- **M23 Scalable Geometry & Virtual Geometry (Completed & Verified — `186b52d9`)** completes **Phase 52.0 (`M23-A0` / `C23-00`)** extracting `Engine/SceneRendering` (`Kite::SceneRendering`) and `Engine/MaterialGraphCompiler`, separating pure-simulation `CameraDirector` (`Engine/Scene`) from GPU `SceneViewDispatcher` (`Engine/SceneRendering`), and cleaning legacy `Scene::Render*` seams & eager GPU mesh resolution in serialization/prefabs/undo; then delivers cooked `meshoptimizer` autoLOD / `MSHL` / `CDAG` in `KTDC` v3 & `KTPK` v2, `UnifiedGeometryArena` (`space8`), GPU frustum/LOD indirect culling (`48.3x` draw reduction), Two-Phase conservative Hi-Z & Cluster DAG selection, Task/Mesh & Indexed Visibility Buffer + Binned/Wave Resolve (`space9` bindless), `space3` Clustered Forward+, and `space6` Skeletal shared-depth integration (`M16 RT` deferred).
- **M24 RHI-Only Core Architecture Overhaul, Visual Diagnostics, Profiling & Unified Debug Draw** (`6` Waves / `11` Batches / `31` Checkpoints `M24-A0.1`..`M24-F1.3`; Phases `53.0`–`53.5`) executes **first** after M22/M23/M27 (ahead of M25, M26, M28, M29, and M30), delivering Wave 0 100% RHI-native D3D12/Vulkan cutover (complete purge of OpenGL Compatibility/`glad`/`KiteBCnDecode` in `Renderer`); Wave 1 clean-slate `OBJECT` L0–L4 -> Dual-Mode `Kite::Engine` (`KiteEngine.dll` + `KiteScripts.dll`, monolithic static Shipping `KiteRuntime.exe` preserved, `UI2D` split, `PluginServices` moved to Level 5, non-SDK plugin prototypes retired); Wave 2 `IDxcIncludeHandler` Shader VFS + Editor hot-reload (`ShaderPrewarmer` parity), `EngineSubsystemRegistry` DAG, `RenderService.hpp` decoupling, monotonic `ProfilerFrameIndex`, Main-view timestamp isolation (`512` queries), `RenderGraph` observer & `RHICommandBuffer` counters; Wave 3 lock-free SPSC CPU profiling + thread-safe `InternName()` pool + `240`-frame ring + `MemoryTelemetryRegistry` (`PhysicalBacking` vs `LogicalBreakdown`, `TrackedTempAllocator`, `GetTransientDiagnostics()`) + Chrome Trace & M30 Summary JSON + verified `KITE_ENABLE_PROFILER=0` TU/export gate; Wave 4 pass-agnostic RHI GPU timestamps + `ProfilerPanel` (migrating all 17 M27 physics counters); and Wave 5 unified depth-tested/X-Ray `ViewportDebugDrawSettings` (`RenderWorld::DebugLines` + 13 migrated M27 physics flags + extensible overlay channels) & closure.
- **M25 Component Property Reflection, Editor/UI Decomposition & Data-Oriented `PluginServices`** (`3` Waves / `6` Batches / `15` Checkpoints `M25-A0.1`..`M25-C2.2`; Phases `54.0`–`54.3`) executes **immediately after M24 and ahead of M26/M28/M29/M30**, unifying `ComponentCodec.cpp`, `SceneComponentCodecs.cpp`, `PrefabComposer.cpp`, and `EntityInspector.cpp` atop Level-0 `PropertyReflection.hpp` (`TypeDescriptor` + Level-0 `ReflectedComponentCodec<T>` + `ReflectedPropertyDrawer`), performing pure-mechanical splits of Editor/Studio/Capture god-files (`EditorLayer.cpp`, `AnimationStudioPanel.cpp`, `VFXEditorPanel.cpp`, `MaterialGraphStudioPanel.cpp`, `CaptureCoordinator.cpp`), and upgrading `PluginServices` + `PluginSDK` to SoA dense type-bucketed storage (0 allocs / 0 sorts per phase) and `StructSize`-tiered Batch C-ABI endpoints (`UpdateBatch`, `BatchGetTransforms`, `BatchSetTransforms`, `BatchGetLinearVelocities`, `SubmitDebugLines`).
- **M26 Production Nanite Virtual Geometry** (`6` Waves / `12` Batches / `25` Checkpoints `M26-A0.1`..`M26-F2.2`; Phases `55.0`–`55.5`) executes ahead of M28/M29/M30 to close every M23 v1 bottleneck and deliver virtualized geometry: eliminates per-frame bindless heap churn (`C26-01`), applies the bounded `ThirdParty/NRI` `R64_UINT`/int64 atomic patch (`C26-02`), upgrades Mesh Shaders to shared-vertex transforms with per-triangle culling and unified 32-bit `R32_UINT` `packedVisID` (`C26-03`), splits `VisBufferResolve` into `VisMaterialEvaluate` + `VisDeferredLighting` supporting extended GBuffer, `MaterialGraph`, `Cutout`, and `WorldPositionOffset` while preserving M28 reserved ABI slots (`C26-04`..`C26-07`), introduces crack-free quantized `CDAG` v2 + N-ary Cluster BVH & deadlock-free Multi-Pass `DispatchIndirect` traversal (`C26-08`..`C26-10`), adds a Standard-Z `InterlockedMin` 64-bit Compute SW Rasterizer + `VisBufferDepthExport` (`C26-11`..`C26-12`), delivers dedicated `FixedSlotPagePool` + `KTDC` `VPAG` (`64–128 KB`) GPU-feedback streaming (`C26-13`..`C26-14`), adds debug visualizers + `AssetLinter` `G001`–`G004` (`C26-15`..`C26-16`), and validates `10M+`-triangle performance (`C26-17`..`C26-18`).
- **M27 Physics Architecture, Production Hardening & Full 3D Simulation (Completed & Self-Reviewed — `6` Waves / `16` Batches / `29` Checkpoints `M27-A0.1`..`M27-F2.2` at `09bf7f75`; Phase 56)** consolidates all body creation onto `ScenePhysicsBridge` for Editor Play / Standalone Runtime parity, fixes Kinematic `MoveKinematic` sync, `CharacterController`, `PhysicsContactCollector`, and lifecycle leaks, isolates Jolt headers via `PhysicsHandles.hpp`, binds `PhysicsMaterial` + `SurfaceTagId`, adds `Capsule`/`ConvexHull`/`Mesh`/`Compound` + `KTDC` `PHYS` cooking, CCD, `AllowedDOFs`, ECS Joints (`BreakForce`), full spatial queries + `SDK::PhysicsServiceId = 4`, `JPH::Ragdoll`, `RVec3`/`StateRecorder` determinism, chunked `RHIPhysicsDebugRenderer` + Collider Gizmos, and passes all `56/56` Debug/Release CTest & `5/5` Shipping Runtime export gates.
- **M28 Advanced Scene Rendering (Paused at `C28-07.1` on `79c3b90f` — `5` Waves / `10` Batches / `20` Checkpoints `M28-A1`..`M28-E2`; Phases `57.0`–`57.3`)** landed reflection probe integration/POT octahedral evaluation (`M28-01`), decal volumes (`M28-02`), and `C28-07.1` Material Graph route unification on `main` ahead of pause; remaining `C28-07.2`..`C28-09.3` acceptance & re-integration atop M23/M26's two-stage `VisMaterialEvaluate` + `VisDeferredLighting` (using M26's preserved `space4`/`space8`/`space2` ABI slots) resume after `M24`–`M26` without rework.
- **M29 Cluster-DAG Virtual Shadow Maps & Compute Skeletal Nanite** (`5` Waves / `10` Batches / `16` Checkpoints `M29-A0.1`..`M29-E2.2`; Phase 58) builds atop M26 to deliver `16K × 16K` virtual shadow page tables backed by a bounded `4K × 4K` `R32_UINT` physical pool, toroidal page-aligned directional clipmaps, depth-driven `VSMMarkPages`, selective LRU caching + 7-level dirty-flag pyramid, Multi-Pass `DispatchIndirect` VSM shadow culling + 32-bit `InterlockedMin` SW & HW tile shadow rasterization, receiver-plane bias + soft `R32_UINT` PCF/PCSS filtering with M23 CSM/Local fallback (`C29-01`..`C29-06`), opt-in `ComputeDeformedArenaVisBuffer` skeletal Nanite with conservative cluster refits & bone-scale error scaling (`C29-07`..`C29-08`), VSM/Skeletal visualizers + `AssetLinter` `G005`–`G006` (`C29-09`..`C29-11`), and an integrated `10M+` scorecard feeding M30 Rollout (`C29-12`..`C29-14`).
- **M30 Performance & Master Rollout** (formerly M26 / OPT-20; Phase 59) benchmarks the canonical M15–M29 fixtures, aggregates cross-pass GPU/CPU telemetry via M24, qualifies M13 Phase 43.3 Asynchronous Render Thread alongside M22–M29 pipelines, and promotes verified engine defaults across D3D12 and Vulkan 1.3.

### 2.6. Post-Rollout World Systems & Plugin Ecosystem (Milestones 31 through 33)

- **M31 Navigation System & `Plugins/AI` Foundation** (`3` Waves / `6` Batches / `16` Checkpoints `M31-A0.1a`..`M31-C2.2b`; Phase 60 — scheduled in Era 5 alongside `Plugins/AI` with **zero hard technical deps on M26–M30**) exposes Core LZ4/`SectionedBinaryWriter` exports, vendors `KiteRecastNavigation` (`v1.6.0`, `DT_POLYREF64`), delivers Level-1 `Engine/Navigation` (`Recast`, `Detour`, `DetourTileCache`, `DetourCrowd`, canonical `NavGeometryBuilder` with zero `Scene`/`Terrain`/`Spline` reverse dependencies), multi-agent async tiled baking, dual Cooker (`SceneDataDocument` + delta-backed `AssetDSL` prefabs + `AssetSerializer` + `BuiltinMesh`) & `SceneNavigationBridge` adapters + `CookGraph` reachability + `KTDC` `NAVM` `.kitenav` split-hash cooking & `AssetLinter` `N001`–`N004`, closed-loop `CharacterController` steering (`DesiredSpeedOverride` + `BypassLocomotionRamp` + active-pawn/`RootMotion` arbitration + `SyncAgentsFromPhysics`), unified M22 Dormancy across Navigation and `CharacterController`, C-ABI `RegisterWalkableGeometryProvider` (`Plugins/Terrain` DLL), `SDK::NavigationServiceId = 5` with true Batch C-ABI for `Plugins/AI`, and Editor `NavMeshBakerPanel` + `ShowNavMesh` M24 debug overlay (default off).
- **M32 Unified Deterministic Wind & `Plugins/Weather` Foundation** (`2` Waves / `4` Batches / `8` Checkpoints `M32-A0.1`..`M32-B2.2`; Phase 61 — scheduled **post-M26 and post-M30 Rollout**) delivers fixed-tick deterministic `WindField` + `GlobalWindComponent` / `WindZoneComponent` (M25 `TypeDescriptor` codecs), `cbuffer EngineWind : register(b12, space0)` (`RenderWindEnvironment`), `SceneWind` Material Graph node wired directly into M26's `WorldPositionOffset` (`< 64` DWORDs / `<= 7` sets), GPU VFX (`VFXGpuUberCS` + `VFXProgramIR` parity), CPU `ParticleForceFieldManager` / `RigidBody3D::WindDragCoefficient` / `SceneAudioBridge`, `ScriptableEntity::SampleWind` (`ABI v5`), and `SDK::EnvironmentServiceId = 6` for `Plugins/Weather`.
- **M33 Production World Authoring: SDK-Native Terrain & Spline Ecosystem** (`4` Waves / `8` Batches / `16` Checkpoints `M33-A0.1`..`M33-D2.2`; Phase 62 — scheduled **post-M26, post-M30, and post-M31**) upgrades `Plugins/Spline` and `Plugins/Terrain` into full production SDK-native plugins without bypassing `Kite::SDK` boundaries: adds `SceneExtension::ExtractProceduralMeshes` + `SDK::ProceduralGeometryServiceId = 7`, `PhysicsShapeKind::HeightField = 8` + static collider extensions on `SDK::PhysicsServiceId = 4`, `SDK::EditorViewportToolServiceId = 8` + chunk-delta Undo (`SceneTransactionHistory::PushCustomCommand`), `spline-native-v2` (Catmull-Rom/Bézier/Hermite, C-ABI curve sampler, adaptive road extrusion, gizmos, M31 `NavAreaId::Road`), `TerrainAsset` + chunked `KTDC` `TERR` + LOD skirts + `TerrainSplatBlend` PBR node (`< 64` DWORDs) + per-chunk Jolt `HeightFieldShape` (`SurfaceTagId`), viewport sculpting brushes, atomic Spline-to-Terrain carving across `kite.terrain -> kite.spline`, and headless `TerrainCooker`/`SplineCooker` (`KTDC` `TERR` + `PHYS` in `KTPK` v2) + `AssetLinter` `T001`–`T004`.
- Each proposed implementation range requires an explicit release. See the [milestone index](docs/milestones/README.md) for the previous numbering.

---

## 3. Governance & Contribution Principles

1. **Single Source of Authority**: `ROADMAP.md` is the only execution authority. All work is ordered by Milestone and executed through its sequential child Phases.
2. **Dedicated Plan Files**: Granular checklists, work breakdown packages, and commit histories live within each Milestone's [`PLAN.md`](docs/milestones/).
3. **Dedicated Architecture Files**: Every milestone maintains a companion [`ARCHITECTURE.md`](docs/milestones/) defining technical contracts, subsystem models, and fallback policies.
4. **Historical Records**: Completed milestone plans (`M01`–`M23`, `M27`) and historical reviews/archives are preserved in Git history rather than live `docs/`.
