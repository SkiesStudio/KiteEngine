# Milestone 23 — Scalable Geometry and Virtual Geometry Architecture

**Status** — Proposed architecture for the checkpoints in [PLAN.md](PLAN.md), aligned to post-M22 `main` (`432db182`).
**Inputs:**
- Accepted M14 renderer architecture and M15 raster baseline contracts (stateful passes, shared surface/lighting evaluation, view and capture policies, descriptor lifetimes, frame completion, transient resources).
- Accepted M16 Material Graph Studio (`MAT-A`..`MAT-E` at `6b189a10`). **M16 Hardware Ray Tracing (`RT-01`..`RT-09`) is explicitly `DEFERRED`:** M23 owns the shared receiver surface & temporal-validity contract (`depth`, `normal`, `material`, `motion`, and per-sample history validity across LOD/cut transitions) and verifies all routes under **RT Off + raster fallback**, while live RT Shadows, RT Reflections, and TLAS proxy verification remain gated on M16 RT activation.
- Completed M19 skeletal geometry & pose publication (`space6` skinning), M20 native compute-to-indirect foundation (`M20-C1` `RHIIndirectCommandBatch` + `RenderGraph::DeclareBuffer`), M21 cooker/derived cache (`AXDC` v3 `SectionedBinaryContainer`, `DerivedCacheStore`, `AXPK` v2 packaged fixture), and M22 CPU simulation scaling (`IsolationMatches=0`, sparse `SceneSpatialGrid`, `SceneTransformHistory`, `AnimationPresentationCameraHint`, `BoneLODPlan`).

---

## 1. Pre-M23 Module Boundary: `Engine/Scene` vs `Engine/SceneRendering` (`M23-A0` / `C23-00`)

Before freezing M23 graph contracts (`M23-A1`) and adding Visibility Buffer, Two-Phase Hi-Z occlusion, GPU instance streams, and Clustered Forward+ passes, M23 begins with a structural clean cutover (`M23-A0` / Phase `52.0`) that extracts scene rendering out of `Engine/Scene` into a dedicated **`Engine/SceneRendering`** (`Axle::SceneRendering`) module, isolates pure-CPU/DXC material-graph compilation into **`Axle::MaterialGraphCompiler`**, and resolves the remaining rendering/GPU seams inside `Engine/Scene`.

### 1.1 Target layered ownership & concrete file allocation

```mermaid
flowchart TB
    Products["Level 5 Applications: Editor / Runtime / UI / Cooker / Tests"]
    Scripts["Level 5 Gameplay Scripts (AxleScripts.dll)"]
    SceneRendering["Level 4 Scene Rendering (Engine/SceneRendering: RenderService, SceneViewDispatcher, SceneExtraction, RHISceneRenderer, Passes/*)"]
    Scene["Level 3 Scene Simulation (Engine/Scene: Scene, SimulationDriver, CameraDirector, Bridges, Codecs, Prefabs, Scripts Runtime)"]
    MatCompiler["Level 2.5 Pure-CPU/DXC Material Compiler (Axle::MaterialGraphCompiler: MaterialGraphProgram)"]
    Lower["Level 1–3 Foundations & Subsystems: SceneData, Core, Renderer, RHI, Physics, PhysicsDebug, Animation, VFX, Audio, Asset, UI2D"]

    Products --> SceneRendering
    Products --> Scene
    Products --> MatCompiler
    Scripts --> Scene
    SceneRendering --> Scene
    SceneRendering --> MatCompiler
    SceneRendering --> Lower
    Scene --> Lower
    MatCompiler --> Lower
```

Every boundary file currently in `Engine/Scene` is assigned explicitly below so `M23-A0` executes mechanically with zero include cycles:

| Target Module | Concrete File & Component Ownership |
| :--- | :--- |
| **`Engine/Scene` (`Axle::Scene`)** | `Scene` (lifecycle, `SimulationDriver`/`SimulationClock`/`SimulationInput`, `AnimationPresentationCameraHint` POD camera hint), pure-simulation `CameraRigSystem` & `CameraDirector` (`Evaluate()`, `CameraPose`, `DirectedCameraView`), M22 simulation scale (`SceneSpatialGrid`, `SceneSignificance`, `SceneScheduler`, `SceneInterpolation`), pure-CPU ECS domain bridges (`ScenePhysicsBridge`, `SceneAudioBridge`, `SceneScriptBridge`, `SceneCharacterBridge`, `SceneAnimationSystem`, `SceneVFXSystem`, `CharacterVFX`, `SceneUISystem`, `AnimationSceneBinding`, `VFXSceneBinding`), serialization/codecs/undo (`MaterialComponentCodec`, `SceneComponentCodecs`, `RuntimeComponentCodec`, `SceneSerializer`, `PrefabSerializer`, `PrefabComposer`, `SceneTransactionHistory`), native scripting (`ScriptableEntity`, `RuntimeEntity`, `ScriptRegistry`, `ScriptHotReloadManager`), and pure-CPU mesh identity/URI helpers split out of `MeshResourceResolver` (`ParseBuiltinMesh`, `MeshSourceRevision`, optional `BuiltinMeshURIResolver`). |
| **`Engine/SceneRendering` (`Axle::SceneRendering`)** | `RenderService`, `RenderRollout`, `RenderSnapshotQueue`, `RenderWorker`, `RenderWorkerCapture`, `SceneExtraction`, `SceneViewDispatcher` (extracted from `CameraDirector::SubmitViews`), `RHISceneRenderer` (retaining the `U11-B4` friendless thin facade contract), `RHISceneRendererPasses`, `ScenePassConstants.hpp`, all `Passes/*` (including M23 Visibility Buffer, Two-Phase Hi-Z, and Clustered Forward+ passes), `RHIMeshRegistry`, `RHIObjectPicker`, `RHIEnvironment`, `RHILocalShadows`, `RHIShadowDepthAtlas`, `RHICascadedShadows`, OpenGL compatibility adapters (`SceneRenderer`, `SceneRenderBridge`, `GLSkeletalMeshAdapter`, `GLVFXCompatibilityAdapter`, `ParticleRenderer`), `VFXRenderPlanner`, `VFXCompileQueue`, `VFXMaterialBinding`, `MaterialTextureCache`, `CustomMaterialProgram`, `MaterialGraphResources.cpp` (GPU resource upload), `MaterialGraphRuntime`, `MaterialGraphCompileQueue`, `SceneMeshResourceResolver` (`ResolveMeshResources` GPU upload), and generated embedded HLSL headers (`NativeSkySource`, `NativeForwardSource`, `CascadeDepthSource`, `NativeVFXShaderSource`). |
| **`Axle::MaterialGraphCompiler`** | Hosts `MaterialGraphProgram.{hpp,cpp}`, `MaterialGraphLayout.cpp`, and pure-CPU `MaterialGraphInstance`/`RenameMaterialGraphParameter` as an isolated pure-CPU/DXC target depending **only** on `Axle::Asset` (`MaterialGraphHLSL.hpp`), `Axle::Renderer` (`MaterialSurfaceShader`, `CustomShaderInterface`, `MaterialBindingPlan`), and `Axle::RHI` (DXC/Slang shader compiler & reflection). Keeps `Engine/Renderer` free of `Axle::Asset`, removes `Axle::Scene` completely from `Engine/Cooker/CMakeLists.txt`, and keeps `RHIDevice::Init` forbidden in `Cooker` and `MaterialGraphCompiler`. |

* **Dependency isolation (`scripts/architecture_rules.json`):** Place `SceneRendering` above `Scene` and `PhysicsDebug`. `Plugins/*` (`Spline`, `Terrain`, `Vehicle`) and `Engine/PluginServices` already contain zero scene-rendering includes and link `Axle::Scene` only; Level-5 `Engine/UI` (`AnimationStudioPanel`, `MaterialGraphStudioPanel`, `PrefabStudioPanel`, `SceneHierarchyPanel`, `VFXEditorPanel`) adds `"Axle::SceneRendering"` to `allowed_target_links["UI"]`. Forbid `Scene -> SceneRendering`, `Scene -> PhysicsDebug`, `Cooker -> Scene`, `Cooker -> SceneRendering`, and `Scripts`/`PluginServices` -> `SceneRendering` with `0` allowances (`python scripts/check_architecture.py`). Preserve `m14_boundary_rules` forbidding `Editor`, `Runtime`, `UI`, and `Scripts` from including `RHISceneRenderer.hpp` or `SceneRenderer.hpp` directly (`RenderService` and `SceneViewDispatcher` remain the sole product entry points).

### 1.2 `CameraDirector` vs `SceneViewDispatcher` split (`C23-00.2`)

`CameraDirector` currently mixes two distinct layer responsibilities in one class:
1. **Simulation / Gameplay Camera Resolution (stays in `Engine/Scene`)**: `CameraRigSystem` (spring-arm, follow, shake) and `CameraDirector::Evaluate()` compute the active camera, blend state machine, `CameraPose`, and pure view descriptors (`DirectedCameraView` with view/projection matrices, `ViewportRect`, `ClearMode`, `CullingMask`, `TargetTextureId`, and `CameraPostProcessOverrides`). `Scene::ExecuteLatePresentationPhase`, `SceneAudioBridge`, `SceneVFXSystem`, `Scene::SetAnimationPresentationCameraHint()` (pure-CPU `AnimationPresentationCameraHint` POD), and M22's `C22-02` Significance Policy consume this state directly with zero dependency on `RenderService`, `RuntimeRenderTargetRegistry`, or GPU target pointers.
2. **GPU View Dispatch (moves to `Engine/SceneRendering::SceneViewDispatcher`)**: `ViewDispatchParams` (carrying `RHI::RHITexture*`, `RHIViewTargets`, `Framebuffer`) and the former `CameraDirector::SubmitViews()` logic—acquiring offscreen targets from `RuntimeRenderTargetRegistry` and submitting `ViewRequest`s to `RenderService::RenderView()`—move out of `CameraDirector` into `SceneViewDispatcher` inside `Engine/SceneRendering`. `EditorLayer` and `RuntimeLayer` call `SceneViewDispatcher::SubmitViews(*m_Scene, params)` instead of `m_Scene->GetCameraDirector().SubmitViews(...)`, and update `Scene::SetAnimationPresentationCameraHint()` cleanly using pure POD data without pulling `SceneRendering` into `Scene`.

### 1.3 Other `Engine/Scene` boundary cleanups (`C23-00.3`)

| Current `Engine/Scene` item | Coupling issue | Clean `M23-A0` resolution |
|---|---|---|
| `Scene::RenderGeometryPass`, `Scene::RenderShadowPass`, `Scene::RenderSkeletalMeshes`, `Scene::GetExtractionMaterialCacheSlot()`, `Scene::m_ExtractionMaterialCache` | Legacy OpenGL render bridge methods and opaque `std::shared_ptr<void>` extraction cache live on `Scene` (`Engine/Scene/include/Axle/Scene.hpp`). | Remove all three `Render*` methods, `GetExtractionMaterialCacheSlot()`, and `m_ExtractionMaterialCache` from `Scene`; migrate remaining legacy test callers to `SceneRenderBridge` / `SceneRendering`, and own extraction material caches inside `SceneRendering` (`SceneExtraction` / `RenderService`) keyed by scene instance/revision. |
| `MeshResourceResolver` called by `SceneSerializer`, `PrefabSerializer`, `PrefabComposer`, `SceneTransactionHistory`, `SceneComponentCodecs` | Serialization, prefab composition, and zero-disk Undo/Redo reference `MeshResourceResolver.hpp` / GPU mesh wrappers (`VertexArray`, `BuiltinMeshResources`). | Keep pure-CPU mesh identity/URI canonicalization (`ParseBuiltinMesh`, `MeshSourceRevision`, optional `BuiltinMeshURIResolver` callback) in `Engine/Scene`; move GPU `RHIMeshAsset` / `VertexArray` resolution (`BuiltinMeshResources`, `ResolveMeshResources`, `RHIMeshRegistry`, `CreateVertexArrayFromMeshSource`, `PrimitiveMesh`) to `Engine/SceneRendering` (resolved lazily during `SceneExtraction` / `ResolveRenderWorldResources`, or via an explicitly installed runtime hook). |
| `Cooker -> Axle::Scene` via `MaterialGraphProgram` | `Engine/Cooker/CMakeLists.txt` links `Axle::Scene` only because `ShaderPrewarmer.cpp` includes `Axle/MaterialGraphProgram.hpp` (`EnumerateCompileDescs`, `ValidatePrewarmedReflections`), while `CookGraphBuilder` already uses Level-0 `SceneData` + `Asset`. | Move `MaterialGraphProgram.{hpp,cpp}` into isolated pure-CPU/DXC **`Axle::MaterialGraphCompiler`**, link `Engine/Cooker` and `Engine/SceneRendering` to it, and remove `Axle::Scene` completely from `Engine/Cooker/CMakeLists.txt` (`RHIDevice::Init` remains forbidden in `Cooker`). |
| Stale persistence/codec include (`SceneSerializer.cpp` -> `#include <Axle/RHIMeshRegistry.hpp>`) | Direct GPU registry header pull inside `Engine/Scene/src/SceneSerializer.cpp` blocks strict `Scene` isolation. | Remove the stale `#include <Axle/RHIMeshRegistry.hpp>` from `SceneSerializer.cpp` and lock `Scene` against `SceneRendering` and GPU-pass includes in `scripts/architecture_rules.json` (`check_architecture.py` Zero Allowance). |

---

## 2. Ownership, Codebase Baseline Inventory & M22 Handoff Contracts

| Owner | Contract |
|---|---|
| `Engine/Scene` (Simulation) | Authoritative ECS world, `CameraDirector` pure-simulation pose/view descriptors, `AnimationPresentationCameraHint`, CPU domain bridges, serialization/prefabs, and scripting without GPU/rendering pass dependencies. |
| `Engine/SceneRendering` & `Engine/Renderer` | `RenderService`, `SceneViewDispatcher`, `SceneExtraction`, immutable `RenderWorld` consumers, frame-owned instance/material streams, view-local culling and lighting, visibility raster/resolve (`Passes/*`), and effective route policy. |
| `Axle::MaterialGraphCompiler` | Pure-CPU/DXC material-graph lowering and reflection shared by `SceneRendering` and `Cooker` with zero `Scene` or `RHIDevice::Init` dependencies. |
| `Engine/Asset` & `Engine/Cooker` | Derived static and skeletal LODs (`LODS`), flat meshlets (`MSHL`), cluster hierarchy (`CDAG`) in `AXDC` v3 containers via pinned `ThirdParty/meshoptimizer`, cache provenance (`DerivedCacheStore`), and validated `AXPK` v2 payloads. |
| `Engine/RHI` | Native feature/limit discovery, compiled shader layouts, indexed indirect and Task/Mesh commands, barriers, generation-safe bindless/descriptor tables, and completion ownership. |
| M14 & M15 | Shared surface/lighting evaluation, view and capture policies, raster reflection chain, pass scheduling, frame lifetime, and transient resources. |
| M16 (`MAT-E` accepted; `RT-01`..`RT-09` deferred) | `MAT-E` provides the accepted Material Graph contract. When M16 RT activates later, M16 owns RT acceleration structures and shader tables, proxy eligibility, RT shadow visibility, and reflection radiance; until then, M23 delivers and verifies the receiver surface & temporal-validity inputs under RT Off + raster fallback. |
| M19 & M20 | Native skeletal mesh/pose contract (`space6`) and independent `M20-C1` RHI compute-to-indexed-indirect reference (`RHIIndirectCommandBatch` + `RenderGraph::DeclareBuffer`). |
| M21 | Shared provenance, 64-bit `AXDC` v3 `SectionedBinaryContainer`, `DerivedCacheStore`, `AXPK` v2 staged package publication, and declared base-product fallback. |
| M22 | CPU simulation scaling (`IsolationMatches=0`), sparse `SceneSpatialGrid`, `SceneTransformHistory`, `AnimationPresentationCameraHint`, and ancestor-closed `BoneLODPlan` headroom for dense-scene GPU benchmarking. |

CPU indexed Forward is the geometry reference. Fixed-slot ForwardPBR with the same material, light set and selected LOD is the shading reference. Flat indexed meshlets are the first visibility route. The hierarchy adds selectable cluster cuts to that route. Task/Mesh consumes the same selected cut and produces the same identities.

### 2.1 Existing RHI / Cooker baseline vs M23 delta

| Area | Already landed on `main` (`432db182`) | Required M23 additions |
| :--- | :--- | :--- |
| **Compute-to-Indirect** | `RHIIndirectCommandBatch` (`HardwareCountBuffer`/`FixedCount`), `RHICommandBuffer::RecordDrawIndexedIndirect`, `RenderGraph::DeclareBuffer`, `SupportsDrawIndirectCount` & `MaxDrawIndirectCount` probes. | Geometry argument ABI specialization, multi-batch draw grouping, and diagnostic readback telemetry (`M23-A2`, `M23-D2`). |
| **Task / Mesh Shaders** | `RHIDeviceCapabilities::IsMeshShaderSupported`, `RHIShaderCompiler` (`Task` -> `as_6_5+`, `Mesh` -> `ms_6_5+`), and `ThirdParty/NRI/Include/Extensions/NRIMeshShader.h`. | Acquire `nri::MeshShaderInterface` in `RHIDevice`, add `DrawMeshTasks`/`DrawMeshTasksIndirect` in `RHICommandBuffer`, and support Mesh/Task PSO creation in `RHIPipelineCache` (`M23-H2` / `C23-10.1`). |
| **Bindless & Descriptors** | Initial Tier-2 `RHIBindlessRegistry` texture-array prototype (`Engine/RHI/src/RHIBindless.cpp`), `RenderGraph::DeclareDescriptorRead`, `RHIDeviceCapabilities::IsBindlessSupported`/`BindlessTier`. | Upgrade `RHIBindlessRegistry` into generation-safe typed texture/sampler/material tables with deferred retirement, descriptor tier budgets, and Material Graph dynamic indexing (`M23-G3.1`, `M23-G3.2` / `C23-09.2`–`09.3`). |
| **Derived Geometry & Simplification** | 64-bit `AXDC` v3 `SectionedBinaryContainer` (`80B` header / `40B` entries, `AXDC_SECTION_OPTIONAL_FALLBACK`, `FindSection(fourCC)`), `DerivedCacheStore`, `AXPK` v2 (`LZ4_HC`). | Vendor & pin `ThirdParty/meshoptimizer` (`UPSTREAM_PIN.txt` + CMake) and add `LODS`, `MSHL`, and `CDAG` optional-fallback `AXDC` sections (`M23-B1`, `M23-E1`, `M23-H1`). |
| **Existing Raster Passes** | `HiZGenerationPass`, `FroxelFogPass` (`FroxelShaderConstants`), `GeometrySurfacePass`, `ForwardOpaquePass`, `TransparentAndRefractionPass`, `ShadowPass`. | View-frustum `ClusterLightCulling`, Two-Phase `max()` Hi-Z occlusion (preserving SSR `min()` semantics), `VisBufferPass`, `VisBufferResolvePass`, and material binning (`M23-E3`..`M23-I1`). |

### 2.2 Explicit M22 -> M23 handoff contracts

Per [`M22_CLOSURE_REPORT.md`](../../reviews/M22_CLOSURE_REPORT.md#L93), M23 closes three deferred integration points prepared by M22:
1. **Volume AABB bounds provider for `SceneSpatialGrid::QueryFrustum` (`M23-D1`/`M23-D2`)**: M22 entities publish point bounds at their committed transform until a real AABB bounds provider supplies mesh/world-space volume bounds to `SceneSpatialGrid::QueryFrustum`.
2. **Non-skinned `RenderMeshInstance::PrevWorldTransform` (`M23-D1` / `C23-04.1`)**: Extend `RenderMeshInstance` in `Engine/Renderer/include/Axle/RenderWorld.hpp` with `PrevWorldTransform` (populated from `SceneTransformHistory` during `SceneExtraction`, matching `RenderSkinnedMeshInstance::PrevWorldTransform`) so static/dynamic non-skinned GPU instances emit accurate per-instance motion vectors.
3. **Compact prefix Bone LOD palette truncation (`ActiveBoneCount`) (`M23-B2` / `C23-01.2`)**: M22's `Skeleton::BuildPrefixBoneLODPlan` (`BoneLODPlan`) keeps full-palette nearest-retained-ancestor fallback on unremapped base meshes. When M23 cooks explicitly vertex-remapped skeletal LOD meshes, publish and bind compact prefix `ActiveBoneCount` palettes per skeletal LOD level.

### 2.3 D3D12 64-DWORD Root Signature & Register Space ABI (`space0`..`space9`)

Every M23 pipeline (Forward+, Compute Culling, `VisBufferPass`, Compute `VisBufferResolvePass`, and `Task/Mesh`) must stay strictly within D3D12's **64-DWORD Root Signature** limit without colliding with existing M15/M19/M20 shader spaces:

| Register Space | Domain Owner | Key Shader Bindings |
| :--- | :--- | :--- |
| **`space0`** | Per-draw / per-view Root Constants, dynamic Root CBVs & static/root samplers | `ObjectConstants`, `SceneConstants`, `MaterialConstants`, `CascadeReceiver`, `BatchInstanceConstants` / `SkinnedDrawConstants`, static samplers (`s0..s3`). |
| **`space1`** | Per-material fixed-slot textures/samplers | `ForwardPBR` & fixed-slot generated `MaterialGraph` fallback textures (`t0..t15`). |
| **`space2`** | Scene shared snapshots & pass-local compute UAV/SRVs | `MaterialSurface` / `VFX` IBL + shadow atlases, or standalone compute pass UAVs/SRVs (`HiZ`, `GTAO`, `Bloom`, `SSR`). |
| **`space3`** | Direct & **M23 View-Local Clustered Light Grid** | `ClusteredLightConstants`, `ClusterOffsetsCounts`, `ClusterLightIndices`, `LightBuffer` (`MultiLightBuffer`). |
| **`space4`** | Secondary Raster GI, Probes, LTC & GTAO | `u_ForwardOcclusion`, `u_ReflectionProbeCube0..3`, `u_AreaLightLTC`, `u_DDGI*`. |
| **`space5`** | Volumetric Froxel Fog | `u_FroxelIntegrated`, `u_FroxelMedia`. |
| **`space6`** | M19 Hardware Skinning | `g_SkinBonePalette` (`StructuredBuffer<float4>`). |
| **`space7`** | M20 VFX Vertex-Pulling | `g_VFXParticles`, `g_VFXDrawIndices`, `g_VFXRibbonNodes`, `g_VFXEmitterHeaders`, `g_VFXCustomData`. |
| **`space8`** | **M23 GPU Geometry & Visibility Domain** | `GPUInstanceData`, **`UnifiedGeometryArena`** (`ByteAddressBuffer` for static/meshlet vertices, indices, `MSHL`, `CDAG`), `ClusterCut` buffers, and `VisBuffer` SRV. |
| **`space9`** | **M23 Global Generation-Safe Bindless Material Domain** | Nonuniform `Texture2D[]`, `TextureCube[]`, `ByteAddressBuffer` material parameter heap, and `SamplerState[]` table (`RHIBindlessRegistry`). |

Each descriptor set compiles to a single 1-DWORD Root Descriptor Table (or 2-DWORD when SRV and Sampler tables are separated) on D3D12, keeping total Root Signature cost well below the 64-DWORD ceiling across both `Forward+` and `VisBufferResolvePass`.

---

## 3. Cooked geometry and LOD selection

Import and package cooking call the same derived-geometry builder using pinned **`ThirdParty/meshoptimizer`** (`UPSTREAM_PIN.txt` + CMake target). Key generated data by canonical source identity, revision or content, cook profile, schema, and `meshoptimizer` version. Keep derived data under `DerivedCacheStore` and package payloads using the existing 64-bit **`AXDC` v3 `SectionedBinaryContainer`** (`80B` header / `40B` section entries, `AXDC_SECTION_OPTIONAL_FALLBACK` flags) and **`AXPK` v2** conventions:
- **`LODS` section**: Discrete static and skeletal LOD chains (`C23-01`, `C23-03`).
- **`MSHL` section**: Flat meshlet payload and triangle/material correspondence (`C23-06`).
- **`CDAG` section**: Cluster DAG hierarchy and atomic replacement groups (`C23-07`).

Store authored settings in the existing authored asset where applicable and load runtime payloads through the usual mesh binary or skeletal codec. Validate section bounds, counts, indices, and material mapping before publishing the product. A valid base product provides LOD0 when optional `AXDC` sections (`LODS`, `MSHL`, `CDAG`) are absent or incompatible. Mounted `AXPK` v2 packages use the same decode path and remain read-only.

LOD ratios of `100/50/25/10` percent are cook targets. Preserve attribute discontinuities and material boundaries, and retain the last valid level if geometry or attribute error prevents further simplification. Record actual counts, bounds, error, and stop reason. Skeletal LODs preserve source material slots and joint/weight contracts, use conservative bounds for supported deformation, and integrate compact prefix `BoneLODPlan` (`ActiveBoneCount`) truncation when vertices are explicitly remapped to a prefix bone palette (`M23-B2`).

Evaluate projected coverage per view against conservative bounds. Use history with hysteresis, a stable transition seed, and consistent coverage for participating raster passes. Reset on incompatible view, geometry, or device generations and camera cuts. Define how blended surfaces transition while preserving depth sorting and opacity. Shadow depth selection uses light-space coverage and caster silhouette error independently of camera selection, including casters outside the main frustum.

Flat meshlets (`MSHL`) retain stable identity within a geometry generation, source triangle and material correspondence, bounds, normal cones, and seam metadata. The default profile caps meshlets at `64` vertices and `126` triangles. The indexed representation maps the same triangles to the same identities. The later cluster DAG (`CDAG`) preserves locked shared boundary loops and monotonically conservative geometric error.

The cooker records atomic LOD replacement groups. Each group relates a set of finer clusters to a complete coarser representation of the same region, with compatible external seams and shared conservative bounds and error. A selected cut covers each region exactly once. The runtime applies a group's LOD decision to all of its members.

Admit complete cooked geometry generations within a declared GPU memory budget. Account for vertex/index, meshlet, and hierarchy data, the available fallback, and temporarily overlapping generations. Track staging in its memory domain. Preflight an indexed fallback before admitting an optional product. Publish a replacement only after upload readiness. Retain the exact old generation while submissions still reference it. When an asset exceeds its allocation, use an admitted compatible generation or a budgeted discrete LOD and report why that asset took the fallback. On-demand page streaming has its own feature scope.

An optional M23-derived RT proxy contract carries the M16 source linkage, proxy generation, vertex attributes, material/alpha mapping, and triangle-budget metadata. When M16 RT is active, M16 can use its own proxy and continues to own proxy selection and AS lifetime, while TLAS classification consumes eligible whole-scene instances and the view-culled raster working set consumes the same `RenderWorld` snapshot separately.

---

## 4. GPU instance data, UnifiedGeometryArena and culling

`GPUInstanceData` is a packed renderer record derived from immutable `RenderWorld` (including `RenderMeshInstance::PrevWorldTransform` populated via `SceneTransformHistory`, and real entity AABB volume bounds feeding both `GPUInstanceData` and `SceneSpatialGrid::QueryFrustum`). It holds stable instance identity and generation, current and previous transforms, conservative bounds, geometry and material references, meshlet/LOD/arena byte offsets, and flags. Keep the C++ and shader layouts explicitly tested. Frame-owned upload slices and draw metadata retain the exact geometry, material, and descriptor generations until completion. State carried between views or frames is keyed by its compatible identity. Publish replacements only after their inputs are valid.

**`UnifiedGeometryArena` (`space8`):** Static and meshlet geometry is sub-allocated into a global GPU **`UnifiedGeometryArena`** (`ByteAddressBuffer` with index/vertex view support for indexed indirect) keyed by `{VertexByteOffset, IndexByteOffset, MeshletByteOffset}`. Using one shared arena instead of isolated per-mesh `RHIBuffer` bindings guarantees:
1. Single-arena multi-draw `RHIIndirectCommandBatch` without per-mesh VB/IB rebinds (`M23-D2.1`),
2. Arbitrary-mesh triangle/vertex fetching inside the fullscreen Compute `VisBufferResolvePass` (`M23-G2`), and
3. Direct cluster vertex/triangle pulling inside `Task/Mesh` shaders (`M23-H2`).

**GPU-Culled Indirect Shadow Casters (`M23-D2.2`):** `ShadowPass` (Cascaded Shadow Maps and active Local Shadow Atlas casters) reuses the GPU frustum culling + `UnifiedGeometryArena` + `RHIIndirectCommandBatch` pipeline with per-cascade/light GPU shadow-LOD selection (`LODS`), eliminating `O(N * Cascades)` CPU shadow draw submission for static geometry (while skeletal shadow casters continue via their `space6` skinned depth path with `LODS`).

**Skeletal / Deforming Geometry Routing Contract:** Skeletal meshes (`RHISkinnedMesh`, `space6` VS skinning from 96B bind-pose `RHISkinnedVertex3D`) do **not** write directly into `VisBuffer` unless a pre-raster deformed vertex arena exists; otherwise `VisBufferResolvePass` would reconstruct bind-pose vertices and pre-cooked `MSHL` cones/`CDAG` errors would be invalid under arbitrary joint deformation. Therefore, in M23:
- Skeletal meshes receive **Cooked Skeletal `autoLOD` (`LODS` + M22 `BoneLODPlan` compact prefix `ActiveBoneCount`)**, **Frustum/Hi-Z instance culling**, and **Clustered Forward+ (`space3`)**, and render via the **Opaque Forward+ `space6` VS-skinning path sharing final depth ownership with `VisBuffer`** (`C23-08.2`).
- Future skeletal `VisBuffer`/`Meshlet` participation remains cleanly gated behind a Compute Skinning Deformed Vertex Arena (`SkinningRoutePolicy`).

Emit indexed indirect commands (`RHIIndirectCommandBatch`) by compatible geometry binding, index type, and pipeline. Define how draw metadata and instance indices identify the packed record for nonzero index, vertex, and instance bases on each backend. Test bounded fixed-range commands and GPU draw count where available (`SupportsDrawIndirectCount`). Establish capacity from a conservative upper bound before recording or select a complete bounded route on the GPU before consumption. Use asynchronous diagnostic readback for telemetry. Missing, unsupported, or over-capacity work selects the complete applicable fallback for that scope.

Measure CPU submission, binding changes, and indirect batches on both repeated geometry and many distinct meshes inside `UnifiedGeometryArena`.

Use frustum bounds first. Apply meshlet normal-cone rejection only when the transform and material provide a conservative cone. Disable it for unsupported cases such as two-sided surfaces or unproven transformed bounds.

Traverse the admitted cluster DAG on the GPU per view against a projected error bound. Use a CPU reference for deterministic cut and limit fixtures. The GPU publishes one complete compatible cluster cut consumed by indexed and Task/Mesh rasterization. Bound traversal and output by view and frame. Reserve room for a complete group replacement before publishing it. When bounds prevent a replacement, retain its complete coarser representation if that yields a legal cut. Otherwise switch the instance to an available complete discrete LOD before raster consumes the cut. Expose selected cluster counts, effective routes, and fallback reasons for fixture and Editor diagnosis.

For the engine's forward depth convention of near `0` and far `1`, the occlusion pyramid stores the farthest relevant depth over each represented footprint. Its reduction uses `max()` or an equivalent conservative representation with empty/uncertain coverage treated as potentially visible. Reuse the M15 `HiZGenerationPass` allocation and odd-edge handling where compatible, while preserving the separate nearest-depth `min()` semantics used by SSR.

1. Use compatible previous view depth to defer candidates that may be occluded. Record first-phase depth from eligible occluders with current projection, clipping, and coverage that remains valid for final rasterization. If an occluder changes LOD or route and invalidates that coverage, retest affected work or keep it visible. Grids and history are view-local, including same-size views.
2. Build the current occlusion pyramid and retest deferred work before final coverage. Draw recovered candidates in the same frame. Near-plane intersections, invalid history, and unproven occlusion retain candidates. Publish completed conservative history for the next frame. Reuse the early pyramid only when it remains conservative against final coverage. Camera cuts, resize, incompatible scene/geometry changes, and device epochs invalidate history. Compare against an occlusion-disabled reference with the same geometry and camera.

---

## 5. Coverage, clustered shading and hybrid/RT surface integration

### 5.1 Pass dependencies

The ordered scheduler hosts stateful passes with explicit graph edges. Each arrow represents a resource or ordering dependency on the applicable route. The previous occlusion pyramid supplies history for the first split. The current pyramid uses depth from the same view and frame, and the second raster phase completes coverage before surface preparation. Forward fallback contributes its applicable coverage under the same final depth and ownership rule.

```mermaid
flowchart TD
    W[RenderWorld]
    W --> U[Instance upload and geometry admission]
    H[Compatible previous view Hi-Z] --> C[Select cluster cut and split visible and deferred work]
    U --> C
    C --> D[Phase one raster and current depth]
    D --> Z[Build conservative current Hi-Z]
    C --> Q[Retest deferred candidates]
    Z --> Q
    D --> V[Phase two raster and final opaque ownership]
    Q --> V
    W --> F[Forward fallback coverage]
    F --> V
    V --> N[Publish conservative history for the next frame]
    V --> R[Prepare required receiver surface and temporal validity inputs]
    W --> L[ClusterLightCulling]
    W -. Gated M16 RT .-> A[M16 RT scene binding and AS]
    R -. Gated M16 RT .-> T[M16 RT trace and filtering]
    A -. Gated M16 RT .-> T
    R --> S[Visibility Resolve and Forward opaque shading]
    L --> S
    T -. Per-light RT shadow visibility when active .-> S
    T -. RT reflection radiance when active .-> I[Shared indirect specular resolve]
    S --> I
    I --> O[Opaque scene color and depth for transparency]
    O --> P[Transparent Forward+]
    L --> P
    P --> X[Post-processing]
```

**Mandatory M23 Receiver & Temporal-Validity Surface Preparation:** Surface preparation derives receiver `depth`, `normal`, `material` terms, and `motion` (plus per-sample history validity) from final opaque ownership before downstream consumers run. Declare the producers and required fields from effective settings, including when TAA, SSR, planar reflections, and RT are off. Both material routes use the M15 surface definition. Retain prepared fields shared across passes as view-local inputs so resolve and raster reflection/temporal consumers can reuse them. Views that only need the fields during shading can prepare them inside resolve. Measure preparation and retained-target bandwidth under RT Off (and under RT On when M16 RT is enabled).

Track previous-surface correspondence separately from per-frame visibility IDs. A cluster cut or route change may alter topology or coverage even if the instance transform stays fixed. Publish motion for valid matches, and mark or downweight history at affected samples when correspondence is uncertain. TAA, SSR, and future M16 temporal filters use that validity while preserving history for unaffected samples.

**Gated M16 RT Integration:** Because M16 Hardware Ray Tracing (`RT-01`..`RT-09`) is currently `DEFERRED`, M23 verifies all receiver outputs, temporal validity, raster shadow/reflection/planar/SSR/probe fallbacks, and graph pass ordering under **RT Off**. The pass-graph hook points for M16 RT shadow visibility (before direct evaluation) and RT reflection radiance/coverage (into shared indirect-specular resolve) remain cleanly declared and ready for activation once M16 RT lands. Preview, planar, and probe captures follow their declared view and recursion policies.

### 5.2 Visibility identity and resolve

Freeze the integer attachment and depth formats, background sentinel, instance/cluster/primitive encoding, partitioning, sample count, maximum capacities, and overflow route before implementing the shaders. Visibility entries refer to frame-retained instance and geometry tables. A multi-draw partition or repeated asset instance must still decode to one unambiguous primitive. Treat integer overflow and invalid generation lookups as explicit fallback conditions.

Start with supported opaque, single-sample views. Route cutout, blended, and incompatible graph/view combinations to their applicable Forward path. In mixed views, arbitrate final opaque pixel ownership with a shared depth rule and a coverage marker or an equivalent graph-validated mechanism. A nearer Forward surface suppresses any older visible ID at that pixel. Preserve sky/background, picking, and the normal/motion/depth data expected downstream.

`VisBufferResolvePass` executes as a **Compute Shader** (`RWTexture2D` scene-linear HDR output) reading `VisBuffer` + `UnifiedGeometryArena` (`space8`), `RHIBindlessRegistry` (`space9`), and `ClusterLightCulling` (`space3`). It computes **Analytic Clip-Space Barycentric Partial Derivatives** ($\partial \lambda / \partial x, \partial \lambda / \partial y$ derived directly from the 3 clip-space vertices $(x, y, w)$ of the decoded triangle) to reconstruct perspective-correct position, material attributes, exact `SampleGrad` UV derivatives `(ddx_uv, ddy_uv)`, tangent basis, and exact per-pixel motion vectors from `PrevClipPos`—avoiding hardware quad `ddx/ddy` silhouette/seam artifacts and directly enabling tile material binning and wave intrinsics (`M23-I1`). It consumes the shared surface and lighting evaluation and writes scene-linear HDR. Inspect native attribute and image evidence for clipped triangles, oblique/minified normal-mapped surfaces, and mixed coverage before adding specialized variants.

Upgrade `RHIBindlessRegistry` (`Engine/RHI`) in **`space9`** into generation-safe typed texture/sampler/material tables on a validated descriptor-indexing tier within D3D12's 64-DWORD Root Signature budget. Define table index domains, generation checks, defaults, descriptor tier budgets, and deferred retirement for transitive resources. Validate DXIL and SPIR-V reflection and nonuniform access. Supported generated Material Graphs can emit dynamically indexed bindings under the same contract. Their compatible fixed-slot Forward programs provide the fallback and the material parity reference. Select effective routes per view and material without changing authored settings.

### 5.3 Clustered Forward+

Build the grid from the view frustum and frozen tile dimensions, logarithmic depth slices, clip range, and projection conventions. Reuse equivalent M15 `FroxelShaderConstants` projection math where applicable and allocate the cluster grid with its own identity and budgets. Use conservative light bounds and stable light identities from `RenderWorld`. Classify directional, point, spot, and rect lights explicitly. Keep global light handling and shadow-map allocation distinct from local cluster list capacity.

`ClusterLightCulling` emits deterministic offsets and indices and publishes overflow counters. Define a total and per-cluster budget with a documented deterministic fallback, such as a bounded view list selected by a stable policy. Report the effective limit and reason. Opaque Forward, Visibility Resolve, and transparent Forward+ read one compatible grid generation per view and evaluate the same light once. Transparent shading selects its cluster with the fragment's own depth.

Begin with the generic material resolve as the reference. Add measured tile/material bins and a capped set of built-in PBR shader families. Same-material waves can use a common-key fast path. Mixed waves, unsupported features, and bin overflow use the generic path. Promotion requires both output parity and a measured cost improvement under the published workload.

---

## 6. Effective renderer routes

| Condition | Effective route |
|---|---|
| Task/Mesh and visibility supported | Mesh rasterization (`DrawMeshTasksIndirect`) of the selected cluster cut and shared visibility resolve. |
| Task/Mesh unavailable, visibility supported | Indexed indirect visibility (`RHIIndirectCommandBatch`) with the same cut and ID contract. |
| Meshlet product unavailable, indirect supported | GPU-culled indexed discrete LODs (`LODS`) with compatible Forward shading. |
| Visibility format, resolve, descriptor tier, sample count, or material unsupported | Compatible fixed-slot Forward shading. Use indexed indirect and clustered lighting independently where eligible. |
| Skeletal / deforming opaque meshes | Cooked Skeletal `LODS` (`BoneLODPlan` prefix) + Frustum/Hi-Z instance culling + `space6` Forward+ sharing final depth with `VisBuffer` (Deformed Arena `VisBuffer` gated on future `SkinningRoutePolicy`). |
| GPU culling or indirect unavailable | CPU indexed Forward with the applicable LOD and lighting policy. |
| OpenGL 4.5 compatibility | Existing Forward raster with supported autoLOD and effective-feature diagnostics. |
| RT deferred / unavailable / coverage insufficient | M16's effect-specific raster shadows or planar/SSR/probe/sky reflection policy (RT-On shadow/reflection routes remain gated until M16 RT activation). |

Preflight selects routes with complete resource and capability inputs. Resolve bounded overflow at the declared scope. If an unexpected recording failure prevents a complete result, use the frame transaction to discard invalid work and select the recoverable route. Preserve authored settings and report effective backend, route, and fallback reason.

---

## 7. Graph resources and completion

Declare the physical usages, lifetime, and generation for instance uploads, candidate and command buffers, indirect count, depth pyramids, visibility attachments, cluster lists, material tables, and diagnostics/readbacks. Prepare declares access before recording (`RenderGraph::DeclareBuffer`, `RenderGraph::DeclareRead`). Validate producer/consumer order, buffer and texture usage, compatible view identity, and descriptor transitive resources (`RenderGraph::DeclareDescriptorRead`). Record and verify storage-to-indirect and storage-to-shader barriers on the native backends.

Frame completion owns in-flight slices, descriptors, and all referenced resource generations. Imported history and published products remain usable while their exact generation is retained. Keep per-view history and resize/reset behavior explicit. Use M15 transient allocation for eligible frame-local resources and keep M16 RT graph state hooks ready for RT producers. The M23 baseline uses explicit ordered scheduling, with acceptance independent of new async queues or a general graph scheduler.

---

## 8. Acceptance

Use the [batch and final evidence matrix](PLAN.md#4-verification-and-evidence) for native and product testing. Verify semantic parity at identical LOD or cluster cut, then measure quality bounds separately for LOD transitions, overflow, and proxy approximation. Archive backend-specific GPU arguments and IDs, cluster/overflow readbacks, deterministic images and motion sequences, effective routes, resource lifetime, and dense-scene scorecards.

Historical context is available in the [hybrid rendering RFC review](../../reviews/M16_M17_HYBRID_RENDERING_RFC_REVIEW.md), [post-OPT-10 program plan](../../archive/design/deferred/POST_OPT10_PROGRAM_PLAN.md), and [feasibility review](../../archive/design/deferred/POST_OPT10_FEASIBILITY.md).
