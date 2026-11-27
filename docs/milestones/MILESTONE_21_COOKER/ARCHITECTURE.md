# Milestone 21 — Prefab Variants, Asset Cooking, Headless Linting and Packaged Runtime Architecture

**Status** — Proposed Clean-Slate v2 target for **Phase 50** (5 Waves / 14 Atomic Checkpoints `M21-A0.1`..`M21-C2.3`; C++ implementation activates only on explicit user release after M20 completion, while `Phase 50.0` `M21-A0.*` depends solely on landed M17–M20 Wave 1 contracts). Builds directly atop [M16 Material Graph Studio (`MAT-E`)](../MILESTONE_16_RAY_TRACING/PLAN.md#material-graph-studio), [M17 Core Systems](../MILESTONE_17_CORE_SYSTEMS/ARCHITECTURE.md) (`PrefabInstanceComponent`, `EntityStateComponent::EditorOnly`, `ScriptStackComponent`, Pilot Camera), [M18 Canvas2D](../MILESTONE_18_CANVAS2D/ARCHITECTURE.md), [M19 Animation](../MILESTONE_19_ANIMATION/ARCHITECTURE.md), [M20 VFX](../MILESTONE_20_VFX/ARCHITECTURE.md), and the [OPT-09 Export Baseline](../../reviews/OPT_09_IMPLEMENTATION.md); hands off derived containers and the canonical packaged gameplay fixture to [M23 Scalable Geometry](../MILESTONE_23_GEOMETRY_VISIBILITY/ARCHITECTURE.md) and [M25 Performance & Rollout](../MILESTONE_25_PERFORMANCE_ROLLOUT/PLAN.md). [Execution and acceptance plan](PLAN.md).

---

## 1. Clean-Slate Policy (Zero Legacy Dual Paths, Zero Layer Hacks)

Milestone 21 executes a clean-slate architectural refactor from scene-authoring transactions through headless linting, derived asset caching, BCn/shader cooking, and strict package-only runtime execution—eliminating seven structural bottlenecks present in the pre-M21 codebase:

1. **Dedicated Pure-CPU/DXC Orchestration Module (`Engine/Cooker` + `Tools/AxleCooker` CLI):**
   - Retire the legacy `Engine/Asset/src/AssetCooker.cpp` full-directory scanner and its Editor `std::function` string-guessing shims (`InspectAssetDependencies`, `collectBuiltInParticleDeps`).
   - Keep `Engine/Asset` strictly at `Level 2` (`Axle::Core` link only) and introduce **`Axle::Cooker`** (`Engine/Cooker`) plus standalone headless **`AxleCooker.exe`** (`Tools/AxleCooker`) at `Level 5` (`Zero-ImGui`, `Zero-Window`, `Zero-GPU-Device`), shared identically by CLI CI/linting and `EditorLayer`'s cancellable background export worker.
2. **Canonical `AssetKind::Prefab` (`.axleasset`) & Retirement of `.axle` `AssemblyNode`:**
   - Purge entity-prefab `.axle` (`AssetType::Assembly` and hardcoded `HasMesh`..`HasCharacterVFX` flags in `AssemblySerializer.hpp` that omit M17/M18 components such as `EntityStateComponent`, `LayerComponent`, `GameplayTagComponent`, `CameraComponent`, `PlayerControllerComponent`, `ScriptStackComponent`, `UICanvasComponent`, and `PrefabInstanceComponent`) onto canonical `.axleasset` (`Prefab { schemaVersion: 1 ... }`, AF-01 `# AxleFileIdentity: 1`).
   - Keep `.axlemesh` / `.axlebin` strictly for static mesh geometry. Base Prefabs and Nested Prefab Variants serialize components exclusively through canonical `ComponentCodec` / `SceneSerializer` section blocks, covering 100% of M14–M20 and Plugin `ExtensionDocument` components with zero per-component wrapper maintenance.
3. **Snapshot-Diff Editor Scene Undo/Redo (`SceneTransactionHistory`):**
   - Establish a unified Scene transaction stack in `Engine/Scene` / `EditorLayer` built on deterministic per-entity/subtree `BlockText` component snapshots, UUID-preserving entity restoration, and Jolt `EditorPhysics()` body synchronization.
   - Coalesce continuous gizmo drags, Inspector slider scrubs, `M17-12` Pilot Camera flights, hierarchy reparenting, and prefab override/revert mutations into single atomic undo steps without per-component command boilerplate.
4. **Sectioned 64-Bit Derived Container (`AXDC`) & Content-Addressed `DerivedCacheStore` (M23-Ready):**
   - Replace the disposable `.cook-cache` deleted on every export (`AssetCooker.cpp:424`) with a persistent, concurrency-safe `<ProjectRoot>/Intermediate/DerivedCache/` store keyed by a 256-bit SHA-256 `DerivedProductKey` and backed by a unified 64-bit `SectionedBinaryContainer` (`Magic = "AXDC"`).
   - `.axlebin` v2 stores mandatory `LOD0` (`BASE`) in M21 so M23 (`M23-B1`, `M23-E1`, `M23-H1`) appends optional `LODS`, `MSHL`, and `CDAG` sections with automatic `LOD0` fallback and zero container format rewrite.
5. **End-to-End Desktop BCn Texture Pipeline (`.axletex` + `RHITexture` `BC1..BC7`):**
   - Add pinned CPU-only encoders (`ThirdParty/stb/stb_dxt.h` + `ThirdParty/bc7enc_rdo`), linear-light sRGB mip downsampling, 3D-vector-renormalized normal mips, `.axletex` (`AXDC`) containers, and `RHITextureFormat` `BC1`/`BC3`/`BC4`/`BC5`/`BC6H`/`BC7` (`UNORM`/`SRGB`) upload across D3D12 (256B row-pitch aligned), Vulkan 1.3 (texel row-length aligned), and OpenGL 4.5 (`BPTC`/`S3TC` + CPU decode fallback).
   - Provide shared HLSL 2-channel `BC5` Z-reconstruction (`UnpackNormalMapSample`) in `SurfaceLightingCommon.hlsli` and `MaterialSurface.hlsl`.
6. **DXC-Free Shipping Shader + Reflection Prewarm (`.axleshader`):**
   - Precompile reachable Engine pass permutations, M16 `MaterialGraph` variants (including M20 `Particle*` stage bindings), and M20 `VFXGpuCustomGraphCS` compute shaders into `.axleshader` (`AXDC`) blobs bundling **both** portable bytecode (`DXIL`/`SPIR-V`) and serialized `RHIShaderReflection`.
   - Eliminate runtime `dxcompiler.dll` / `dxil.dll` requirements on 100% cache-hit shipping launches while keeping driver-specific PSO caches (`ID3D12PipelineLibrary` / `VkPipelineCache`) strictly outside `Data.axlepak` under user-local `<LocalAppData>`.
7. **Hardened 64-Bit Lock-Free `AXPK` v2 Archive, `LZ4_HC` Compression, Strict Package-Only VFS & Atomic Swap:**
   - Replace 32-bit `long` `fseek`/`ftell` (>2 GB overflow), unguarded shared `FILE*` reads, warn-only CRC mismatches, silent disk fallback in `FileSystem`, and destructive in-place `Data.axlepak` writes with 64-bit OS `pread` (`OVERLAPPED` `ReadFile` / `pread64`), `ThirdParty/lz4` bounded compression, hard CRC/bounds rejection, byte-identical lexicographic TOCs, `FileSystem::SetStrictPackageMode(true)`, and two-step atomic directory publication with `ExportReceipt.json`.

---

## 2. 6-Level Module Ownership (`scripts/architecture_rules.json`)

Every M21 subsystem adheres to [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and passes `scripts/check_architecture.py` with zero baseline allowances (`Engine/Cooker` and `Tools/AxleCooker` mirror `Engine/ScriptTooling` as `Level 5` Editor/CI tooling excluded when `AXLE_BUILD_EDITOR=OFF` and `AXLE_BUILD_TESTS=OFF`):

| Layer / Module | Owns in M21 | Must Exclude |
| :--- | :--- | :--- |
| `Level 0` · `Engine/Core` | 64-bit lock-free `AXPK` v2 `Package` / `PackageWriter` (`ThirdParty/lz4` `LZ4_HC` private to `Core`, hard CRC32/bounds checks, deterministic TOC); `SectionedBinaryContainer` (`AXDC`) + SHA-256 `DerivedKey` utility; `FileSystem::SetStrictPackageMode(bool)` & atomic staging/swap helpers; `DecodedImage::CookedPixelFormat` (`BC1..BC7` mip spans) | `RHI`, `Renderer`, `Scene`, `Cooker`, `UI`, `Editor`, `<imgui.h>`, DXC |
| `Level 1` · `Engine/Platform` & `Engine/RHI` | **`RHI`:** `RHITextureFormat` `BC1..BC7` (`UNORM`/`SRGB`) + NRI mappings + `RHIStreamer` mip upload (256B D3D12 pitch / VK row length) & capability queries; `.axleshader` (`META` + `BCOD` + `REFL`) binary reader/writer + `RHIShaderCompiler` CPU-only compile/reflect/cache-hit lookup (zero `RHIDevice::Init` required for cooking). **`Platform`:** OS 64-bit lock-free file pread primitives & `<LocalAppData>` user cache path discovery | `Asset`, `Scene`, `Cooker`, `UI`, `Editor`, `<imgui.h>` |
| `Level 2` · `Engine/Asset`, `Renderer`, `Animation`, `VFX`, `UI2D`, `Project` | **`Asset`:** `AssetKind::Prefab` / `AssetType::Prefab` `.axleasset` (purging entity `.axle` `Assembly`), `.axlebin` v2 (`AXDC` `BASE` LOD0), `.axletex` metadata/schema, typed `Enumerate*Dependencies()` interfaces. **`Project`:** `ProjectConfig` (`SchemaVersion = 2`: `IncludedScenes`, `DynamicAssetRoots`, `DefaultCookProfile`). **`Renderer`:** `ImageTextureCache` BCn/GL fallback + HLSL `UnpackNormalMapSample` & driver PSO cache outside pak. **`Animation`, `VFX`, `UI2D`:** Domain typed dependency providers & shader prewarm keys | `ImGui`, `Editor`, `Cooker` orchestration, `PackageWriter` direct calls from `Scene`/`UI` |
| `Level 3` · `Engine/Scene` & `SceneData` | Canonical `ComponentCodec`-backed `PrefabSerializer` & `PrefabComposer` (nested variant inheritance, `CombinePrefabNodeUUID`, cycle guard, `UnresolvedOverrides`, `Revert`/`Apply`/`Unpack`); `SceneTransactionHistory` (entity/subtree `BlockText` snapshot-diff undo/redo + `EditorPhysics()` Jolt sync); `EntityStateComponent::EditorOnly` pre-traversal filtering; `MaterialTextureCache` `.axletex` transparency | `AssemblyNode` flag structs, `<imgui.h>`, `PackageWriter`, `Cooker` |
| `Level 5` · `Engine/Cooker` & `Tools/AxleCooker` | **Allowed Links (`Cooker`):** `Axle::Core`, `Axle::Platform`, `Axle::RHI` (CPU `RHIShaderCompiler` only), `Axle::Asset`, `Axle::Project`, `Axle::SceneData`, `Axle::Animation`, `Axle::VFX`, `Axle::UI2D`, `Axle::Plugin`, `Axle::PluginRuntime`, `Axle::PluginServices`, `Axle::Scene`. Owns `CookGraphBuilder`, `AssetLinter` (`JSON v1` diagnostics + deterministic exit codes), `DerivedCacheStore`, `TextureCooker` (`stb_dxt` + `bc7enc_rdo` private), `ShaderPrewarmer`, `ProjectCooker`, `ExportReceipt.json`, and `AxleCooker.exe` headless CLI | **`Axle::UI`, `Editor`, `Runtime`, `Scripts`, `<imgui.h>`, `<ImGuizmo.h>`, `RHIDevice::Init`, OS windows** |
| `Level 5` · `Engine/UI`, `Editor`, `Runtime` | **`UI` & `Editor`:** `PrefabStudioPanel` (replacing `AssemblyEditorPanel`), `EntityInspector` variant override/revert/unresolved UI, `SceneHierarchyPanel` Prefab actions, `EditorLayer` Undo/Redo shortcuts (`Ctrl+Z`/`Ctrl+Y`) + cancellable `ProjectCooker` export worker + shared preflight diagnostics; `OPT-09` `RuntimeBuild` snapshot preservation. **`Runtime`:** `FileSystem::SetStrictPackageMode(true)` in packaged startup, `--check-content` validation, DXC-free `.axleshader` hit path, `OpenGL` BCn fallback | Entity `.axle` `Assembly` dialogs, loose disk fallbacks in strict packaged mode, `<imgui.h>` in `Runtime`/`Scripts` |

---

## 3. Core Architecture Diagrams

### 3.1. End-to-End Authoring, Dependency Graph, Derived Cache & Atomic Packaging Pipeline

```mermaid
flowchart LR
    Edit["SceneTransactionHistory & Prefab Variants (.axleasset)"] --> Snap["CookSnapshot & ProjectConfig v2"]
    Snap --> Graph["CookGraphBuilder (Typed Domain Edges & EditorOnly Pruning)"]
    Graph --> Lint["AssetLinter (Headless JSON v1 & Shared Editor Preflight)"]
    Graph --> Cache["DerivedCacheStore (SHA-256 Key -> AXDC Blobs)"]
    Cache --> Bin[".axlebin v2 (BASE LOD0 / M23 Ready)"]
    Cache --> Tex[".axletex (Linear/Normal Mips + BC1..BC7)"]
    Cache --> Shd[".axleshader (DXIL / SPIR-V + Reflection)"]
    Graph --> Stage["Staging Dir (AXPK v2 LZ4_HC + ExportReceipt.json)"]
    Bin --> Stage
    Tex --> Stage
    Shd --> Stage
    Stage --> Verify["Staged Package::VerifyIntegrity & AxleRuntime --check-content"]
    Verify --> Swap["Atomic Directory Swap (Prior Good Kept on Failure)"]
    Swap --> Pak["Strict Package-Only AxleRuntime (D3D12 / Vulkan / OpenGL)"]
```

### 3.2. Nested Prefab Variant Deterministic Composition & Override Model

```mermaid
flowchart TD
    Base["Base Prefab (.axleasset, AssetKind::Prefab)"] --> Variant["Variant Prefab (.axleasset: basePrefabUUID + Overrides + Added/Removed Nodes)"]
    Variant --> Comp["PrefabComposer (Cycle Guard <= 16 + Root-to-Leaf Apply)"]
    Scene["Scene PrefabInstanceComponent (SourceUUID, InstanceNodeUUID, IsRoot)"] --> Comp
    Comp --> Identity["CombinePrefabNodeUUID(MountUUID, NodeUUID) -> Stable Deterministic UUID"]
    Comp --> Valid["Live ECS Hierarchy & ComponentCodec State"]
    Comp --> Unres["UnresolvedOverrides Bucket (Preserved Non-Destructively for Inspector Repair)"]
    Valid --> Undo["SceneTransactionHistory (BlockText Subtree Diff & Jolt EditorPhysics Sync)"]
```

---

## 4. Detailed Subsystem Contracts

### 4.1. Canonical Prefab & Nested Variant Schema (`AssetKind::Prefab` + `PrefabComposer`)

- **Canonical File Format (`.axleasset`, `AssetKind::Prefab`):** Permanently removes entity-prefab `.axle` (`AssetType::Assembly` and `AssemblyNode`). Root block `Prefab { schemaVersion: 1 ... }` carries an AF-01 `# AxleFileIdentity: 1 <UUID>` header. Static geometry `.axle`/`.axlemesh` files remain dedicated mesh inputs (`AssetKind::Mesh`).
- **Base & Variant Representation:**
  - A **Base Prefab** stores `Nodes[]`, where each node contains `nodeUUID`, `parentNodeUUID`, `tag`, `enabled`, `visible`, `editorOnly`, `hiddenInGame`, `layer`, `gameplayTags[]`, optional nested child `PrefabRef { prefabUUID, prefabPath, mountNodeUUID }`, and canonical `ComponentCodec` / `SceneSerializer` component text blocks.
  - A **Prefab Variant** stores `basePrefabUUID`, `basePrefabRef`, `AddedChildNodes[]`, `RemovedNodeUUIDs[]`, `AddedComponents[]`, `RemovedComponents[]`, and `PropertyOverrides[]`—never mutating its base `.axleasset`.
- **Deterministic Nested Identity & Addressable Overrides:**
  - Every instantiated node resolves its deterministic instance node key via **`CombinePrefabNodeUUID(MountNodeUUID, ChildNodeUUID)`** (64-bit SplitMix64/FNV-1a domain mix guaranteed non-zero), ensuring multi-level nested prefabs have unique, collision-free, reorder-safe identities without regenerating random UUIDs per load.
  - Each `PropertyOverride` targets **`(TargetNodeUUID, ComponentName, PropertyPath)`** (typed scalar, vector, color, enum, asset UUID/path, or nested collection element key covering `ScriptStack` fields, `MaterialGraph` overrides, `VFX` parameters, `Animator` defaults, and Plugin `ExtensionDocument` properties).
- **Composition, Cycle Safety & Repair Workflow (`PrefabComposer`):**
  - Resolves inheritance chains root-to-leaf up to **`MaxPrefabInheritanceDepth = 16`**; inheritance cycles or missing base prefabs emit typed errors and fail instantiation/linting cleanly without infinite recursion.
  - When a base prefab deletes/renames a node or component, matching stale overrides move into a non-destructive **`UnresolvedOverrides`** list visible in `EntityInspector` for manual revert or rebinding—never silently dropped.
  - Supports `RevertProperty`, `RevertComponent`, `RevertAllOverrides`, `ApplyOverridesToBase` (atomic `WriteIdentifiedTextFile` on immediate base), and `UnpackPrefab` (preserving current composed values and stripping `PrefabInstanceComponent`), plus typed `BasePrefab` and overridden asset dependency edges exposed directly to `CookGraphBuilder`.

### 4.2. Editor Scene Undo/Redo (`SceneTransactionHistory`)

- **Unified Transaction API (`Engine/Scene` + `EditorLayer`):** Provides `BeginTransaction(label)`, `CommitTransaction()`, `CancelTransaction()`, `Undo()`, `Redo()`, and `Clear()` bounded by **`MaxTransactions = 128`** or **`64 MiB`** retained diff memory. Tracks `WorkingRevision` vs `SavedRevision` to drive scene dirty state cleanly.
- **Snapshot-Diff Model (`BlockText` Entity/Subtree Records):**
  - Each transaction captures affected entity UUIDs (`IDComponent::ID`) and their canonical `BlockText` serialized state + `HierarchyComponent` `(ParentUUID, SiblingIndex)` before and after mutation (creating/deleting entities, reparenting, component field edits, `TransformComponent` gizmos, `M17-12` Pilot Camera transform commits, and Prefab override/revert actions).
  - Undo/Redo restores exact `UUID`s and sibling order, runs `EntityStateComponent` propagation, and rebuilds affected `EditorPhysics()` Jolt bodies deterministically.
- **Coalescing & Play/Stop Isolation:** Continuous gizmo drags, Inspector slider scrubs, and Pilot Camera mouse flights merge inside one open transaction keyed by `(TargetUUID, Component, Property)` so releasing the mouse commits **one atomic undo step**. Entering Play/Pause freezes Scene Undo recording; `OnSceneStop()` restores the pre-Play Edit snapshot while keeping the Edit transaction stack intact.

### 4.3. `ProjectConfig` v2, Typed Dependency Graph & Headless Linter (`CookGraphBuilder` + `AssetLinter`)

- **`ProjectConfig` (`SchemaVersion = 2`):** Extends `Project.hpp` / `ProjectSerializer` with:
  - `StartScene` (implicit root `#0`), `IncludedScenes[]` (additional packable scenes), `DynamicAssetRoots[]` (explicit runtime-spawned asset paths/folders such as dynamic prefabs/VFX), `DefaultCookProfile` (`Development` | `Shipping`), and typed `CookProfiles` (`MaxTextureResolution`, `TextureCompressionPolicy`, `CompressionLevel`).
- **Pre-Traversal `EditorOnly` Stripping & Typed Edges:**
  - `CookGraphBuilder` constructs an immutable `CookSnapshot` and evaluates **`TypedAssetEdge`** records (`{ SourceUUID, SourcePath, SourceFieldOrNode, TargetUUID, TargetPath, TargetKind, Requirement }`, where `Requirement` is `RequiredRuntime | OptionalWithFallback | EditorOnly | DynamicRuntimeTarget`).
  - During `Scene` and `Prefab` traversal, any entity subtree with `EntityStateComponent::EditorOnly == true` is **pruned before following outgoing component references**. Shared assets also referenced by non-`EditorOnly` entities remain included (`RequiredRuntime`), while `EditorOnly`-exclusive references are recorded solely for exclusion and orphan reporting.
- **Authoritative Domain Providers:**
  1. `Scene` & `Prefab`: Scenes, nested base Prefab chains, overridden component asset refs, `ScriptStackComponent` class names validated against static shipping script registration, and `Plugin` `ExtensionDocument` attachments.
  2. `Material` & `MaterialGraph`: Textures, normal/ORM maps, custom HLSL snippets, and `MaterialGraph` texture/sub-graph nodes.
  3. `Canvas2D` (`M18`): `UIDocumentDef::EnumerateDependencies()` (`Image`, `Font`, `CanvasTemplate`, ignoring `rt://` `DynamicRuntimeTarget`).
  4. `Animation` (`M19`): `Skeleton`, `SkeletalMesh` + `.skelgeom` v3, `AnimatorController`, `AnimationClip`, slot materials; explicitly strips `AnimationRetargetProfile` and raw `.fbx`/`.gltf`/`.glb` and flags runtime references to them as errors.
  5. `VFX` (`M20`): `ParticleEmitter` v3 textures/materials/`MeshSurface` `.axlemesh`/child sub-emitter `ParticleEmitter` refs + shader prewarm keys.
  6. `Audio` & `Plugins`: Audio buffers and `OPT-09` `Plugins/<plugin-id>/...` overlays (rejecting path escapes and overlay key collisions).
- **Headless Linter (`AxleCooker lint`) & Shared Editor Preflight:**
  - CLI command: `AxleCooker lint --project <path> [--profile Development|Shipping] [--format text|json] [--warnings-as-errors]`.
  - Runs strictly on CPU with zero UI/GPU/window creation, emitting deterministic diagnostics sorted by `(Severity, SourcePath, FieldOrNode, Code)` containing root-to-error dependency provenance chains.
  - **Machine-Readable `JSON v1` & Fixed Exit Codes:** `0` = Pass (`0` errors, or warnings only without `--warnings-as-errors`), `1` = Lint failure (`MissingRequired`, `PrefabCycle`, `UnresolvedPrefabOverride`, `InvalidProfileTexture`, `ShaderCompileError`, `PathEscape`, `DuplicateNormalizedKey`, `MissingScriptSymbol`, `EditorOnlyLeak`), `2` = CLI/argument/project load error, `3` = Internal/I/O error. Editor Export runs the exact same `AssetLinter` preflight before touching staging.

### 4.4. `SectionedBinaryContainer` (`AXDC`) & Content-Addressed `DerivedCacheStore` (M23 Seam)

- **64-Bit `AXDC` Container Format:** Shared by `.axlebin` v2, `.axletex`, `.axleshader`, and future M23 geometry derivatives:
  - **`AXDCHeader` (64 bytes):** `Magic[4] = {'A','X','D','C'}`, `uint32_t ContainerVersion = 1`, `char DomainFourCC[4]` (`MESH` | `TEX2` | `SHDR`), `uint32_t Flags`, `uint32_t SectionCount`, `uint64_t PayloadOffset64`, `uint64_t TotalSize64`, `uint8_t ProductKey[32]` (SHA-256), `uint32_t HeaderCRC32`.
  - **`AXDCSectionEntry` (32 bytes each, contiguous after header):** `char SectionFourCC[4]`, `uint32_t SectionSchemaVersion`, `uint32_t SectionFlags` (`Mandatory = 1 << 0`, `OptionalFallback = 1 << 1`), `uint32_t Reserved`, `uint64_t Offset64`, `uint64_t Size64`, `uint32_t SectionCRC32`, `uint32_t UncompressedSizeOrFlags`.
- **Content-Addressed Cache Store (`<ProjectRoot>/Intermediate/DerivedCache/`):**
  - `DerivedProductKey` = `SHA-256(CanonicalAssetUUID | NormalizedPath | SourceContentHash | TransitiveDepsHash | CookProfileHash | ProducerSchemaAndToolVersion)`.
  - Worker writes complete temp `.tmp.<pid>.<tid>` payload, validates header/section CRCs and bounds, and atomically renames into `<KeyHex[0..1]>/<KeyHex>.axdc`. Missing or corrupt cache entries automatically rebuild from the source snapshot without failing the cook.
- **Explicit M23 Geometry Forward-Compatibility:**
  - M21 migrates static mesh `.axlebin` onto `AXDC` containing mandatory section **`BASE`** (`LOD0` vertex/index buffers + bounds).
  - M23 (`M23-B1`, `M23-E1`, `M23-H1`) appends optional sections **`LODS`** (autoLOD chain), **`MSHL`** (flat meshlets), and **`CDAG`** (cluster hierarchy) under `OptionalFallback`. Any reader or runtime encountering incompatible `SectionSchemaVersion` or corrupt optional section CRC emits a diagnostic and falls back cleanly to mandatory **`BASE`** (`LOD0`).

### 4.5. Texture Cooking, Color-Space Mips & BCn Runtime Upload (`.axletex`)

- **Encoding & Mip Generation (`Engine/Cooker`):**
  - Pinned pure-CPU encoders: **`ThirdParty/stb/stb_dxt.h`** (`BC1`/`BC3`/`BC4`/`BC5`) and **`ThirdParty/bc7enc_rdo`** (`BC6H`/`BC7`), both compiled strictly as CPU sources inside `Axle::Cooker`.
  - Enforces profile `MaxResolution` (downscale with filter or reject per profile), mip chain generation in **linear light** for sRGB `Color` textures (with optional alpha coverage preservation for cutout maps), **3D unit-vector renormalization** on every `NormalMap` mip, and `4x4` block-dimension rules (`UI`/non-multiple-of-4 or `< 4x4` textures stay uncompressed `RGBA8` per explicit policy).
  - **Format Selection Matrix:** `Color` (opaque) -> `BC1_UNORM_SRGB` or `BC7_SRGB`; `Color + Alpha` -> `BC7_SRGB` (`BC3_SRGB` fast mode); `NormalMap` -> `BC5_UNORM` (2-channel XY tangent normal); `Data` (ORM/Roughness/Mask) -> `BC7_UNORM` or `BC4_UNORM` (single-channel); `CubemapHDR`/HDR -> `BC6H_UF16` or `RGBA16F` uncompressed fallback.
- **`.axletex` Runtime Decode & Cross-Backend Upload:**
  - `.axletex` (`AXDC` `TEX2`) holds `META` (dimensions, mip count, `CookedPixelFormat`, color space, normal/sRGB flags) and `MIPS` (mip-0..N raw/BCn blocks).
  - `DecodedImage` extends `CookedPixelFormat` (`RGBA8_UNORM`, `RGBA8_SRGB`, `RGBA16_FLOAT`, `RGBA32_FLOAT`, `BC1_UNORM`, `BC1_SRGB`, `BC3_UNORM`, `BC3_SRGB`, `BC4_UNORM`, `BC5_UNORM`, `BC6H_UF16`, `BC7_UNORM`, `BC7_SRGB`).
  - `RHITextureFormat` + NRI upload in `RHIStreamer` adds block-aligned slice uploads (D3D12 256-byte row-pitch alignment; Vulkan 1.3 `bufferRowLength` / `bufferImageHeight` texel rules; OpenGL 4.5 `ARB_texture_compression_bptc` / `EXT_texture_compression_s3tc` with deterministic CPU BCn-to-RGBA8/16F software decode fallback when unsupported).
  - **Shader Normal Unpack Contract:** `SurfaceLightingCommon.hlsli` and `MaterialSurface.hlsl` share **`UnpackNormalMapSample(float4 sampleValue)`**, reconstructing `Z = sqrt(saturate(1.0 - dot(xy, xy)))` when `z` is decoded as zero (`BC5_UNORM` `[x, y, 0, 1]`) while preserving 3-channel normal maps (`BC7_UNORM` / `RGBA8_UNORM`).
  - `LoadImageSource("textures/albedo.png", ...)` transparently resolves cooked `textures/albedo.png.axletex` inside strict mounted `.axlepak` archives before PNG decode, ensuring zero scene path rewrites.

### 4.6. Offline Shader + Reflection Prewarm (`.axleshader`)

- **Unified Prewarm Closure:** `ShaderPrewarmer` enumerates and compiles all reachable shader permutations for target backends (`DXIL` for D3D12, `SPIR-V` for Vulkan 1.3):
  1. Engine fixed passes (`ForwardScene`, `ForwardPBR`, `Skybox`, `Velocity`, `Shadow`, `GeometrySurface`, `Canvas2D`, `VFXParticleUber`, `VFXSimulationCS`, `TAA`, `HiZ`, `Bloom`, `ToneMapping`, `SkeletalMesh`). (Deferred M16 RT permutations activate only when M16 RT capability/release is enabled.)
  2. Reachable M16 `MaterialGraph` lowered HLSL variants (static, skinned, and M20 `Particle*` stage variants).
  3. Reachable M20 `VFXGpuCustomGraphCS` compute shaders (`M20-C3.1` prewarm keys).
- **`.axleshader` (`AXDC` `SHDR`) & DXC-Free Shipping Startup:**
  - Each prewarmed entry stores `META` (canonical `ShaderPrewarmKey` + backend + shader model + compiler version + include hash), `BCOD` (`DXIL` or `SPIR-V` bytes), and `REFL` (deterministic binary-serialized `RHIShaderReflection`).
  - In **Shipping** packaged mode, `RHIShaderCompiler` / pass startup resolves `BCOD` + `REFL` straight from mounted `Data.axlepak` using `RHIShaderBytecode` + deserialized `RHIShaderReflection`—requiring **zero `dxcompiler.dll` or `dxil.dll` load** on 100% cache hit. In **Development** mode, missing/stale entries fall back to live VFS `IDxcIncludeHandler` DXC compilation with an explicit diagnostic.
  - Driver/hardware-specific PSO caches (`ID3D12PipelineLibrary` / `VkPipelineCache`) are keyed by `(AdapterVendorId, DeviceId, DriverVersion, ShaderProductKey)` and stored strictly outside `Data.axlepak` under `<LocalAppData>/AxleEngine/PSOCache/`.

### 4.7. `AXPK` v2 Archive, Strict Package-Only VFS & Atomic Generation Publication

- **64-Bit Lock-Free `AXPK` v2 Binary Format (`Engine/Core/include/Axle/Package.hpp`):**
  - `PackageHeader` v2 (`Magic = "AXPK"`, `Version = 2`, `Flags`, `EntryCount`, `TableOfContentsOffset64`, `TableOfContentsSize64`, `DataOffset64`, `TotalDataSize64`, `TOCCRC32`) + `PackageEntry` v2 (`AssetUUID`, `Type`, `VirtualPath`, `Offset64`, `Size64`, `CompressedSize64`, `CompressionCodec`, `UncompressedCRC32`).
  - **Concurrency & Bounds Safety:** Replaces `fseek(long)`/`ftell()` and single shared `FILE*` with stateless **64-bit OS `pread`** (`OVERLAPPED` `ReadFile` on Windows, `pread64` on POSIX) so `enkiTS` worker threads can decompress independent entries concurrently with zero file-cursor lock contention and full `> 4 GiB` archive support.
  - **Bounded Compression & Hard Integrity:** Uses pinned `ThirdParty/lz4` (`LZ4_HC`) when compressed size saves `>= 2%`, enforcing `CompressedSize <= MaxCompressedEntryBytes` and `UncompressedSize <= MaxEntryUncompressedBytes` (decompression-bomb guard). Any TOC truncation, out-of-bounds `[Offset, Offset + CompressedSize]`, duplicate normalized path collision, LZ4 decode error, or CRC32 mismatch **fails hard** (returns empty/error status, never silent warning + corrupt bytes).
  - **Bit-Exact Determinism:** `PackageWriter::Finish()` sorts `m_PendingEntries` lexicographically by canonical normalized `VirtualPath` and omits volatile filesystem timestamps so identical snapshots yield byte-identical SHA-256 `Data.axlepak` archives.
- **Strict Package-Only VFS (`FileSystem::SetStrictPackageMode`):**
  - Packaged `AxleRuntime` sets `FileSystem::SetStrictPackageMode(true)` immediately after mounting `Data.axlepak`, blocking **all** loose disk fallback reads against `assets/`, `Engine/Resources/`, or `cwd` across `ReadTextFile`, `ReadBinaryFile`, `Exists`, and `ResolveAssetPath` (only user-local `<LocalAppData>` PSO caches remain external).
- **Cancellable Staging, Receipt & Atomic Publication:**
  - `EditorLayer` runs `ProjectCooker` on a background worker with bounded cancellation checkpoints.
  - Cooking writes into `<OutputDir>.staging/`, validates `Package::VerifyIntegrity()`, runs `AxleRuntime --check-content` against the staged directory, emits **`ExportReceipt.json`** (toolchain, project/snapshot hash, profile, entry count, SHA-256 hashes of pak/exe/shader/texture totals, cache hits/misses), and swaps `<OutputDir>.staging/` -> `<OutputDir>` atomically (retaining the prior valid export untouched on any failure or cancellation).

---

## 5. Critical Architectural Invariants

1. **Zero-ImGui & Zero-GPU Lock in `Cooker`:** `Engine/Cooker` and `Tools/AxleCooker` never link `Axle::UI`, `Editor`, `Runtime`, or `Scripts`, never include `<imgui.h>`, and never initialize an RHI GPU device (`RHIDevice::Init`).
2. **Canonical `.axleasset` Prefab Only (No Entity `.axle` `AssemblyNode`):** Every prefab/variant uses `AssetKind::Prefab` + `ComponentCodec` section blocks; legacy `.axle` `AssemblyNode` flag structs are permanently removed.
3. **Deterministic Nested Prefab Identities:** `CombinePrefabNodeUUID(MountNodeUUID, ChildNodeUUID)` guarantees reproducible node addressing across machines, loads, and multi-level nested prefabs; unresolved overrides remain intact for non-destructive repair.
4. **`EditorOnly` Subtree Pruning Before Closure:** `EntityStateComponent::EditorOnly == true` entities and their exclusive references never enter shipping `Data.axlepak` dependency closures, while shared assets stay preserved.
5. **64-Bit Lock-Free VFS & Hard Integrity Failure:** `Package` supports `> 4 GiB` archives via stateless 64-bit OS `pread`; corrupt headers, bounds overflows, LZ4 decode failures, or CRC mismatches fail hard without returning corrupted payloads.
6. **Strict Package-Only Runtime Isolation:** When `FileSystem::SetStrictPackageMode(true)` is active in packaged `AxleRuntime`, zero loose disk `assets/` or `Engine/Resources/` fallbacks can mask missing `.axlepak` entries.
7. **DXC-Free Shipping Cache-Hit Path:** Shipping `Data.axlepak` launches resolve prewarmed `.axleshader` bytecode + reflection from VFS with zero runtime `dxcompiler.dll` / `dxil.dll` invocation; driver PSO caches stay outside the package.
8. **Bit-Identical Deterministic Packaging:** Lexicographic TOC sorting and timestamp-free `AXDC`/`AXPK` headers ensure identical inputs produce byte-identical `Data.axlepak` SHA-256 digests.
9. **Atomic Generation Swap & Rollback Preservation:** Staging failure, linter failure, `--check-content` rejection, or user cancellation leaves any previous valid export directory completely usable.
10. **M23 Forward-Compatible Derived Sections:** `.axlebin` v2 `AXDC` `BASE` (`LOD0`) coexists seamlessly with future M23 optional `LODS`/`MSHL`/`CDAG` sections and automatic `LOD0` fallback.

---

## 6. Cross-Milestone Integration Contracts

- **Upstream Inputs:**
  - **[M16 Material Graph Studio (`MAT-E`)](../MILESTONE_16_RAY_TRACING/PLAN.md#material-graph-studio):** Supplies `MaterialGraph` HLSL lowering + dependency edges for prewarm (`M21-B3.1`). Hardware Ray Tracing (`RT-01`..`RT-09`) stays deferred per [`ROADMAP.md`](../../../ROADMAP.md); RT shader prewarm permutations remain gated until M16 RT activates.
  - **[M17 Core Systems](../MILESTONE_17_CORE_SYSTEMS/ARCHITECTURE.md):** Supplies `PrefabInstanceComponent`, `EntityStateComponent::EditorOnly`, `ScriptStackComponent`, `Pilot` Camera (`M17-12` undo integration), and `InputActionMap` persistence.
  - **[M18 Canvas2D](../MILESTONE_18_CANVAS2D/ARCHITECTURE.md), [M19 Animation](../MILESTONE_19_ANIMATION/ARCHITECTURE.md), [M20 VFX](../MILESTONE_20_VFX/ARCHITECTURE.md):** Supply `UIDocumentDef::EnumerateDependencies()`, `Animation*` dependency edges (`.skelgeom` v3, excluding `AnimationRetargetProfile`/raw DCC), and `ParticleEmitter` v3 dependencies + `VFXGpuCustomGraphCS` prewarm keys + VFS `IDxcIncludeHandler`.
  - **[OPT-09 Export Baseline](../../reviews/OPT_09_IMPLEMENTATION.md):** `RuntimeBuild` static module composition, toolchain cache locking, `--check-content`, and `Plugins/<id>/...` overlays remain authoritative and integrate directly with `ProjectCooker` + `ExportReceipt.json`.
- **Downstream Handoffs:**
  - **[M22 Simulation Scale](../MILESTONE_22_SIMULATION_SCALE/PLAN.md):** Reuses `AssetKind::Prefab` and M21's integrated packaged scene baseline for scale stress testing.
  - **[M23 Scalable Geometry](../MILESTONE_23_GEOMETRY_VISIBILITY/ARCHITECTURE.md):** Directly consumes M21's `SectionedBinaryContainer` (`AXDC`), `DerivedCacheStore`, `.axlebin` v2 `BASE` fallback contract, and canonical packaged gameplay fixture + deterministic replay trace (`LODS`/`MSHL`/`CDAG` sections).
  - **[M25 Performance & Rollout](../MILESTONE_25_PERFORMANCE_ROLLOUT/PLAN.md):** Benchmarks BCn VRAM/bandwidth savings, `LZ4_HC` archive load/size budgets, DXC-free shader prewarm cold-start timings, and final shipping defaults atop M21 artifacts.
