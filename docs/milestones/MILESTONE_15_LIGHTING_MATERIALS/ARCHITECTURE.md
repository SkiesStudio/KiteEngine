# Milestone 15 — Lighting and Material Fidelity Architecture

**Status:** `HOLD — authoritative technical contract; this document does not claim implementation completion.`
**Companion execution plan:** [PLAN.md](PLAN.md)

**M14 prerequisite source boundary:** `19ac2a1`; this document remains an M15 target contract and does not claim M15 implementation.

This architecture separates stable core lighting from opt-in and experimental features. It defines data ownership, pass dependencies, resource lifetime, fallbacks and evidence required for promotion.

## 0. Milestone hierarchy

```text
M15 Lighting and Material Fidelity
  └─ Phase 45 Lighting and Material Fidelity
      ├─ U0 Baseline and existing lighting
      ├─ U1 Direct BRDF fidelity
      ├─ U2 Dynamic environment
      ├─ U3 Screen-space infrastructure
      ├─ U4 Occlusion
      ├─ U5 Reflections and area lights
      ├─ U6 Atmosphere
      ├─ U7 Experimental DDGI
      ├─ U8 Post and temporal
      ├─ U9 Advanced materials
      ├─ U10 Authoring and pre-refactor baseline acceptance
      └─ U11 Architecture refactor, frame pipelining and transient aliasing
          └─ each Unit contains independently buildable/checkable SubUnits
              └─ high-risk SubUnits contain focused WorkItems with their own evidence
```

The architecture owns the Unit contracts. [PLAN.md](PLAN.md) owns the tickable SubUnit and WorkItem checklist/evidence. A WorkItem cannot bypass its SubUnit dependency; a SubUnit cannot bypass its Unit dependency or promote a later Phase.

## 1. Product boundaries

### Core production path

- Forward+ PBR with correct material inputs and smooth shading.
- HDR environment/direct lighting and shadows.
- Defined depth/normal/surface targets.
- GTAO/contact shadows with explicit composition policy.
- Hi-Z and material-aware raster SSR.
- Authored/dynamic local reflection captures with prefilter and blending.
- Planar reflection through an isolated mirrored capture view and explicit raster fallback.
- Stable exposure, bloom and TAA.

### Opt-in extensions

- LTC rectangle/disk lights.
- Froxel volumetric fog.
- Screen-space SSS.
- Advanced sheen/absorption/dispersion.

### Experimental/optional high-end extensions

- DDGI probe lighting.
- Hardware/software ray-traced reflections and GI.

An opt-in or experimental feature cannot silently change the core fallback image when disabled or unsupported.

## 2. Layer ownership

```text
Asset / Material Graph / Editor authoring
        ↓ serialization and current-format codecs
Scene ECS components and immutable RenderWorld snapshot
        ↓ extraction and resource resolution
Material and surface contract
        ↓ GPU constants, textures, depth/normal/motion targets
RHI resources, descriptor generations and RenderGraph
        ↓ explicit transitions and pass recording
Lighting and reflection passes
        ↓ HDR linear scene color
Post/temporal pipeline
        ↓ tonemapping and output
Editor/Runtime presentation
```

Rules:

- ECS state is never read directly while GPU commands are recorded; `RenderWorld` is immutable for a view.
- Native RHI generations are published transactionally and retained through submission completion.
- A descriptor set is immutable after it is bound in a submission.
- RenderGraph declarations enumerate every actual read/write; raw binding code cannot introduce undeclared dependencies.
- A view context owns target generation, completion, temporal histories, jitter, exposure and capture state.
- Failure retains a valid last-good generation or selects a named fallback; it never presents an uninitialized resource as success.

## 3A. Current code topology (verified source map)

The following map describes the code that exists today. It is a topology map, not a completion claim.

```mermaid
flowchart LR
    E["Scene ECS / Components.hpp"] --> X["SceneExtraction.cpp"]
    X --> W["RenderWorld snapshot"]
    W --> R["RHISceneRenderer::RenderWorldView"]
    R --> G["RenderGraph: logical uses + ordering"]
    R --> F["RHIFrameContext / RHICommandBuffer"]
    G --> F
    F --> D["RHIDevice::Submit"]
    D --> N["NRI backend: D3D12 / Vulkan / OpenGL fallback"]
    R --> T["RHIViewTargets generation"]
    T --> F
    R --> M["RHIMaterial + material descriptors"]
    M --> F
```

The ownership direction is one-way during a frame: ECS is extracted into an immutable `RenderWorld`; the renderer resolves materials, targets and passes; RHI records and submits native work. `RenderGraph` borrows resources and declares transitions, but it does not allocate them.

### Renderer and RHI class relationships

```mermaid
classDiagram
    class Scene {
      +ExtractRenderWorld()
    }
    class RenderWorld {
      +RenderCamera Camera
      +vector~RenderMeshInstance~ Meshes
      +vector~RenderReflectionProbe~ ReflectionProbes
      +optional~RenderDDGIProbeGrid~ DDGIProbeGrid
      +uint64 SceneRevision
    }
    class RHISceneRenderer {
      +Init(RHIDevice&)
      +RenderScene(...)
      +RenderWorldView(RenderWorld,...)
      +SetIBLMaps(...)
      +GetOpaqueNormalTarget()
      -ViewContext m_ViewContext
      -RenderPassScheduler m_PassScheduler
      -weak_ptr<RHIViewTargets> m_ActiveViewTargets
      -RHIDevice* m_Device
      -many pass pipelines and descriptor pools
    }
    class RenderGraph {
      +Import(name, nativeTexture)
      +AddPass(name, uses)
      +Compile()
      +BeginPass(name, commandBuffer)
    }
    class RHIDevice {
      +Init(desc)
      +Submit(...)
      +WaitForCompletion(token)
      +GetResources()
      +GetGraphicsQueue()
    }
    class RHIFrameContext {
      +Begin()
      +GetCommands()
      +WriteUniform(...)
      +Submit()
    }
    class RHICommandBuffer {
      +Begin()/End()
      +TransitionTexture(...)
      +SetPipeline(...)
      +SetRootDescriptor(...)
      +Draw()/Dispatch()
      +KeepAlive(lease)
    }
    class RHIViewTargets {
      +Configure(desc)
      +Get(slot)
      +GetHiZ(level)
    }
    class RHITexture {
      +Init(desc)
      +GetSRV()/GetRTV()/GetUAV()
      +RetainGeneration()
    }
    class RHIDescriptorPool {
      +AllocateDescriptorSet(layout)
      +UpdateTexture(...)
      +Bind(commandBuffer)
    }
    class RHIPipelineLayout
    class RHIPipelineCache
    class Material
    class MaterialComponent
    class RHIMaterial
    class RenderMaterialData

    Scene --> RenderWorld : extracts immutable snapshot
    RenderWorld *-- RenderMaterialData
    RenderWorld *-- RenderReflectionProbe
    MaterialComponent --> Material : authoring asset
    MaterialComponent --> RHIMaterial : SyncToRHI()
    RenderMaterialData --> Material : shared asset view
    RenderMaterialData --> RHIMaterial : runtime GPU material
    RHISceneRenderer --> RenderWorld : consumes
    RHISceneRenderer --> RenderGraph : builds pass journal
    RHISceneRenderer --> RHIFrameContext : records one view
    RHISceneRenderer --> RHIViewTargets : selects generation
    RHISceneRenderer --> RHIMaterial : BuildConstants()
    RHISceneRenderer --> RHIPipelineLayout
    RHISceneRenderer --> RHIPipelineCache
    RHIFrameContext *-- RHICommandBuffer
    RHIFrameContext --> RHIDevice : completion token
    RHICommandBuffer --> RHITexture : transitions/copies/binds
    RHICommandBuffer --> RHIDescriptorPool : descriptor binding
    RHIViewTargets *-- RHITexture : owns target generation
    RHITexture --> RHIDevice : resource service / lease
    RHIDescriptorPool --> RHIDevice : native descriptors
    RHIPipelineLayout --> RHIDevice : native pipeline layout
    RHIPipelineCache --> RHIDevice : native pipelines
    RenderGraph --> RHICommandBuffer : BeginPass applies barriers
```

The important boundary is that `RHISceneRenderer` is currently both the pass scheduler and the owner of nearly every pass resource: ForwardPBR, sky, GTAO, SSR, Hi-Z, fog, bloom, exposure, DDGI, TAA, tone mapping and FXAA. This is functional, but it is a large orchestration object rather than a set of independent pass modules.

### Material data path

```mermaid
sequenceDiagram
    participant Inspector as Editor / Inspector
    participant Asset as Material asset
    participant Comp as MaterialComponent
    participant Snap as RenderWorld::RenderMaterialData
    participant RHI as RHI::RHIMaterial
    participant Draw as RHISceneRenderer draw
    participant GPU as ForwardPBR.hlsl

    Inspector->>Asset: edit PBR / texture / advanced fields
    Asset->>Comp: SyncFromAsset()
    Comp->>RHI: SyncToRHI()
    Comp->>Snap: SceneExtraction copies asset + runtime handles
    Snap->>Draw: resolve built-in or custom material path
    Draw->>RHI: BuildConstants() + texture slots
    Draw->>GPU: root constants + material CB + descriptor set
```

There are four material representations in the current path: serialized `Material`, component-local mirrors, snapshot `RenderMaterialData`, and GPU-facing `RHIMaterial`. This gives the editor and renderer clear responsibilities, but currently clones `Material` snapshots per entity per frame, triggers redundant `UpdateWorldTransforms()` passes that unconditionally bump `SceneData::m_TransformRevision` even when no entity moved (causing false `SceneRevisionChanged` cache misses every frame in dynamic reflection probe and planar reflection captures), and routes built-in (`ForwardPBR.hlsl`) and graph (`MaterialSurface.hlsl`) lighting through separate duplicated shader loops. Under `U11` (`S11.1`), snapshot extraction switches to revision/generation-tracked immutable handles (zero per-frame cloning for unchanged materials), separates a true dirty-only transform/content revision (`EffectiveTransformRevision`) from legacy monotonic call counters so static scenes hit probe and planar capture caches at zero recaptures/frame, and unifies built-in and Material Graph surface evaluators onto one canonical HLSL lighting kernel (`SurfaceLightingCommon.hlsli`) so feature behavior cannot diverge.

### Frame pass and resource flow

```mermaid
flowchart TD
    A["Shadow / environment preparation"] --> B["OpaqueAndSky"]
    B --> C["SurfaceNormal (if enabled)"]
    C --> D["Transparent / particles"]
    D --> E["Resolve MSAA"]
    E --> F["DDGI copy/update (experimental)"]
    F --> G["GTAOCopy -> GTAOCompute -> GTAOApply"]
    G --> H["SSRCopy"]
    H --> I0["HiZ0"]
    I0 --> I1["HiZ1 ... HiZ7"]
    I1 --> J["PlanarReflectionCapture -> PlanarReflectionResolve"]
    J --> K["SSRCompute -> SSRApply"]
    K --> L["FogCopy -> FogInject -> FogIntegrate -> FogApply"]
    L --> M["Bloom copy/down/up/apply"]
    M --> N["AutoExposure"]
    N --> O["TAA resolve/copy"]
    O --> P["ToneMapping"]
    P --> Q["FXAA"]
    Q --> R["Export / presentation target"]
    Z["RHIViewTargets: color, depth, normal, storage, HiZ, planar, history, AO, froxels, bloom, exposure, DDGI"] -. feeds .-> B
    Z -. feeds .-> G
    Z -. feeds .-> J
    Z -. feeds .-> L
    Z -. feeds .-> O
```

The pass names above are the current `RHISceneRendererPasses.cpp` scheduler groups. The graph validates declared texture uses and invokes RHI transitions, while the actual draw/dispatch and descriptor updates are still recorded directly by `RHISceneRenderer`.

### Current architectural assessment

**Sound foundations:** immutable scene extraction, explicit target generations, resource leases/completion tokens, a RenderGraph barrier journal, separate high-level asset and GPU material types, and a single RHI abstraction over native queues/resources.

**Structural risks:** `RHISceneRenderer` is a god-object; material state is duplicated across asset/component/snapshot/RHI forms; built-in ForwardPBR and custom graph materials can diverge in surface outputs; `ScreenNormal` is a separate producer and must stay consistent with deformed/custom geometry; RenderGraph declarations and raw command recording are two places where pass dependencies can drift; dynamic reflection capture and full DDGI feedback are not represented as independent renderer services yet.

**Interpretation:** the current architecture is a valid RHI-primary forward renderer, but it is not yet a fully modular material/lighting framework. The next clean refactor should extract pass objects around a shared `ViewContext` and a canonical `ResolvedSurface` contract, while retaining `RHIDevice`, `RHIFrameContext`, resource leases and `RHIViewTargets` as the lower-level ownership boundary.

### 3B. Target modular pass architecture & progressive extraction

To eliminate the monolithic callback adapter debt in `RHISceneRendererPasses.cpp` and direct `renderer.m_*` field access across `Engine/Scene/src/Passes/*`, M15 establishes a progressive extraction architecture that strictly respects `scripts/architecture_rules.json` module layering:

1. **Module Layering Constraint (`architecture_rules.json`)**:
   - `Engine/Renderer` (`Level2_Resources_Visuals`) links `Core`, `Platform`, `RHI`, and `glad` only; it **must not** include or depend on `Engine/Scene` (`Level3_Scene_Simulation`), `RenderService`, `CustomMaterialProgram`, `RHILocalShadows`, `RHICascadedShadows`, `RHIMeshRegistry`, `RHIEnvironment`, `MaterialTextureCache`, `RHIParticleRenderer`, `RHIPhysicsDebugRenderer`, or `PhysicsScene`.
   - Therefore, shared pass/graph/transient abstractions (`IRenderPass`, `RenderPassScheduler`, `RenderGraph`, `RenderTransientGraph`, `RenderTransientFrame`, `ViewContext`, `RenderContracts`) live in `Engine/Renderer`, while `Scene`-dependent pass implementations and draw-list/shadow/particle/capture modules live under `Engine/Scene` (e.g., `Engine/Scene/src/Passes/` or `Engine/Scene/include/Kite/Passes/` + `Engine/Scene/src/`). Pure RHI/Renderer passes with zero `Scene` dependencies may live under `Engine/Renderer` (`include/Kite/Passes/` and `src/Passes/`).
2. **Dedicated Stateful Pass Modules**: Each render pass is authored as a standalone stateful C++ class implementing `Kite::IRenderPass` and owning its own shaders, pipeline layouts, PSOs, samplers, constant buffers, and pass descriptor allocations (eliminating `friend class` declarations on `RHISceneRenderer` and borrowed `PassRecordOps` adapters).
3. **Standard Pass Lifecycle**:
   - `Configure(context)`: Evaluates feature flags and device capabilities; returns `Supported`, `Disabled`, `Fallback`, or `Failed`.
   - `Declare(graph)`: Strictly declares all physical texture, buffer, and descriptor reads/writes into `RenderGraph` (and transient intervals into `RenderTransientGraph` once migrated in `U11-D`).
   - `Prepare(context)`: Updates pass-specific uniform buffers, push constants, and per-frame ring/linear descriptor sets.
   - `Record(context)`: Binds pipeline state and dispatches draw/compute commands.
   - `Finalize(context, result)`: Reports timing and diagnostics to `RenderDiagnostics`.
4. **Progressive Rollout Schedule across M15 Packages**:
   - `P3 (Occlusion)` $\rightarrow$ `GTAOPass`
   - `P4 (Hi-Z Foundation)` $\rightarrow$ `HiZGenerationPass`
   - `P6 (Reflections)` $\rightarrow$ `ScreenSpaceReflectionPass`
   - `S5.8 (Planar Reflection)` $\rightarrow$ `PlanarReflectionPass` with an isolated capture `ViewContext`
   - `P8 (Post & Temporal)` $\rightarrow$ `PostProcessPass` (exposure, bloom, TAA, tonemapping, FXAA)
   - `P9 (Atmosphere)` $\rightarrow$ `FroxelFogPass`
   - `U9 (Advanced Materials)` $\rightarrow$ `SubsurfaceScatteringPass`
   - `U7 (Experimental GI)` $\rightarrow$ `DDGIPass`
   - `U5 (Dynamic Probes)` $\rightarrow$ `ReflectionCapturePass`
   - `U0/U1/U11 Core Extraction` $\rightarrow$ `ShadowPass`, `GeometrySurfacePass` (`SurfaceNormals`, `MotionVectors`, `ReactiveMask`), `ForwardOpaquePass`, `TransparentAndRefractionPass`, `SkyboxAndResolvePass` (`ParticlesAndResolve`, `PhysicsDebugOverlay`, `Export`), `SceneDrawListBuilder`, and `CustomProgramCache`.
5. **Renderer Role Transition**: `RHISceneRenderer` transitions into a lightweight facade (preserving the `RenderService` boundary for `Editor`, `Runtime`, and `UI`) that instantiates and registers these stateful passes into `RenderPassScheduler` during initialization and executes `m_PassScheduler.Execute(context)` per view.

### 3C. Scope boundaries across M15, M16 and M23

U3-09.1–10.2 implementation checkpoint: the initial pass contracts and graph declarations exist under `Engine/Scene/src/Passes`, where `RHISceneRenderer` currently owns their pipelines/descriptors through 9 `friend class` declarations and `RHISceneRendererPasses.cpp` invokes them via `CallbackRenderPass` lambdas and `PassRecordOps`. Completing stateful ownership and removing those adapters belongs to `U11` (`S11.2`, checkpoints `U11-B1`..`U11-B5`), not an already-completed tree claim.

**U11 completion boundary (Phase 45.19 — 15-Checkpoint Zero-Debt Refactor):** Once `U10` closes feature fidelity and freezes the pre-refactor 1080p/1440p baseline, `U11` eliminates remaining M15 structural and CPU/GPU pipeline debt across 5 batches / 15 sequential checkpoints prior to M16:
- **Contracts, Unified Kernel & Zero-Clone Extraction (`U11-A1`..`U11-A4` / `S11.1`):**
  - Splits test-only CPU reference math oracles out of `RenderContracts` into a test-support target while keeping runtime ABI/policy (`VertexLayoutContract`, `ConstantBufferContract`, `TextureSlotContract`, `ColorSpaceContract`, `DepthClipContract`, `SurfaceBlendContract`, `CapabilityContract`, `ViewTargetContract`) in `KiteRenderer` (`U11-A1`);
  - Unifies built-in `ForwardPBR.hlsl` and graph `MaterialSurface.hlsl` onto one shared HLSL lighting kernel (`SurfaceLightingCommon.hlsli`) across all material entry points without runtime graph synthesis overhead for built-in materials (`U11-A2`);
  - Replaces per-frame `Material` snapshot cloning (`SceneExtraction.cpp`), whole-`RenderWorld` redundant vector copies (`RenderService.cpp`), and byte-by-byte shader hashing (`CustomProgramCache::ComputeFingerprint`) with revision-tracked immutable GPU material handles and mtime/revision-cached programs, preserving live reload and OpenGL compatibility (`U11-A3`);
  - Eliminates duplicate per-frame `UpdateWorldTransforms()` passes between `EditorLayer::OnUpdate` and `SceneExtraction`, and introduces dirty-only `EffectiveTransformRevision` (separated from legacy monotonic call-counter `GetTransformRevision()` expectations) consumed by `ComputeDynamicCaptureDomainStamps` and `ComputePlanarCaptureDomainStamps` so idle scenes incur `0` spurious recaptures/frame (`U11-A4`).
- **Complete Stateful `IRenderPass` Extraction, Culling & Sort (`U11-B1`..`U11-B5` / `S11.2`):**
  - Moves shaders, pipeline layouts, PSOs, samplers, and descriptors out of `RHISceneRenderer` into all 9 secondary `Passes::*` modules in two risk-ordered groups (`U11-B1`: `HiZGenerationPass`, `GTAOPass`, `ScreenSpaceReflectionPass`, `PlanarReflectionPass`, `ReflectionCapturePass`; `U11-B2`: `SubsurfaceScatteringPass`, `FroxelFogPass`, `DDGIPass`, `PostProcessPass`), removing per-frame `m_TAADescriptorPool.Init` and deleting all 9 `friend class` declarations from `RHISceneRenderer.hpp`;
  - Extracts core rendering into standalone stateful modules under `Engine/Scene` in two steps (`U11-B3`: `CustomProgramCache`, `SceneDrawListBuilder`, `ShadowPass`, `GeometrySurfacePass` covering `SurfaceNormals`, `MotionVectors`, `ReactiveMask`; `U11-B4`: `ForwardOpaquePass`, `TransparentAndRefractionPass`, `SkyboxAndResolvePass` covering `ParticlesAndResolve`, `PhysicsDebugOverlay`, `Export`, plus environment/capture coordinators), dissolving all `RecordFramePasses` `CallbackRenderPass` lambdas and retiring `PassRecordOps.hpp`;
  - Adds main-view camera frustum culling (without dropping off-screen shadow/probe/planar casters in sub-passes), opaque PSO/shader/material/mesh draw sorting (preserving transparent ordering), and instancing-ready batching (`U11-B5`), verified for `Main`/`Preview`/capture isolation and D3D12/Vulkan/OpenGL parity.
- **Per-Frame Descriptor Rings & Multi-Frame-in-Flight Sync (`U11-C1`..`U11-C3` / `S11.3`):**
  - Replaces in-place descriptor mutation and mid-frame whole-pool resets with frame-token-indexed linear/ring descriptor arenas (`U11-C1`);
  - Removes unconditional `device.WaitIdle()` from `RHISwapChain::BeginFrame()` and `PublishPlanarScratchCopy` (moving planar publication to completion-token sync + multi-frame/double-buffered scratch targets), generalizes `RHIFrameContext` / `ViewContext` and GPU timestamp slots to `N >= 2` overlapping frames in flight, and removes redundant `WaitForDeviceToken` CPU barriers while retaining explicit idle only on resize/shutdown teardown (`U11-C2`);
  - Validates clean multi-frame lifetimes across rapid resize/minimize, `DeviceEpoch` reinit, capture interleaving, and live material/shader reload (`U11-C3`).
- **Cached `RenderTransientGraph` Aliasing & Copy Elimination (`U11-D1`..`U11-D2` / `S11.4`):**
  - Adds `UAV` support to `RHITransientView`, extends `RenderTransientFrame::AliasClassSupported` to validated HDR (`RGBA16_FLOAT`), compute-storage, and depth/stencil classes with native alias barriers, and caches compiled plans + placed allocations per `RHIViewTargetDesc` generation with conservative fallback if `ProbeAliasing()` is unsupported (`U11-D1`);
  - Migrates short-lived intermediate targets (`Bloom*`, `SSRColor*`, `ScreenStorage`, `SubsurfaceTemp`, `OpaqueColor/Depth`, eligible post intermediates) incrementally off the fixed 52-slot `RHIViewTarget` table onto cached transient/ping-pong targets (keeping persistent temporal histories in `RHIViewTargets`) and eliminates redundant full-resolution `CopyTexture` passes, including Vulkan `fog_copy`/`fog_apply` overhead (`U11-D2`).
- **Post-Refactor A/B Scorecard & Zero-Debt M15 Closure (`U11-E` / `S11.5`):**
  - Re-measures 1080p/1440p offscreen and live `RenderService::RenderView(Scene&)` / Editor `M15_Showcase` A/B deltas vs U10, re-verifies parity, visuals, and 1,000-frame soak, and closes M15 via frozen-source independent Codex review and separate-context rechecks.

### 3D. U11 Target Pipelining & Resource Ownership Topology

```text
Live Scene ECS (single UpdateWorldTransforms + dirty-only EffectiveTransformRevision)
        ↓ immutable borrow + revision-tracked GPU material handles (0 per-frame clones)
RenderService (ViewRequest / ViewTargetContract)
        ↓ RenderPassScheduler (N >= 2 in-flight frames, frame-token ring descriptors)
    ┌───┴────────────────────────────────────────────────────────────────────────┐
    │ Core & Secondary Stateful IRenderPass Modules (Engine/Scene, 0 friends)    │
    │  ShadowPass · GeometrySurfacePass (Normal/Motion/Reactive) · GTAOPass      │
    │  HiZGenerationPass · ForwardOpaquePass · SubsurfaceScatteringPass          │
    │  ScreenSpaceReflectionPass · PlanarReflectionPass · FroxelFogPass          │
    │  DDGIPass · TransparentAndRefractionPass · SkyboxAndResolvePass            │
    │  PostProcessPass · ReflectionCapturePass · PhysicsDebugOverlay · Export    │
    └───────────────────────────┬──────────────────────────┬─────────────────────┘
                                ↓                          ↓
             Persistent Histories (RHIViewTargets)   Cached Transient Aliases
             (History0/1, FroxelHistory0/1,           (RenderTransientGraph /
              Exposure, DDGI, Planar/Probe cache)      RenderTransientFrame UAV/HDR/Depth)
                                └───────────┬──────────────┘
                                            ↓ completion tokens (no BeginFrame WaitIdle)
                               RHISwapChain / Presentation
```

To prevent scope creep and maintain milestone focus, technical responsibilities are split as follows:

- **Modular IRenderPass Extraction**: 100% owned by M15 through progressive pass replacement.
- **Hi-Z Depth Reduction**: 100% owned by M15 (U5/S5.1) for hierarchical SSR raymarching; reusable by M23 for GPU occlusion culling.
- **Denoising Strategy**:
  - *M15:* Pass-local filtering (Bilateral filter for GTAO, Roughness cone filtering for SSR, Variance clipping for TAA).
  - *M16:* Unified spatiotemporal denoising framework (SVGF) for RT shadows/reflections.
- **Clustered / Tiled Light Culling**:
  - Formally assigned to **Milestone 23** to align with GPU-driven geometry culling and high-throughput scalability ($100{,}000+$ instances, hundreds of dynamic lights).
  - M15 focuses strictly on lighting fidelity with bounded active light capacity managed by `LightingService`.
- **Bindless Material Graph**:
  - *M15:* RHI `Tier2Bindless` heap resource management and canonical surface parameter packing.
  - *M23:* Complete dynamic HLSL bindless array indexing (`g_Textures[index]`) to support GPU-driven indirect draw execution (`ExecuteIndirect` / Mesh Shaders).

## 4. Canonical material/surface contract

Every opaque material resolves these values in documented units/color space:

```text
BaseColor (linear), Metallic, Roughness
ShadingNormal, GeometricNormal, Tangent + handedness
AO, Emission, Clearcoat, Anisotropy, Sheen
Subsurface profile, Absorption, IOR/Dispersion
Reflection flags, material validity and motion data
```

The same resolved values are available to ForwardPBR, surface preparation, GTAO/contact, SSR, reflection resolve, fog/transparent policy, Material Graph, Preview and Runtime.

Normal rules:

- Vertex normals use inverse-transpose/cofactor transformation and smooth interpolation.
- Tangent normal maps use documented channel/handedness conventions.
- `ScreenNormal` is a producer output, never an assumed allocation.
- Background pixels carry a validity marker.
- Custom/deformed materials either produce the same surface contract or declare a supported fallback.

## 5. Resource and view-generation contract

A view generation may contain color/depth, opaque copies, `ScreenNormal`, motion/roughness/F0 validity, Hi-Z, GTAO/contact, HDR/bloom/exposure and temporal histories.

1. Resolve feature settings before allocation.
2. Allocate a complete candidate generation.
3. Validate views, formats, sample counts and usages.
4. Publish only after all resources are valid.
5. Declare all graph uses and compile before recording.
6. Retire old generations after completion.
7. Reset state on resize, view switch, camera cut, scene/material generation change, feature/format change and device epoch change.

## 6. Logical pass graph

```text
Shadow/environment/probe preparation
        ↓
Opaque depth + color + surface normal + material validity
        ↓
GTAO/contact visibility       Hi-Z depth pyramid
        ↓                              ↓
Forward+ direct/IBL lighting → SSR trace and reflection resolve
        ↓                              ↓
Local probe/sky fallback ← confidence/roughness/material blend
        ↓
Transparent/refraction policy
        ↓
Fog/froxel integration
        ↓
Exposure histogram → adapted exposure
        ↓
Bloom pyramid
        ↓
TAA/motion/disocclusion resolve
        ↓
Tonemap → optional FXAA → output/UI
```

An implementation may use copies for the current forward renderer, but the data dependencies above must remain true.

## 7. Reflection architecture

### Screen-space reflections

- Inputs: Hi-Z, opaque depth/color, shading normal, roughness, metallic/F0 and validity.
- Traversal: hierarchical cells, thickness and hit refinement.
- Filtering: roughness cone/footprint over HDR color mips.
- Output: reflection color plus confidence/miss metadata.
- Resolve: blend SSR, local probe and sky IBL under one material-energy policy.

### Reflection captures

Each probe owns a generation:

```text
Uninitialized → Capturing → Prefiltering → Ready
                         ↘ Failed → LastGood/InvalidFallback
```

Dynamic capture requires six 90-degree views, correct depth/color formats, capture mode with recursive effects disabled, correct face copies and completion-retained resources. Prefilter uses cubemap-aware roughness mips. Invalidation tracks probe transform, scene revision, geometry/material, light/shadow and asset generations. Scheduling bounds faces/probes per frame. Multi-probe blending uses continuous box/sphere influence and per-probe parallax correction before blending.

Fallback order is SSR confidence → valid local probe → sky IBL → neutral ambient.

### Planar reflection

Planar reflection is a raster reflection source owned by M15 for selected planes such as floors, mirrors and water surfaces. It must never call the parent view recursively. The renderer creates a separate capture `ViewContext` with its own camera matrices, jitter policy, history generation and target set.

The capture camera is mirrored across the authored plane and uses an oblique clip plane to exclude geometry behind the reflector. A dedicated `PlanarReflectionPass` declares color/depth reads and writes through `RenderGraph`, schedules completion-retained resources, and resolves a confidence value into the shared reflection-energy policy. Recursion is disabled during capture; SSR, local probes and sky IBL provide fallback when the planar target is invalid, clipped or unavailable.

The planar target is invalidated by plane, camera, scene, geometry, material, light, resize and device-epoch changes. The parent view history is never reused by the capture view, and a failed update retains a last-good target only for the declared generation or falls back explicitly.

S5.8 selects one valid front-side reflector per view, then uses distance to choose among valid candidates. Other surfaces retain the shared SSR/probe/sky fallback; the view does not promise simultaneous multi-plane resolve. Capture uses the component depth range and the lower of component resolution scale and the global view cap. A lower-resolution scratch image is resampled into a fresh publication at the view's allocated planar extent. Clip bias affects capture clipping once; receiver confidence uses the unbiased geometric plane and actual jittered main-view projection.

Publication replaces the native color generation only after candidate submission and completion succeed. The old image remains untouched on failure, including after resolution edits, and every receipt for a replaced slot is retired. Explicit captures into an exposed published target also retire its scheduled receipts. Transient failures retry on unchanged inputs; deterministic invalid-camera failures may wait for input changes. Manual/stale captures retain their captured projection while current intensity, extent, edge and roughness controls remain live at resolve. See the [consolidated Codex review](../../reviews/M15_U5_H_CODEX_REVIEW.md) for requirement evidence and open visual gates.

## 8. Lighting and visibility

- Directional/point/spot lights share units, shadows and BRDF inputs.
- GTAO affects indirect visibility under its declared composition policy.
- Contact shadows affect their directional contribution and do not double-apply other shadow maps.
- LTC rectangle/disk lights use validated tables and a separate shadow policy.
- Fog uses bounded 3D froxels, shadow visibility and temporal state.
- DDGI obtains spatial probe radiance, stores irradiance/distance variance, applies visibility and samples into diffuse lighting. It remains experimental until leak/bounce/budget fixtures pass.

## 9. Post and temporal ownership

Exposure is per-view with previous/current/target values, metering and reset reason. Histogram reduction is global; tonemapping consumes adapted exposure.

Bloom owns six levels and reconstructs additively. Threshold is applied at extraction; tint/intensity are applied once.

TAA owns current/previous transforms, jitter, motion policy, history validity/generation and rejection rules. Transparent/UI behavior is explicit; incompatible generations cannot reuse history.

## 10. Advanced materials

- Sheen, clearcoat and anisotropy use bounded energy with direct/IBL parity.
- Beer–Lambert uses documented thickness; dispersion is an explicit approximation or wavelength model.
- SSS diffuses separated diffuse/profile data with depth/normal boundaries and preserves specular.
- Material Graph emits the same advanced fields or reports explicit unsupported scope.
- Native asset/component/runtime/GPU/Inspector/Preview use matching defaults and clamps.

## 11. M16 ray-tracing handoff boundary

M15 supplies canonical `ResolvedSurface`, per-view `ViewContext`, capture/target lifetime and completion rules, material-energy resolve, denoising-history invalidation and the raster fallback chain. [M16 Material Graph Studio](../MILESTONE_16_RAY_TRACING/ARCHITECTURE.md#material-graph-studio) builds on those contracts and accepts authored raster references before the M16 RT phase.

Capability reporting alone is not implementation. Until M16 passes its backend and material-parity gates, RT remains disabled or falls back to planar reflection, SSR, local probes and sky IBL without changing authored scene data.

## 12. Fallback and compatibility policy

| Capability | Primary | Fallback |
|---|---|---|
| D3D12/Vulkan compute | GTAO, Hi-Z, SSR, fog, post | Explicit disable/diagnostic and stable direct/IBL path |
| OpenGL | Analytical direct/ambient and supported material path | Diagnose unsupported compute; no false parity claim |
| SSR miss | Local probe | Sky IBL, then neutral ambient |
| Planar target miss/failure | Last-good planar generation | SSR, local probe, then sky IBL |
| Probe failure | Last-good generation | Sky IBL/SSR policy |
| DDGI unavailable | IBL/ambient diffuse | No authored-scene change |
| RT unavailable | Planar/SSR/probes | Documented quality reduction |

## 13. Quality tiers

Every tier specifies resolution, samples, update budget and memory:

- **Low:** reduced AO/SSR/fog/post, no DDGI/RT, bounded probe updates.
- **Medium:** half-resolution AO, raster SSR/probes, reduced fog/post history.
- **High:** declared raster quality, dynamic probe scheduling and higher temporal quality.
- **Ultra:** optional DDGI in M15; RT quality tiers are defined and gated by M16.

No tier enables a feature whose data/fallback contract is incomplete.

## 14. Acceptance evidence

Every checkpoint supplies exact commit/source/configuration, Debug/Release builds, physical D3D12/Vulkan results, applicable OpenGL/fallback results, validation logs, deterministic images/readbacks, failure/lifetime behavior, hardware/driver/resolution measurements and known limitations.

U10/S10.5 closes M15 feature fidelity, authoring and the pre-refactor 1080p/1440p
baseline, while full M15 acceptance requires both `U0-U10` and `U11/S11.5` (Phase
45.19 architecture, pipelining, transient aliasing and post-refactor A/B verification)
to pass. Experimental DDGI may be separately deferred; RT is excluded from M15
acceptance and tracked by M16.

Use the [U10 acceptance procedure](U10_ACCEPTANCE_REVIEW.md) for the consolidated
feature, integration, lifecycle, Editor visual and cold/warm baseline audit prior
to U11, followed by U11's A/B performance/VRAM scorecard, parity, 1,000-frame soak
and independent source review/recheck gates in [PLAN.md](PLAN.md). Package
acceptance and architecture-script PASS remain evidence inputs; full closure requires
all mandatory final gates on the corrected baseline. This specification does not
release work or claim review execution. PLAN remains the only checkbox/status authority.
