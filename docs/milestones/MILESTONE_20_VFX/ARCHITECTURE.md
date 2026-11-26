# Milestone 20 — Visual FX Studio, GPU Particles and Unified Material Architecture

**Status** — Frozen Clean-Slate v2 target for **Phase 49** (Pure-CPU `Axle::VFX` Domain, Unified VFX × M16 Material Graph, SM 6.0 `space7` Vertex-Pulling Render ABI, `M20-C1` Native Compute-to-Indirect Foundation, Bounded GPU Compute Simulation & Per-View GPU Sorting, Hybrid `VFXProgramIR` Visual Effect Graph, and Full-Workspace `VFXStudioPanel`). Builds directly atop accepted **M14/M15** stateful `IRenderPass` / descriptor-ring / lighting / fog contracts, accepted **M16 Material Graph Studio (`MAT-E`, `6b189a10`)**, completed **M17 Core Systems (`2661fc38`)** (ABI v5 `SceneEventBus`, 64-layer Jolt `PhysicsScene`, `EntityStateComponent`, `PrefabInstanceComponent`, multi-view `CameraPiP`/`rt://`), **M18 Canvas2D**, and completed **M19 Skeletal Animation (`e549789f` / `0eef2773`)** (`ExecuteAnimationVFXPhase`, `BoneSocketComponent` fixed-tick & presentation lerp). Hardware **M16 Ray Tracing (`RT-01`..`RT-09`) remains deferred** per [`ROADMAP.md`](../../../ROADMAP.md): M20 publishes explicit VFX RT eligibility/omission metadata while live hardware BLAS/TLAS RT execution gates remain `Deferred` until M16 RT activates. [Execution and acceptance plan](PLAN.md).

---

## 1. Product Boundary, Clean-Slate Policy and 6-Layer Module Ownership

### 1.1. Clean-Slate Refactor Mandate (Zero Legacy Shims)

Rather than layering GPU Compute particles and a Node Graph on top of Phase 31/39 prototype adapters, Milestone 20 executes a clean-slate architectural cutover across `Asset`, `VFX`, `Renderer`, `RHI`, `Scene`, `UI`, `Editor`, and `Runtime`:

1. **Single Canonical `.axleasset` Format (`AssetKind::ParticleEmitter`, `SchemaVersion = 3`):**
   - Permanently purge the legacy `.axle_vfx`, `.vfx`, and `.axlevfx` (in `Editor/src/PluginWorkflow.cpp`) extensions from `AssetTypes.hpp`, `AssetMetadataSerializer.cpp`, `ContentBrowserPanel`, and file dialogs; delete the single-emitter `ParticleEmitterSerializer`; and remove hex-encoded inline scene scalar fallbacks.
   - Every authored VFX asset is a versioned `.axleasset` with root block `ParticleEmitter { schemaVersion: 3 ... }` and an AF-01 embedded `# AxleFileIdentity: 1 <UUID>` header (zero `.meta` or `.uid` sidecars).
   - Migrate `MeshSurface` emission off raw disk-only `LoadFromOBJ` (which breaks in `Data.axlepak` because `AssetCooker.cpp` excludes raw `.obj` files) onto VFS-resolved native `.axlemesh` (`.axlebin`) and `.skelgeom` v3 triangle CDFs.
2. **100% Pure-CPU `Axle::VFX` Domain Isolation (Matching M19 `Axle::Animation`):**
   - Remove `Axle::Renderer`, `Axle::RHI`, and `glad` from `Engine/VFX/CMakeLists.txt` and lock the boundary in [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json).
   - `Axle::VFX` links **only `Axle::Core` and `Axle::Asset`**, owning schemas, `VFXAssetCodec`, `VFXStudioDocument` (transactions/undo/redo), `VFXEffectCompiler` (`ModuleStack` & `VisualGraph` -> `VFXProgramIR` -> `CompiledVFXProgram`), `VFXBytecodeVM` (`enkiTS` worker `VFXEvalScratch`), deterministic `VFXParameterSampler`, `VFXRibbonBuilder`, and `EnumerateVFXDependencies()`.
   - Standalone `AxleVFXCoreTests` links only `Axle::VFX`, ensuring **M21-A2 Headless Asset Linter** and offline cookers validate and compile VFX assets with zero GPU, window, physics, or ImGui linkage.
3. **Elimination of Split-Brain ECS Components & Hardcoded Character Systems:**
   - Replace the legacy split-brain `ParticleEmitterComponent` (which mirrored root `Config`/`System`/`TexturePath` against `EmitterStacks[]` via `SyncPrimary()` and mixed authored config with live `std::shared_ptr<ParticleSystem>` / `Texture2D` pointers) with a clean data-first **`VFXComponent`** (`UUID EffectAsset`, `AssetPath`, optional `InlineDefinition`, `VFXParameterOverrides`, `VFXMaterialOverrides`, playback/cull policy, and a transient generation-safe `VFXInstanceHandle`).
   - Refactor `CharacterVFXComponent` off its two hardcoded internal `ParticleSystem` instances (`m_FootstepSystem`, `m_LandingShockwaveSystem`) into a clean locomotion/landing trigger driver that issues typed spawn/event commands into `SceneVFXSystem` using authored `.axleasset` effects or built-in neutral `CompiledVFXProgram` flyweights.
4. **Unified VFX × M16 Material Graph Architecture (Zero `ParticleMaterialAdapter` Disk I/O):**
   - Delete `ParticleMaterialAdapter` (which called `std::filesystem::exists` + `Material::Load` synchronously during `SceneExtraction`, breaking `.axlepak` VFS and rejecting M16 `type: "Graph"` materials).
   - Every emitter output binds a canonical `.axleasset` `Material` (**both Flat `Material` and M16 `type: "Graph"` `MaterialGraph`**, defaulting to a zero-compile `DefaultParticleMaterial` flyweight when unassigned) plus per-emitter/per-instance `MaterialGraphInstance` overrides.
   - Extend M16's `BuiltinMaterialNodes` and `MaterialSurface.hlsl` with **8 `Particle*` stage input nodes** (`ParticleColor`, `ParticleAge`, `ParticleVelocity`, `ParticleRandom`, `ParticleCustomData`, `FlipbookUV`, `SoftParticleFade`, `CameraDistanceFade`) that read `space7` particle records in VFX passes and compile to safe neutral constants in non-particle passes (`Static`, `Skinned`, `VisBuffer`, `Decal`)—guaranteeing one unified Material Graph contract across M16, M19, M20, M23, and M24 (`M24-03`).
5. **SM 6.0 Vertex-Pulling Render ABI (`space7`), Dedicated `VFXTranslucentPass` & Zero-Copy Extraction:**
   - Delete `RenderParticleData`'s double `ParticlePool` value-copy (`17` `std::vector`s copied twice per frame in `SceneExtraction.cpp`) and retire the legacy `20,000`-particle IA Vertex Buffer limit and 4-point-light `Particle.hlsl`.
   - Introduce **`RenderVFXSnapshot`** on `RenderWorld` carrying zero-copy ring slices for CPU emitters (`0` steady-state heap allocations) and immutable `VFXGpuRenderHandle` leases for GPU emitters.
   - Both CPU and GPU emitters render through one **SM 6.0 Vertex-Pulling ABI at `register(t0..t4, space7)`** + a **256B-aligned Dynamic CBV `VFXDrawConstants`** (consuming `0` Vulkan push-constant bytes, `<= 2` D3D12 Root Signature DWORDs on built-in passes, and complying with `MaterialGraphRuntime`'s descriptor-only cbuffer contract; orthogonal to M15/M16 `space0..space5` and M19 `space6` skinning).
   - Decouple particle rendering out of `SkyboxAndResolvePass` into a dedicated stateful **`VFXTranslucentPass`** (`IRenderPass`) sharing scene `MultiLightBuffer` (`space3` -> M23 `ClusterLightGrid`), IBL/Probes (`space2/4`), `FroxelFog` (`space5`), `OpaqueSceneDepth` (Soft Particles), `OpaqueSceneColor` (refraction/distortion), and TAA `ReactiveMask`, while routing **Opaque & Alpha-Cutout Mesh Particles** directly through `ForwardOpaquePass`, `GeometrySurfacePass`, opt-in `ShadowPass`, `VelocityPass`, and `RHIObjectPicker`.
6. **Native Compute-to-Indirect Foundation (`M20-C1`), GPU Simulation (`M20-C2`) & Hybrid Graph (`M20-C3`):**
   - Fix `RenderGraph::BeginPass` to emit pre-pass buffer barriers (`ShaderResourceStorage -> ArgumentBuffer | ShaderResourceRead | VertexBuffer | IndexBuffer`) **before** `BeginRendering()`, and add graph-validated indirect draw recording on `RHICommandBuffer` without illegal mid-renderpass `CmdBarrier` calls (`0` Vulkan 1.3 `VUID-vkCmdPipelineBarrier2-renderpass` or D3D12 validation errors). Hand this `RHIIndirectDrawContract` directly to **M23 (`M23-A2`)**.
   - Deliver bounded GPU Compute particle simulation (`VFXGpuInstancePool`), per-`ViewContext` GPU Radix/Bitonic depth sorting (up to **`131,072` (`128K`)** sorted alpha particles/emitter and **`524,288` (`512K`)** unsorted additive particles/emitter), and indirect submission with **zero synchronous CPU readback**.
   - Unify Module Stack and Node Graph authoring on **`VFXProgramIR`** with a **2-Tier Hybrid GPU Backend**: instant `0 ms` parameter updates via precompiled `VFXGpuUberCS` for standard module graphs, plus asynchronous background DXC compilation (`VFXGpuCustomGraphCS`) for custom math/expression graphs with deterministic shader keys for **M21-B3 Offline Shader Prewarm**.
7. **Unified Full-Workspace `WorkspaceTabKind::VFX` (`VFXStudioPanel`):**
   - Activate `WorkspaceTabKind::VFX` in `EditorLayer` with a multi-tab **`VFXStudioPanel`** (`Stack | Graph | Diagnostics` switcher), retiring the legacy floating `m_ShowVFXEditor` window and integrating `NodeCanvasWidget`, `CurveEditorWidget`, `m_DocumentGuard`, and `TickBackgroundWorkspaceTab` GPU preview throttling.

---

### 1.2. Enforced 6-Level Module Ownership (`scripts/architecture_rules.json`)

| Layer / Module | Owns in M20 | Must Exclude |
| :--- | :--- | :--- |
| `Level 0` · `Engine/Core` | `BlockText`, `FileSystem` (VFS `.axlepak` reads, AF-01 `WriteIdentifiedTextFile`/`ReadFileIdentity`, atomic binary/text save), stateless `VFXHashPRNG` (`PCG32`/`Philox4x32` math header shared with HLSL), `UUID` | RHI, Renderer, VFX, Scene, Physics, ImGui |
| `Level 1` · `Engine/Physics` | M17 64-layer/body-filtered `PhysicsScene::CastRay`, `SphereCast`, and bounded shape queries consumed by `SceneVFXSystem` | VFX, Asset, Renderer, RHI, Scene, ImGui |
| `Level 1` · `Engine/RHI` | **`RHIIndirectDrawContract` (`M20-C1`)**: `nri::DrawIndexedDesc` / `nri::DrawDesc` / `nri::DispatchDesc` ABI verification, `drawIndirectCount` capability discovery vs `FixedCount` fallback policy, graph-validated `RecordDrawIndexedIndirect` (no mid-renderpass barrier), buffer/UAV/argument barriers, `RHIResourceLease` & `DeviceEpoch` tracking, DXC CS/VS/PS compilation & reflection, and **VFS-backed `IDxcIncludeHandler`** (`FileSystem::ReadTextFile("shaders/...")` so `#include` directives in VFX/Material shaders compile cleanly from mounted `Data.axlepak` archives with zero loose `Resources/Shaders` directory on disk) | VFX domain types, Scene, Editor, ImGui |
| `Level 2` · `Engine/Asset` | `AssetType::ParticleEmitter` / `AssetKind::ParticleEmitter` strictly mapped to `.axleasset` (`ParticleEmitter { ... }`); `.axle_vfx` and `.vfx` purged; `BuiltinMaterialNodes` extended with `Particle*` stage input nodes; `AssetManager::RewritePaths` `*Ref` updates; pre-M21 `AssetCooker` packaging of transitive VFX materials/textures/meshes/shaders | `.axle_vfx`/`.vfx`, Renderer, RHI, Scene, ImGui |
| `Level 2` · `Engine/VFX` *(Pure-CPU)* | `VFXEffectDefinition` (`SchemaVersion = 3`), `VFXGraphDocument`, `VFXAssetCodec`, `VFXParameterSampler` (Constant, Range, Curve, TwoCurves, Gradient + 1D LUT packer), `VFXEffectCompiler` -> `VFXProgramIR` -> immutable `CompiledVFXProgram` (CPU `VFXOp[]` bytecode + GPU dispatch descriptor / custom HLSL source), `VFXBytecodeVM` + `VFXEvalScratch`, `VFXRibbonBuilder`, `VFXMeshSurfaceSampler` (VFS `.axlemesh`/`.skelgeom` CDF), transactional `VFXStudioDocument`, `EnumerateVFXDependencies()` | **`Renderer`, `RHI`, `glad`, `Scene`, `SceneData`, `Physics`, `UI`, `Editor`, `Runtime`, `<imgui.h>`** |
| `Level 2` · `Engine/Renderer` | `RenderGraph::BeginPass` pre-pass buffer barrier execution for `pass.Buffers`; immutable `RenderVFXSnapshot`, `RenderVFXDrawPacket`, `VFXRenderParticle` (64B), `VFXRibbonNode` (48B), `VFXEmitterHeader` (128B) contracts on `RenderWorld`; `FilterCaptureWorld` VFX participation filtering | Direct ECS/Scene queries, VFX authoring docs, ImGui |
| `Level 3` · `Engine/Scene` & `Scene/Passes` | `VFXComponent` (C++ parameter/command API exposed purely via `Engine/Scene` headers so `<Project>/Scripts/` never includes `Axle::VFX` and `AXLE_SCRIPT_ABI_VERSION = 5` holds), refactored trigger-only `CharacterVFXComponent`, `RuntimeComponentCodec` Play/Stop instance-reset copy, **`SceneVFXSystem`** (consolidating `SceneCharacterBridge` VFX lifecycle, flyweight `VFXResourceCache`, `VFXInstancePool`, fixed-tick simulation, bounded Jolt collision service, M19 `BoneSocketComponent` fixed-tick + `SimulationClock` presentation lerp, `SceneEventBus` ABI v5 integration, `VFXSignificanceTier`), **`RHIVFXRuntime`** (`VFXGpuInstancePool`, 1D LUT atlas, async `VFXCompileQueue`, async telemetry readback), **`VFXSimulationPass`**, **`VFXViewPreparePass`**, **`VFXTranslucentPass`** (replacing `ParticlesAndPhysics` particle duties, `ForwardOpaquePass::SetLightEnvironment`, and legacy direct ECS `Scene::RenderParticles` / `SceneRenderBridge::RenderParticles`), `GeometrySurfacePass` `ReactiveMask` integration, Opaque/Cutout Mesh Particle routing into `ForwardOpaque`/`GeometrySurface`/`Shadow`/`Velocity`/`ObjectID`, and **`GLVFXCompatibilityAdapter`** | Legacy `SyncPrimary()`, `Scene::RenderParticles`, `SceneRenderBridge::RenderParticles`, `ParticleMaterialAdapter` disk I/O, `ParticlePool` copies in `RenderWorld`, `<imgui.h>` |
| `Level 5` · `Engine/UI`, `Editor`, `Runtime` | **`WorkspaceTabKind::VFX` (`VFXStudioPanel` — `Stack \| Graph \| Diagnostics` modes)** reusing `NodeCanvasWidget` & `CurveEditorWidget`, private throttled `m_PreviewScene`, multi-tab `m_DocumentGuard` (`PluginWorkflow.cpp` & `PluginWorkflowProbe.cpp` migrated off singleton `m_VFXEditorPanel`), `AssetInspector` VFX summary card + `"Open in VFX Studio"` action, `EntityInspector` & `PrefabInstanceComponent`/`AssemblyEditorPanel` override UI, `Editor/src/VisualCapture.cpp` (`--capture-plan` VFX Studio commands); zero-ImGui detached `AxleRuntime` execution over `.axlepak` | Floating `m_ShowVFXEditor` split-brain state, `.axle_vfx`/`.axlevfx` dialogs, `<imgui.h>` in `Runtime`/`Scripts`, `Axle::VFX` includes in `Scripts` |

---

### 1.3. End-to-End Architecture Data Flow

```mermaid
flowchart TD
    Studio["VFXStudioPanel (WorkspaceTabKind::VFX: Stack | Graph | Diagnostics)"]
    Asset[".axleasset (AssetKind::ParticleEmitter, SchemaVersion 3, AF-01 UUID)"]
    MatAsset[".axleasset Material (Flat Material or M16 MaterialGraph + Particle* Nodes)"]

    subgraph PureVFX["Engine/VFX (100% Pure-CPU: Core + Asset Only)"]
        Codec["VFXAssetCodec + VFXStudioDocument (Transactions & Dependency Edges)"]
        IR["VFXEffectCompiler -> Validated VFXProgramIR + Route Policy"]
        Prog["Immutable CompiledVFXProgram (CPU Bytecode + GPU Dispatch/HLSL Spec + 1D LUTs)"]
        Codec --> IR --> Prog
    end

    subgraph SceneSim["Engine/Scene (SceneVFXSystem — Fixed-Tick & Presentation)"]
        M19["M19 ExecuteAnimationVFXPhase: Pose VM -> Foot IK -> BoneSockets -> EventBus.Drain(4)"]
        Pool["VFXInstancePool & Active Instances (Seeds, Overrides, Clocks, Significance Tier)"]
        CPUVM["CPU Tier: enkiTS Parallel VFXBytecodeVM (VFXEvalScratch, Jolt Raycasts, Birth/Hit/Death Events)"]
        Bridge["Cross-Route Spawn Queue (Authoritative CPU -> Cosmetic GPU Emitters)"]
        Extract["SceneExtraction (SimulationClock Socket Lerp -> Zero-Copy RenderVFXSnapshot)"]
        M19 --> Pool --> CPUVM --> Bridge --> Extract
    end

    subgraph NativeGPU["Engine/Renderer & Scene/Passes (D3D12 & Vulkan SM 6.0)"]
        Indirect["M20-C1 RenderGraph Pre-Pass Buffer Barriers & RHIIndirectDrawContract"]
        GPUSim["M20-C2 VFXSimulationPass: SpawnCS -> UpdateAndCompactCS (UberCS 0ms / Custom DXC CS)"]
        GPUSort["Per-ViewContext CullAndKeyCS -> GpuSortCS (<=128K Alpha) -> EmitIndirectArgsCS"]
        Space7["SM 6.0 space7 Vertex-Pulling Buffers (Particles 64B, DrawIndices, Ribbons 48B, Headers 128B)"]
        OpaquePass["Opaque/Cutout Mesh Particles -> ForwardOpaque, GeometrySurface, Shadow, Velocity, ObjectID"]
        TransPass["VFXTranslucentPass -> Billboards, Ribbons, Translucent Meshes (MultiLight space3, Fog space5, SoftDepth, ReactiveMask)"]
        Extract --> GPUSim --> GPUSort --> Indirect --> Space7
        Extract --> Space7
        Space7 --> OpaquePass
        Space7 --> TransPass
    end

    Studio <--> Codec
    Asset <--> Codec
    Prog --> Pool
    MatAsset --> OpaquePass
    MatAsset --> TransPass
```

---

### 1.4. Architectural Seams for Downstream Milestones (`M21`–`M25` & `M16 RT`)

Every downstream milestone consumes an explicit, zero-rewrite seam established in M20:

| Downstream Milestone | M20 Contract Ready at Closure | Core Rewrite Required? |
| :--- | :--- | :---: |
| **M21 Prefab Variants, Cooker & Headless Linter** | Pure-CPU `Axle::VFX` links zero GPU/UI for `M21-A2` CLI linting; `EnumerateVFXDependencies()` separates `RequiredForRuntime` (textures, materials, transitive graph textures, `.axlemesh`/`.skelgeom`, child VFX) from `EditorOnly` layout/comments; `CompiledVFXProgram` emits deterministic offline shader keys for `M21-B3` DXIL/SPIR-V prewarm; `VFXComponent` keyed overrides diff/revert cleanly in `M21-00` Prefab Variants. | **No** |
| **M22 Simulation Scale & Logic LOD** | `SceneVFXSystem` evaluates `VFXSignificanceTier` (`Critical_Authoritative`, `High`, `Medium`, `Low`, `Dormant`) from `CameraDirector` + `EntityStateComponent`, supporting tick decimation (URO), spawn-rate scaling, offscreen sleep/return policies, and zero-alloc `VFXInstancePool` recycling. | **No** |
| **M23 Scalable Geometry, Visibility Buffer & Clustered Forward+** | `M20-C1` delivers the exact `RHIIndirectDrawContract` + independent D3D12/Vulkan fixture extended by `M23-A2`; Mesh Particles bind standard 64B `RHIVertex3D` `.axlemesh` views (ready for `M23-B1` discrete autoLODs and `M23-G1` Visibility Buffer); `VFXTranslucentPass` isolates light evaluation behind `EvaluateVFXSceneLighting()` so `M23-F2` switches cleanly from `MultiLightBuffer` to `Clustered Forward+`. | **No** |
| **M24 Advanced Scene Rendering** | `Particle*` nodes in `MaterialGraph` compile to safe constants in non-particle passes so `M24-03` validates one unified Material Graph compiler across Static, Skinned, VisBuffer, Decals, and VFX; `FilterCaptureWorld` governs Reflection Probe VFX participation (`M24-01`); CPU collision events publish hit position + normal ready to spawn `M24-02` impact decals. | **No** |
| **M25 Async Render Thread & Master Rollout** | `RenderVFXSnapshot` is 100% immutable after `SceneExtraction` with zero back-pointers into `Scene`/ECS, ready for `M13 Phase 43.3` parallel command recording; `VFXRuntimeTelemetry` exports `cpuAllocs == 0`, CPU/GPU `p50/p95/p99`, VRAM pool high-water marks, and budget drop counters. | **No** |
| **M16 Deferred Hardware Ray Tracing (`RT-01`..`RT-09`)** | Opaque Mesh Particles expose optional coarse-proxy TLAS eligibility flags; translucent Billboards/Ribbons composite after RT shadow/reflection resolve and publish explicit RT omission diagnostics; live RT hardware checks remain `Deferred` until M16 RT activates. | **No** |

---

## 2. Authored Asset Schema, VFS Publication and `VFXStudioPanel`

### 2.1. Native `.axleasset` Schema (`AssetKind::ParticleEmitter`, `SchemaVersion = 3`)

Each VFX asset is persisted via `FileSystem::WriteIdentifiedTextFile` with `# AxleFileIdentity: 1 <UUID>` and root block `ParticleEmitter`:

- **Stable Symbolic & Numeric Identities:**
  - `EmitterId`, `ParamId`, `EventChannelId`, `NodeId`, and `PinId` are stable non-empty identifiers persisted in the file so reordering emitters, modules, or parameters never invalidates scene overrides, sub-emitter links, or undo history.
  - At compile time (`VFXEffectCompiler`), all symbolic IDs lower once to dense `uint16_t`/`uint32_t` indices and deterministic 32-bit FNV-1a/PCG salts (`EmitterSalt`, `ParamSalt`).
- **Top-Level Effect Fields:**
  - `schemaVersion: 3`, `name`, `authoringMode` (`ModuleStack` | `VisualGraph`), `baseSeed`, `boundsPolicy` (`AuthoredConservative` with explicit local AABB min/max + velocity padding, plus optional `AutoFitInStudio` helper), `warmStartSeconds` (bounded `[0.0, 10.0]`), `looping`, `duration`, `significancePolicy` (`Cosmetic` | `AuthoritativeGameplay`), and `qualityScaling` (`Low` / `Medium` / `High` / `Ultra` spawn & capacity multipliers).
  - **`ExposedParameters` (Blackboard):** Typed public inputs (`Bool`, `Int`, `Float`, `Vec2`, `Vec3`, `Vec4`, `Color`) with `ParamId`, display name, default value, optional min/max range clamp, and tooltip.
  - **`Emitters[]`:** Each emitter owns `EmitterId`, `name`, `enabled`, `triggerOnly`, `localTransform` (TRS), `simulationSpace` (`World` | `Local`), `requestedRoute` (`Auto` | `CPU` | `GPU`), `capacity` (validated against tier limits before allocation), `sortLayer` / `sortOrder`, `outputKind` (`Billboard` | `Ribbon` | `Mesh`), `materialRef` (`UUID` + VFS path) + `materialOverrides`, `meshRef` (for `Mesh` output) / `shapeMeshRef` (for `MeshSurface` emission), module blocks (including disabled module values preserved losslessly), and optional `VisualGraph` topology (`Nodes[]`, `Links[]`).
  - **`EventLinks[]`:** Directed intra-effect links (`SourceEmitterId`, `Trigger`: `Birth | Collision | Death`, `TargetEmitterId`, `SpawnCount`, `InheritPosition`, `InheritVelocity`, `InheritColor`, `Probability`). Cyclic event graphs are rejected at validation/compile time.
  - **Editor Metadata Separation:** Node canvas coordinates (`GraphPosition`), comment frames, and collapsed group states live in an `EditorLayout` sub-block that **never alters `SemanticRevision`** or triggers GPU shader/LUT recompilation.

### 2.2. Scene, `PrefabInstanceComponent` & Assembly Binding

`VFXComponent` uses one shared codec across `SceneSerializer`, `PrefabInstanceComponent` (`M17-09` / `M21-00`), and `AssemblySerializer`:
- **Reference Mode (Default):** Stores `UUID EffectAsset`, canonical root-relative `AssetPath`, `AutoPlay`, `SeedOverride` (`0` = deterministic per-instance hash, non-zero = fixed seed), `VFXParameterOverrides` (`ParamId -> TypedValue`), and per-emitter `VFXMaterialOverrides` (`EmitterId -> MaterialRef / ParamOverrides`).
- **Inline Mode (`Make Unique`):** Stores an owned `VFXEffectDefinition` directly inside the component block using clean `BlockText` sub-blocks (**zero hex-encoded strings**).
- **Lifecycle & Reload Rules:**
  - `Save` preserves the `.axleasset` AF-01 UUID; `Save As` generates a new UUID; `Apply` updates compatible overrides on a Reference binding or commits the working definition to an Inline binding.
  - `AssetManager::RewritePaths` updates `effectRef`, `materialRef`, `textureRef`, `normalMapRef`, `meshRef`, `shapeMeshRef`, and `childEffectRef` across file moves/renames.
  - If a live reload fails validation or compilation, running instances **retain their last valid `CompiledVFXProgram` generation** and emit a scoped diagnostic naming the asset UUID, emitter, and failing field; initial load of a missing/corrupt required asset produces zero draws and preserves authored fields intact for Inspector repair.
  - `Scene::Copy` (Play/Stop entry) and entity duplication share `std::shared_ptr<const CompiledVFXProgram>` flyweights (**zero definition or LUT clones**) while allocating fresh, isolated runtime instances in `SceneVFXSystem`.

### 2.3. `VFXStudioPanel` (`WorkspaceTabKind::VFX`)

`EditorLayer` activates `WorkspaceTabKind::VFX` (`std::unique_ptr<Axle::VFXStudioPanel> VFXPanel`), retiring the legacy floating `m_ShowVFXEditor` window:
- **Multi-Tab & Dirty Guard:** Double-clicking any `ParticleEmitter` `.axleasset` in `ContentBrowserPanel` or clicking `"Open in VFX Studio"` in `EntityInspector` focuses an existing tab for that path or opens a new `WorkspaceTabKind::VFX` tab, fully guarded by `EditorLayer::m_DocumentGuard` (`Save` / `Save All` / `Discard` / `Cancel`).
- **3-View Mode Switcher (`Stack | Graph | Diagnostics`):**
  - **`Stack` Mode:** Hierarchical Emitter Columns (UE5 Niagara-style side-by-side or single-selected stack) with module enable toggles, search filter, copy/paste module, inline `CurveEditorWidget` / gradient editor, and asset pickers.
  - **`Graph` Mode:** Engine-owned `NodeCanvasWidget` displaying typed context blocks (`Emitter Settings` → `Spawn` → `Initialize` → `Update` → `Output`) and typed expression nodes (`Float`..`Float4`, `Matrix`, `Texture2D`, `Curve`), live wire type/cycle/stage validation, and clickable node-level error badges.
  - **`Diagnostics` Mode:** Full breakdown of `Requested vs Effective Route` per emitter, shader/bytecode instructions, 1D LUT packing preview, dependency closure table, and live CPU/GPU frame budget bars.
- **Isolated & Background-Throttled 3D Preview:** Uses a private `Scene` (`RenderViewKind::VFXPreview`) with `Play`, `Pause`, `Step (1/60s)`, `Stop (Drain)`, `Stop & Clear`, `Restart`, deterministic `Scrub/Seek` timeline, bounds/velocity/collision wireframe gizmos, and automatic hibernation via `EditorLayer::TickBackgroundWorkspaceTab` when another workspace tab is active. Preview transport never mutates `m_EditorScene` or `m_RuntimeScene`.

---

## 3. Fixed-Tick Simulation, Determinism, Physics and M17/M19 Integration

### 3.1. Stateless Deterministic PRNG & Parameter Sampling (`VFXParameterSampler`)

To guarantee identical random distributions across module edits, emitter reordering, pool slot swap-deletes, `Seek` replay, and CPU vs GPU execution, M20 replaces stateful `std::mt19937` stream consumption with a **stateless counter-based hash PRNG (`PCG32` / `Philox4x32`)** shared verbatim between C++ (`Engine/Core`) and HLSL (`VFXRandomCommon.hlsli`):

$$\text{Sample}(u) = \text{HashPRNG}(\text{InstanceSeed}, \text{EmitterSalt}, \text{ParticleUID}, \text{ParamSalt}, \text{SubStreamIndex})$$

- **Persistent Particle Identity (`ParticleUID`):** Every spawned particle receives a monotonically increasing 32-bit `ParticleUID` (per emitter instance; reset on `StopAndClear` / `Restart`) stored alongside its attributes, completely independent of its dense `0..AliveCount-1` pool slot.
- **Supported Parameter Modes (`M20-02`):**
  1. `Constant` (`T`)
  2. `UniformRange` (`[Min, Max]` evaluated via `HashPRNG` at birth or per-step)
  3. `Curve` (piecewise `Step`, `Linear`, or `CubicHermite` over normalized age `[0, 1]` or emitter loop time)
  4. `RandomBetweenTwoCurves` (birth-sampled interpolation fraction $\alpha \in [0, 1]$ derived from `ParticleUID` + `ParamSalt`, evaluated smoothly between `CurveA(t)` and `CurveB(t)` across lifetime)
  5. `ColorAlphaGradient` (independent multi-stop linear-RGB stops and alpha stops; baked into shared 1D `RGBA16F` LUT rows (`256` texels/row) for `O(1)` GPU texture/buffer sampling and SIMD CPU lookup).
- **Instance Overrides:** `VFXParameterOverrides` bind by `ParamId` and exact `VFXValueType`. Incompatible overrides after an asset edit report a structured diagnostic and fall back cleanly to the authored default without crashing or corrupting sibling overrides.

### 3.2. Transport, Seek Replay & Emitter Motion (`M20-03`)

- **Shared Fixed-Step Transport:** Studio Preview, Edit Viewport preview (when opted in), Editor Play, and standalone `AxleRuntime` all step through `SceneVFXSystem::StepInstance(fixedDt)` (`default 1/60s` from `SimulationClock`).
  - `Play` / `Resume`: advances clocks and enables spawning.
  - `Pause`: freezes simulation clocks, pools, and GPU simulation updates while preserving current `RenderVFXSnapshot` drawing across camera movement.
  - `StopEmitting` (*Stop and Drain*): halts new rate/burst/distance emission while existing live particles finish their natural lifetimes and sub-emitter chains.
  - `StopAndClear` / `Restart`: zeroes live counts, increments `InstanceGeneration` (invalidating old particle/ribbon handles and queued events), and resets accumulators.
  - **Bounded Deterministic `Seek(targetTime)`:** Replays fixed `fixedDt` steps from a clean `Restart` state (`t = 0`) using bounded per-frame work caps (surfacing `IsSeekPending` if very long seeks span multiple UI frames) while **suppressing external `SceneEventBus` gameplay callbacks**.
- **Motion & Emission Continuity:**
  - **Rate-Over-Distance:** Retains `PrevEmitterWorldTRS` and `DistanceRemainder` across fixed ticks, emitting particles evenly interpolated along `[PrevPos, CurrPos]`. If `length(CurrPos - PrevPos) > TeleportThreshold` or `ContinuityEpoch` changes (camera/actor cut, scene teleport), `PrevPos` snaps to `CurrPos` without spawning a bridge of particles across the map.
  - **Modules:** `StartDelay`, bounded `Prewarm` (capped by `MaxPrewarmSteps`), per-axis local/world `VelocityOverLifetime` & `ForceOverLifetime` curves, `OrbitalVelocity` (around local axis + radial pull), `CurlNoise3D`, `Point/Vortex/Directional` Force Fields, `EmitterVelocityInheritance` (derived from `CurrEmitterPos - PrevEmitterPos`), and distinct `SubEmitterVelocityInheritance` (derived from parent event velocity).

### 3.3. Bounded Collision, Event Graph, M19 Sockets & `SceneEventBus` (`M20-04`)

- **Scene Collision Service (`CPU_Authoritative` & Analytical GPU Modes):**
  - **CPU Modes:** `None`, `WorldFloor` (`y = FloorHeight`), `AuthoredPrimitives` (local/world planes, spheres, OBBs), and `ScenePhysics` (queries M17's Jolt `PhysicsScene::CastRay` / `SphereCast` using the entity's 64-layer `LayerMask`, `ignoreTriggers = true`, and optional `ignoreBody` when attached to a character). Enforces per-instance (`MaxQueriesPerInstanceTick`) and per-scene (`MaxQueriesPerSceneTick`) budgets, incrementing `DroppedCollisionQueries` deterministically on overflow and degrading gracefully (`NoCollision` + diagnostic) when `PhysicsScene` is null.
  - **GPU Modes:** Supports `WorldFloor`, `AuthoredPrimitives` (up to `8` analytical planes/spheres/boxes in `VFXEmitterHeader`), and optional view-space `SceneDepthCollision` (screen-space depth thickness bounce for cosmetic sparks). Authoring `ScenePhysics` (Jolt) automatically classifies the emitter as `CPU_Authoritative`.
- **Intra-Effect Sub-Emitter Routing & CPU→GPU Bridge:**
  - Collects `Birth`, `Collision` (with hit position, surface normal, impact speed), and `Death` records ordered deterministically by `(Tick, InstanceOrder, EmitterIndex, ParticleUID, EventSeq)`.
  - Caps recursion depth (`<= 4` generations/tick), total events/tick, and total child spawns/tick, recording `OverflowEvents` / `OverflowSpawns`.
  - **Mixed CPU + GPU Effect Bridge:** An effect may combine a `CPU_Authoritative` parent emitter (performing Jolt raycast collisions and firing gameplay events) with a high-density `GPU_Compute` child emitter (e.g., 50,000 GPU sparks on impact): `SceneVFXSystem` writes bounded `VFXGpuSpawnRequest` records into a per-tick `HostUpload` spawn ring consumed by `VFXGpuSpawnCS` in the same frame! (Reverse `GPU -> CPU` gameplay event edges are rejected at compile time with an explicit diagnostic so GPU routes never require readback.)
- **Exact M17 `SceneEventBus` & M19 `BoneSocketComponent` Ordering:**
  - Inside `SceneAnimationSystem::ExecuteAnimationVFXPhase` ([SceneAnimationSystem.cpp](file:///d:/WorkSpace/AxleEngine/Engine/Scene/src/SceneAnimationSystem.cpp#L540)):
    1. M19 evaluates `CompiledPoseProgram` -> `TwoBoneFootIK` -> commits `PrevTickPose`/`CurrTickPose` -> resolves `BoneSocketComponent` fixed-tick world transforms -> publishes M19 animation gameplay markers onto `SceneEventBus` and calls `m_EventBus.Drain(4)`.
    2. C++ scripts or `SceneVFXSystem` marker bindings consume each committed M19 marker **exactly once** at the resolved posed socket transform (`SpawnEffectAtSocket`, `TriggerEvent`, `SetParameter`, `StopEffect` via generation-safe `VFXInstanceHandle`, keeping `AXLE_SCRIPT_ABI_VERSION = 5` unchanged).
    3. `SceneVFXSystem::TickFixed(fixedDt)` advances all active VFX instances, drains internal sub-emitters, publishes external VFX gameplay events (`OnVFXCollision`, `OnVFXFinished`) onto M17's owner-scoped `SceneEventBus`, and calls `m_EventBus.Drain(4)` before `LatePresentation`.
  - **Presentation Socket Lerp:** During `SceneExtraction`, socket-attached emitters query M19's `SimulationClock::GetInterpolationAlpha()` socket transform: `Local`-space emitters render seamlessly locked to the interpolated hand/weapon bone with zero 1-tick lag, while `World`-space emitters use the interpolated origin for visual gizmos without mutating fixed-tick simulation state.

---

## 4. Unified VFX × M16 Material Architecture & SM 6.0 `space7` Render ABI

### 4.1. Material Binding, Blend Equations & `MaterialGraph` Particle Nodes

`VFXMaterialBinding` resolves `.axleasset` `Material` assets through a generation-tracked `VFXMaterialCache` (reading strictly via `FileSystem` VFS—never `std::filesystem::exists`):

1. **Default & Flat `Material` Fast-Path (`VFXParticleUber.hlsl`):**
   - Precompiled at renderer startup (`0 ms` authoring stall) covering `Unlit`, `VolumetricWrap` (two-sided wrap diffuse + forward/back scattering + normal map), and `StandardPBR` across all 5 blend modes:
     - `AlphaCutout` (`Opaque` depth-write pass or `clip(alpha - cutoff)`)
     - `AlphaBlend` (`SrcAlpha, OneMinusSrcAlpha`)
     - `PremultipliedAlpha` (`One, OneMinusSrcAlpha` — enables simultaneous additive fire cores and dark alpha smoke in one sorted emitter!)
     - `Additive` (`SrcAlpha, One` or `One, One`)
     - `Multiply` (`DstColor, OneMinusSrcAlpha`)
2. **M16 `MaterialGraph` (`type: "Graph"`) Particle Variant:**
   - Extends `MaterialNodeRegistry::Builtins()` (`BuiltinMaterialNodes.cpp`) with 8 particle context nodes:
     - `ParticleColor` (`Float4`), `ParticleAge` (`Float2`: `NormalizedAge`, `AgeSeconds`), `ParticleVelocity` (`Float4`: `WorldVelocity.xyz`, `Speed`), `ParticleRandom` (`Float4`), `ParticleCustomData` (`Float4`), `FlipbookUV` (`UV0`, `UV1`, `BlendWeight` with linear-space dual-sample helper), `SoftParticleFade` (`DepthDistance` input -> smooth `[0, 1]` fade against `u_OpaqueSceneDepth`), and `CameraDistanceFade` (`NearStart`, `NearEnd`, `FarStart`, `FarEnd`).
   - Extends `MaterialGraphRuntime::ShaderCode` ([MaterialGraphRuntime.hpp](file:///d:/WorkSpace/AxleEngine/Engine/Scene/include/Axle/MaterialGraphRuntime.hpp#L103)) with `ParticleBillboardVertex`, `ParticleRibbonVertex`, and `ParticleMeshVertex` entry points sharing `VFXVertexPullCommon.hlsli`.
   - In non-particle passes (`Static`, `Skinned` M19, `VisBuffer` M23, `Decal` M24), `g_AxleParticleContext` initializes to neutral constants (`Color = 1`, `Age = 0`, `Velocity = 0`, `Random = 0`, `Custom = 0`, `SoftFade = 1`), preserving 100% compatibility across every engine pass.

### 4.2. Global HLSL Register Space & Dynamic CBV Contract (`<= 64 DWORD` D3D12 & `<= 128B` Vulkan Push Limit)

Because built-in geometry passes already consume `128 / 128 bytes` of Vulkan's guaranteed `maxPushConstantsSize` (`RHIObjectPushConstants` at `b0, space0`) and `MaterialGraphRuntime` strictly forbids `RootConstants` (`"MG_RELOAD_LAYOUT: Graph cbuffers must use descriptors"`), M20 **never adds push/root constants**. Instead, per-draw offsets pass through a **256B-aligned `VFXDrawConstants` CBV slice** (mirroring M19's `SkinnedDrawConstants`), and `nri::DrawIndexedDesc::baseInstance` is **always `0`** (avoiding SM 6.8 `SV_StartInstanceLocation` and D3D12 vs Vulkan `SV_InstanceID` `baseInstance` divergence):

| Space | Binding | Owner & Purpose |
| :---: | :--- | :--- |
| `space0` | `b0..b10` + **`VFXDrawConstants` Dynamic CBV** (`b11, space0` on `MaterialSurface.hlsl`; dynamic Root CBV on built-in passes) | Carries `{ uint EmitterHeaderIdx; uint BaseParticleOffset; uint BaseIndexOffset; uint RenderFlags; float FrameDeltaSeconds; uint3 Reserved; }` (256B-aligned ring slice). Adds `0` push-constant bytes on Vulkan and only `2` Root Signature DWORDs on D3D12 (`54 + 2 = 56 <= 64` DWORDs; never co-bound with `space6` skinning in the same PSO, keeping active `DescriptorSet` count `<= 7`). |
| `space1` | Graph / Uber Material Textures & Samplers | `DefaultParticleMaterial`, Flat `Material`, or generated `MaterialGraph` texture/sampler set. |
| `space2` | IBL, Shadow Atlas & Shared Scene Snapshots | `Irradiance`, `Prefilter`, `BRDFLUT`, `CascadeDepth`, `LocalShadows`, **`u_OpaqueSceneColor` (`t5`)**, **`u_OpaqueSceneDepth` (`t6`)** (captured once after opaque + skybox + indirect resolve and shared across `TransparentAndRefractionPass` and `VFXTranslucentPass`). |
| `space3` | `MultiLightBuffer` (`b0, space3`) | Full scene Directional + 16 Point + 16 Spot + 2 Rect lights (upgrading seamlessly to M23 `ClusterLightGrid` in `M23-F2`). |
| `space4` | Reflection Probes & DDGI | Local cubemap/octahedral probes & DDGI irradiance volumes for lit Mesh/Volumetric particles. |
| `space5` | Volumetric `FroxelFog` (`t0, t1, space5`) | Unified aerial perspective & volumetric fog integration matching `M15-U6-05.1` transmittance rules. |
| `space6` | M19 `g_SkinBonePalette` | Reserved exclusively for skeletal animation skinning (`AXLE_SKINNED_VERTEX`). |
| **`space7`** | **M20 VFX Vertex-Pulling Buffers** (`AXLE_PARTICLE_VERTEX`) | `t0`: `StructuredBuffer<VFXRenderParticle>` (`64B` core hot record)<br>`t1`: `StructuredBuffer<uint> g_VFXDrawIndices` (`4B` per-view visible/sorted indices)<br>`t2`: `StructuredBuffer<VFXRibbonNode>` (`48B` ribbon control nodes)<br>`t3`: `StructuredBuffer<VFXEmitterHeader>` (`128B` per-emitter header)<br>`t4`: `StructuredBuffer<float4> g_VFXCustomData` (`16B` optional `ParticleCustomData` payload; binds a 1-element zero dummy SRV when unused) |

### 4.3. Exact `space7` C++ / HLSL Binary Struct Layouts (`static_assert` Locked)

```cpp
// 64 bytes (1 cache line) — supports BOTH 2D Billboards AND full 3D non-uniform-scale + Quaternion Mesh Particles
struct alignas(16) VFXRenderParticle {
    glm::vec3 Position;          float    ScaleX;                  // 0..15  (World or Local pos + X size/scale)
    glm::vec3 Velocity;          float    ScaleY;                  // 16..31 (Velocity for align/stretch & VelocityPass + Y size/scale)
    float     ScaleZ;            uint32_t QuatSnorm16_XY;          // 32..39 (Z scale for 3D Meshes + unit quat XY in snorm16x2)
    uint32_t  QuatSnorm16_ZW;    uint32_t ParticleUID;             // 40..47 (unit quat ZW in snorm16x2 + persistent 32-bit ParticleUID)
    uint32_t  ColorRG_Half;      uint32_t ColorBA_Half;            // 48..55 (RGBA16F linear HDR color)
    uint32_t  FlipbookFrames16;  uint32_t AgeAndSubBlend_Half2;    // 56..63 (uint16 Frame0, uint16 Frame1; half NormalizedAge, half SubFrameWeight)
};
static_assert(sizeof(VFXRenderParticle) == 64);

// 48 bytes — camera-facing / axial ribbon control node keyed by (ParticleUID, Generation)
struct alignas(16) VFXRibbonNode {
    glm::vec3 Position;          float HalfWidth;                  // 0..15
    glm::vec3 Tangent;           float VCoord;                     // 16..31 (cumulative world distance or normalized [0..1] V)
    uint32_t  ColorRG_Half;      uint32_t ColorBA_Half;            // 32..39
    uint32_t  AgeAndFade_Half2;  uint32_t SegmentFlags;            // 40..47 (Bit 0: StripStart, Bit 1: StripEnd)
};
static_assert(sizeof(VFXRibbonNode) == 48);

// 128 bytes — per-emitter draw header uploaded once per visible emitter per view
struct alignas(16) VFXEmitterHeader {
    glm::mat4  LocalToWorld;                                       // 0..63
    glm::vec4  AtlasAndSoftParams;                                 // 64..79 (x=Cols, y=Rows, z=InvSoftnessDist, w=AlphaCutoff)
    glm::vec4  FadeParams;                                         // 80..95 (NearStart, NearEnd, FarStart, FarEnd)
    glm::vec4  LightingAndStretch;                                 // 96..111 (Wrap, Scatter, NormalStrength, VelocityStretch)
    glm::uvec4 ModeFlags;                                          // 112..127 (Orientation, SimSpace, BlendMode, CustomDataMask_LifetimeBits)
};
static_assert(sizeof(VFXEmitterHeader) == 128);
```

### 4.4. Output Geometry, Velocity Reconstruction & View Compositing Order (`M20-05`, `M20-06`)

- **Billboards (4-Corner Indexed Quad):** Bind one shared immutable 6-index `QuadIndexBuffer` (`{0, 1, 2, 2, 3, 0}` referencing **4 unique corners `0..3`**—maximizing post-transform vertex cache reuse vs legacy 6-vertex unindexed quads). Pull `pIdx = g_VFXDrawIndices[u_VFXBaseIndexOffset + SV_InstanceID]` and `corner = SV_VertexID & 3u`. Support `CameraFacing`, `AxialY` / `CustomAxis`, and `VelocityAligned` (with speed stretch). Flipbook cell UVs derive in VS from `(Frame0, Frame1, Cols, Rows)` with half-texel border clamping and blend `Sample(UV0)` / `Sample(UV1)` strictly in **scene-linear RGB space**.
- **Ribbons (`M20-05`):** `VFXRibbonBuilder` maintains bounded ring histories keyed by `(ParticleUID, InstanceGeneration)`—never dense pool indices, so slot recycling on death/spawn can never bridge two unrelated trails. Emits continuous triangle-strip index pairs into the frame index ring, computing smooth central-difference tangents, miter-clamped corner widths (`maxMiter <= 2.0 * HalfWidth` preventing acute-turn spikes or zero-area collapses), conservative AABBs, and `Stretch` (`0..1` across live strip) vs `Wrap/Tile` (world-distance UV) coordinates.
- **Mesh Particles (`M20-06`) & `VelocityPass` Motion Reconstruction:** Bind canonical `.axlemesh` 64-byte `RHIVertex3D` buffers (`RHIMeshView` submeshes with `RHIResourceLease` retention until frame completion), transforming vertices by per-particle 3D `Position`, decoded unit quaternion `QuatSnorm16`, and 3D non-uniform `ScaleXYZ` pulled from `space7`.
  - **Opaque & Alpha-Cutout Mesh Particles:** Submitted through `ForwardOpaquePass`, `GeometrySurfacePass` (depth/normals), `VelocityPass` (reconstructing `PrevWorldPos = (ParticleAgeSeconds <= FrameDeltaSeconds) ? CurrWorldPos : (CurrWorldPos - Velocity * FrameDeltaSeconds)` so newly birthed debris never causes 1-frame velocity spikes!), `RHIObjectPicker` (`ObjectID.hlsl` entity picking), and opt-in `ShadowPass`.
  - **Translucent Mesh Particles:** Sorted back-to-front per view and rendered in `VFXTranslucentPass`.
- **Two-Stage Scene Transparency Ordering (`TransparentAndRefractionPass` vs `VFXTranslucentPass`):**
  - Both passes execute in **scene-linear HDR** prior to `MSAA Resolve`, `Bloom`, `AutoExposure`, `TAA`, and `ToneMapping`, sharing the single post-opaque `OpaqueSceneColor` + `OpaqueSceneDepth` snapshot.
  - Emitters with **`SortLayer < 0`** (*Behind Scene Transparency*) execute in `VFXTranslucentPass (Pre-Transparent)` before `TransparentAndRefractionPass` so background smoke/fire is properly occluded/tinted by foreground glass meshes (refractive glass continues sampling `OpaqueSceneColor` per M15/M16 policy).
  - Emitters with **`SortLayer >= 0`** (*Default / Foreground*) execute in `VFXTranslucentPass (Post-Transparent)` after `TransparentAndRefractionPass`, ordered deterministically by `(SortLayer, SortOrder, QuantizedViewDepth, EmitterStableOrder, ParticleUID)`.
  - **Soft Particles & MSAA Policy:** Single-sample views sample `u_OpaqueSceneDepth` (`t6, space2`). When `MSAA > 1` lacks a resolved depth SRV, `VFXTranslucentPass` preserves hardware MSAA depth testing, disables soft-depth fade cleanly without sampling an active writable DSV, and records explicit view fallback diagnostic `vfx_soft_particles_disabled_msaa`.
  - **TAA & Captures:** Integrates with `GeometrySurfacePass` (`GeometrySurfaceMode::ReactiveMask`) to write motion-reactive opacity preventing TAA ghosting on sparks/smoke; `FilterCaptureWorld` honors per-emitter `IncludeInReflectionCaptures` (default `false`; frozen single-snapshot across probe faces when `true`).

---

## 5. `M20-C1` Native Indirect Foundation and `M20-C2` GPU Particle Pipeline

### 5.1. `M20-C1` — `RenderGraph` Pre-Pass Buffer Barriers & Shared Indirect Contract

To provide a rock-solid, validation-clean GPU-driven rendering foundation for both **M20 GPU Particles** and **M23 Scalable Geometry (`M23-A2` / `C23-11.2`)**:

1. **`RenderGraph::BeginPass` Buffer Barrier & `UAV -> UAV` Non-Elision Upgrade ([RenderGraph.cpp](file:///d:/WorkSpace/AxleEngine/Engine/Renderer/src/RenderGraph.cpp#L266-L278)):**
   - Extend `RenderGraph::BeginPass` to iterate `m_Passes[m_ActivePass].Buffers` alongside texture `Uses`, batching and emitting all required `RHIBufferBarrier` transitions (`ShaderResourceStorage -> ArgumentBuffer | ShaderResourceRead | VertexBuffer | IndexBuffer`, `CopyDest -> ...`) **before** `BeginRendering()` opens a dynamic rendering scope.
   - **Mandatory `UAV -> UAV` Barrier Rule:** Consecutive `Write` / `ReadWrite` (`ShaderResourceStorage -> ShaderResourceStorage`) accesses to the same buffer across passes or sequential compute dispatches (`PrepareTickCS -> SpawnCS -> UpdateAndCompactCS -> GpuSortCS`) **must never be elided** by a same-state shortcut; they must emit an explicit `nri::BufferBarrierDesc` (`SHADER_RESOURCE_STORAGE -> SHADER_RESOURCE_STORAGE`, `COMPUTE_SHADER -> COMPUTE_SHADER`) to prevent D3D12/Vulkan RAW/WAW race conditions.
2. **Graph-Validated Indirect Recording ([RHICommandBuffer.cpp](file:///d:/WorkSpace/AxleEngine/Engine/RHI/src/RHICommandBuffer.cpp#L507-L560)):**
   - Add `RHICommandBuffer::RecordDrawIndexedIndirect(const RHIBuffer& argBuffer, uint64_t argOffset, uint32_t maxDrawNum, uint32_t stride, const RHIBuffer* countBuffer, uint64_t countOffset)` that verifies `AccessValidator` registration and retains `RHIResourceLease`s **without** injecting an implicit mid-renderpass `TransitionBuffer` (which violates Vulkan 1.3 `VUID-vkCmdPipelineBarrier2-renderpass` inside `vkCmdBeginRendering`).
3. **`RHIIndirectCommandBatch` & Capability Policy:**
   - Locks `sizeof(nri::DrawIndexedDesc) == 20` (`indexNum`, `instanceNum`, `baseIndex`, `baseVertex`, `baseInstance`), `uint32_t` count-buffer ABI (`4-byte` aligned), byte-offset alignment rules, and zero-draw / max-cap clamping on D3D12 and Vulkan.
   - Exposes `RHIDeviceCapabilities::SupportsDrawIndirectCount`: when supported and enabled, executes hardware count-buffer indirect; when unsupported or force-disabled in tests, executes bounded **Fixed-Count Mode** where Compute pre-zeroes unused draw slots (`instanceNum = 0`) up to `maxDrawNum`.
   - Shipped with a standalone, VFX-independent native compute-to-indexed-indirect test fixture (`Test_RHIIndirectFoundation.cpp`) directly reusable by M23.

### 5.2. `M20-C2` — Bounded GPU Compute Simulation & Per-View GPU Sorting

Each active GPU emitter owns a `DeviceLocal` **`VFXGpuInstancePool`** (allocated up to validated emitter capacity, leased across frames in flight and retired via `DeviceEpoch` + `RHICompletionToken`):

- **Capacity Tiers:**
  - **Sorted Translucent (`AlphaBlend`, `PremultipliedAlpha`, `Multiply`):** Up to **`131,072` (`128K`)** particles per emitter (power-of-two padded GPU sort).
  - **Order-Independent (`Additive`, `AlphaCutout`):** Up to **`524,288` (`512K`)** particles per emitter (bypasses `GpuSortCS` completely).
- **VRAM Buffers per `VFXGpuInstancePool`:**
  - `StateBuffer` (`RWStructuredBuffer<VFXGpuParticleState>` — 64B persistent state)
  - `RenderBuffer` (`RWStructuredBuffer<VFXRenderParticle>` — 64B `space7` output)
  - `AliveIndicesA` & `AliveIndicesB` (`RWStructuredBuffer<uint>` ping-pong compaction lists)
  - `DeadFreeList` (`RWStructuredBuffer<uint>` initialized `[Capacity-1 .. 0]`)
  - `CountersBuffer` (`RWByteAddressBuffer` — `AliveCountCurr`, `AliveCountNext`, `DeadCount`, `SpawnRequested`, `DroppedSpawns`, `DispatchIndirectArgs[3]`).
- **Two-Phase Compute Execution & Logical-Tick Idempotence in `RenderGraph`:**
  1. **Strictly Once Per Logical Simulation Tick (`VFXSimulationPass` — View-Independent & Multi-Camera Safe):**
     - `RenderVFXSnapshot` carries queued `VFXGpuTickStep` descriptors tagged with monotonic `LogicalTickID`. `RHIVFXRuntime` records `LastExecutedLogicalTickID` on each `VFXGpuInstancePool`: when a high-FPS frame runs `0` fixed steps, when the scene is `Paused`, or when a second/third camera (`CameraPiP`, `rt://`, planar/probe capture) renders the same `RenderWorld` in one frame, `VFXSimulationPass` **skips simulation dispatches completely** so GPU particles never double-step!
     - `VFXGpuPrepareTickCS`: clamps requested spawns (rate + bursts + CPU→GPU bridge spawns) against `DeadCount`, updates `CountersBuffer` atomically, and writes `DispatchIndirect` thread-group counts for `SpawnCS` and `UpdateCS`.
     - `VFXGpuSpawnCS` (`DispatchIndirect`): pops indices from `DeadFreeList`, evaluates seeded `VFXHashPRNG` birth shapes/velocities/colors, and appends to `AliveIndicesNext`.
     - `VFXGpuUpdateAndCompactCS` (`DispatchIndirect`): integrates forces, drag, curl noise, analytical collisions, and 1D Curve/Gradient LUTs; writes live particles to `AliveIndicesNext` + `RenderBuffer` (`t0, space7`), or pushes expired indices back onto `DeadFreeList`.
  2. **Once Per `ViewContext` (`VFXViewPreparePass` — View-Local Transient Scratch):**
     - Allocates `ViewDrawIndices` (`t1, space7`), `SortKeysScratch`, and `ViewIndirectArgs` (`nri::DrawIndexedDesc`) from the view's frame-ring allocator so **Main Viewport, `CameraPiP`, and Studio Preview never overwrite each other's sort order**.
     - `VFXGpuViewCullAndKeyCS`: frustum-culls emitter bounds, projects live particles to view depth, and writes `uint2(FloatFlipBackToFrontDepth32, ParticleUID32)` pairs (padding unused power-of-two tail slots up to $2^k \le 131{,}072$ with sentinel key `0xFFFFFFFFu`).
     - `VFXGpuSortCS`: executes **Shared-Memory (`groupshared`) Tiled Bitonic Sort** over `uint2` `(Key32, ParticleIdx32)` for order-dependent alpha emitters (merging $k \le 10$ inner stages in LDS to cut global dispatches by ~4x, guaranteeing 100% deterministic SM 6.0 tie-breaking with zero subgroup/wave-size divergence across D3D12 and Vulkan); skipped completely for `Additive` / `AlphaCutout`.
     - `VFXGpuEmitIndirectArgsCS`: writes exact `nri::DrawIndexedDesc` (`indexNum = 6` or `mesh.IndexCount`, `instanceNum = VisibleCount`, `baseInstance = 0`) into `ViewIndirectArgs`, transitioned by `RenderGraph::BeginPass` to `ArgumentBuffer` before `VFXTranslucentPass::RecordDrawIndexedIndirect`.
- **Zero Synchronous Readback:** Shipping frames never stall CPU on GPU counters. Optional Editor/Benchmark telemetry copies `CountersBuffer` into a 3-slot `Readback` ring buffer read asynchronously after fence completion.

### 5.3. Effective Route Resolution Matrix

| Backend & Requested Mode | Supported Capabilities | Effective Route & Unsupported Fallback Policy |
| :--- | :--- | :--- |
| **D3D12 / Vulkan · `CPU` (or `Auto` with Jolt / `SceneEventBus` / Ribbon)** | Full CPU modules, Jolt 64-layer collision, authoritative gameplay events, Billboard + Ribbon + Indexed Mesh (Opaque/Cutout/Translucent), Flat `Material` & M16 `MaterialGraph`. | **`Native_CPU_VertexPull`**. Zero silent feature drops. |
| **D3D12 / Vulkan · `GPU` (or `Auto` cosmetic high-density)** | Bounded rate/burst/CPU-bridge spawn, Point/Sphere/Box/Cone emission, velocity/accel/drag/curl-noise, 1D Curve/Gradient LUTs, analytical/depth collision, Flipbook, Additive & Sorted Alpha Billboards (plus GPU Mesh instancing where compatible), Flat `Material` & M16 `MaterialGraph`, indirect submission. | **`Native_GPU_ComputeIndirect`**. If `Auto` requests a CPU-only feature (e.g., Jolt raycast), routes cleanly to `Native_CPU_VertexPull` with info diagnostic; if `GPU` is explicitly required and capability/compile fails, emits error diagnostic and produces zero draws (or retains prior ready generation on live edit). |
| **OpenGL 4.5 · Compatibility** | Declared CPU Billboard tier (`GLVFXCompatibilityAdapter`: Constant/Range/Curve/Gradient, Point/Sphere/Box/Cone, CPU sort, Alpha/Premultiplied/Additive/Multiply/Cutout flat materials, soft-depth FBO copy). | **`OpenGL_CPU_BillboardCompat`**. `GPU`-only emitters, Ribbons, Mesh Particles, or `MaterialGraph` shaders emit explicit `VFX_ROUTE_UNSUPPORTED_OPENGL` diagnostics (auto-downgrading `Auto` emitters only when authoring semantics match). |

---

## 6. `M20-C3` Visual Effect Graph, `VFXProgramIR` and Hybrid Async Compiler

### 6.1. Unified Intermediate Representation (`VFXProgramIR`)

Both **Module Stack** authoring and **Visual Effect Graph** authoring compile into one strongly typed, pure-CPU **`VFXProgramIR`**:
- **Four Execution Contexts per Emitter:** `SpawnContext` (rate, bursts, distance, event reception) → `InitializeContext` (position, velocity, size, color, lifetime, custom float channels) → `UpdateContext` (forces, noise, curves, collision, kill conditions, event emission) → `OutputContext` (`BillboardOutput`, `RibbonOutput`, `MeshOutput` + `MaterialRef` & `Particle*` channel bindings).
- **Typed Expression Subgraphs:** Acyclic data-flow nodes (`Constant`, `ExposedParam`, `Add`, `Sub`, `Mul`, `Div`, `Lerp`, `Clamp`, `Sin/Cos`, `Dot/Cross/Normalize`, `SampleCurve`, `SampleGradient`, `CurlNoise3D`, `ParticleAge`, `ParticleRandom`, `EmitterTransform`, `VectorSplit/Combine`).
- **Static Validation:** Rejects type mismatches, expression cycles, invalid cross-stage reads (e.g., reading `Age` in `SpawnContext` before particle birth), cyclic sub-emitter links, and route violations (`JoltRaycast` inside `GPU`-pinned emitter), reporting exact `(Revision, EmitterId, NodeId, PinId, DiagnosticCode)`.

### 6.2. Two-Tier Hybrid Execution Lowering & Async Publication

1. **CPU Target (`VFXBytecodeVM`):**
   - Lowers `VFXProgramIR` into a flat `std::vector<VFXOp>` with liveness-allocated SoA register lanes executed across `enkiTS` worker threads on pre-allocated `thread_local VFXEvalScratch` buffers (`< 0.5 ms` compile time, `0` steady-state heap allocations).
2. **GPU Fast-Path (`VFXGpuUberCS` — `0 ms` Recompile):**
   - When an emitter's `VFXProgramIR` uses standard parametric modules and 1D Curve/Gradient LUTs without custom arbitrary expression wiring, `VFXEffectCompiler` packs `VFXGpuUberParams` + LUT rows directly—tweak sliders, colors, and curves update live at 60+ FPS with **zero DXC invocation**.
3. **GPU Custom Expression Path (`VFXGpuCustomGraphCS` — Async DXC Worker):**
   - When an emitter wires custom math/expression DAGs in `Graph` Mode, `VFXHlslGenerator` emits clean SM 6.0 HLSL (`Spawn` & `Update` functions injected into `VFXComputeTemplate.hlsl`) keyed by canonical structural hash (`GraphPosition` excluded).
   - `VFXCompileQueue` compiles DXIL / SPIR-V asynchronously on background workers. A candidate `VFXReadyGeneration` publishes **only** if its `(AssetUUID, SemanticRevision, DeviceEpoch)` is still current; native PSO/layout finalization executes on the RHI owner thread.
   - Stale jobs are discarded; compile errors surface on the offending node in `VFXStudioPanel` while **retaining the last valid ready generation** in both Preview and Scene. Closing `VFXStudioPanel` cancels/invalidates pending preview publications immediately.
   - Deterministic structural shader hashes + generated HLSL/bytecode descriptors export directly to **M21-B3 Offline Shader Prewarm** and `.axlepak` packaging.

---

## 7. Scalability, Pooling and Observability (`M20-10`)

- **Conservative Bounds & View Culling:** Every emitter declares conservative local bounds (`MinAABB`, `MaxAABB` + max particle size padding), transformed to world space per tick. Frustum and `MaxDrawDistance` culling skip view extraction and per-view GPU sorting/submission cleanly.
- **`VFXSignificanceTier` (Ready for M22 Logic LOD):**
  - `AuthoritativeGameplay` emitters continue fixed-step simulation offscreen within their event/collision budgets so gameplay events never depend on camera angle.
  - `Cosmetic` emitters classify by `CameraDirector` distance and visibility into `High` (60Hz, 1.0x spawn), `Medium` (30Hz, 0.75x spawn), `Low` (15Hz, 0.4x spawn), and `CulledOffscreen` (`PauseAndHold` or `SleepAfterDrain`, with deterministic clock/ribbon-break handling on camera return).
- **Transient Instance Pooling (`VFXInstancePool`):** Short-lived one-shot effects (`SpawnEffectAtTransform` / `SpawnEffectAtSocket`, e.g., bullet impacts, footsteps, explosions) recycle pre-allocated CPU/GPU pools keyed by `AssetUUID`. Recycling increments `Generation` on `VFXInstanceHandle` so stale gameplay handles fail safely (`false` / no-op), and enforces scene-wide active instance priorities (`Priority DESC, Distance ASC`) when budgets are saturated.
- **Unified Telemetry (`VFXRuntimeTelemetry`):** Surfaced identically in `VFXStudioPanel` (`Diagnostics` mode & viewport overlay) and Scene/Runtime debug telemetry: `RequestedRoute`, `EffectiveRoute`, `FallbackOrFailureReason`, `ActiveInstances`, `PooledIdleInstances`, `CulledInstances`, `AliveParticles`, `SpawnedThisTick`, `DroppedSpawns`, `CollisionQueriesUsed`, `DroppedCollisionQueries`, `EventsDispatched`, `DroppedEvents`, `CpuTickMicroseconds`, `GpuSimMicroseconds`, `GpuSortMicroseconds`, `GpuRenderMicroseconds`, `CpuPoolBytes`, and `GpuPoolBytes` (`cpuSteadyStateAllocs == 0`).

---

## 8. Critical Architectural Invariants

1. **Pure-CPU `Axle::VFX` Lock:** `Engine/VFX` never includes or links `Renderer`, `RHI`, `glad`, `Scene`, `Physics`, `UI`, or `<imgui.h>`; enforced by `scripts/check_architecture.py` and `AxleVFXCoreTests`.
2. **Zero Legacy Format or Split-Brain Remnants:** Zero `.axle_vfx`, `.vfx`, hex inline strings, `SyncPrimary()`, `ParticleMaterialAdapter`, or floating `m_ShowVFXEditor` code paths remain in `Engine/`, `Editor/`, or `Runtime/`.
3. **Zero `ParticlePool` Extraction Copies & Zero Steady-State Heap Allocations:** Steady-state fixed ticks and `SceneExtraction` perform `0` `ParticlePool` deep copies and `0` heap allocations after warm-up across both CPU and GPU emitters.
4. **Zero Mid-RenderPass Buffer Barriers:** All compute-to-indirect and compute-to-SRV buffer transitions execute in `RenderGraph::BeginPass` outside `BeginRendering()`, producing `0` D3D12/Vulkan validation errors across overlapping frames in flight.
5. **View-Isolated Sorting & Multi-Camera Safety:** GPU and CPU depth sorting write exclusively to per-`ViewContext` transient index buffers; simultaneous Scene Viewport, `CameraPiP`, `rt://`, and `VFXStudioPanel` Preview renders never corrupt each other.
6. **Zero Synchronous GPU Readback in Shipping Paths:** GPU particle dispatch and `DrawIndexedIndirect` consume GPU-resident buffers directly; `AXLE_SCRIPT_ABI_VERSION = 5` remains preserved end-to-end.
