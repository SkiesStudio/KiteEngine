# Milestone 21 — Prefab Variants, Asset Cooking, Headless Linting and Packaged Runtime Architecture

**Status** — Proposed Clean-Slate v2 target for **Phase 50** (8 Batches `M21-A0`..`M21-C2` / 5 Release Waves / 17 Atomic Checkpoints `M21-A0.1`..`M21-C2.3`; C++ implementation activates only on explicit user release after M20 completion, while `Phase 50.0` `M21-A0.*` depends solely on landed M17–M20 Wave 1 contracts). Builds directly atop [M16 Material Graph Studio (`MAT-E`)](../MILESTONE_16_RAY_TRACING/PLAN.md#material-graph-studio), [M17 Core Systems](../MILESTONE_17_CORE_SYSTEMS/ARCHITECTURE.md) (`PrefabInstanceComponent`, `EntityStateComponent::EditorOnly`, `ScriptStackComponent`, Pilot Camera), [M18 Canvas2D](../MILESTONE_18_CANVAS2D/ARCHITECTURE.md), [M19 Animation](../MILESTONE_19_ANIMATION/ARCHITECTURE.md), [M20 VFX](../MILESTONE_20_VFX/ARCHITECTURE.md), and the [OPT-09 Export Baseline](../../reviews/OPT_09_IMPLEMENTATION.md); hands off derived containers and the canonical packaged gameplay fixture to [M23 Scalable Geometry](../MILESTONE_23_GEOMETRY_VISIBILITY/ARCHITECTURE.md) and [M25 Performance & Rollout](../MILESTONE_25_PERFORMANCE_ROLLOUT/PLAN.md). [Execution and acceptance plan](PLAN.md).

---

## 1. Clean-Slate Policy (Zero Legacy Dual Paths, Zero Layer Hacks)

Milestone 21 executes a clean-slate architectural refactor from unified component serialization and scene-authoring transactions through headless linting, derived asset caching, BCn/shader cooking, and strict package-only runtime execution—eliminating seven structural bottlenecks present in the pre-M21 codebase:

1. **Dedicated Pure-CPU/DXC Orchestration Module (`Engine/Cooker` + `Tools/AxleCooker` CLI):**
   - Retire the legacy `Engine/Asset/src/AssetCooker.cpp` full-directory scanner and its Editor `std::function` string-guessing shims (`InspectAssetDependencies`, `collectBuiltInParticleDeps`).
   - Keep `Engine/Asset` strictly at `Level 2` (`Axle::Core` link only) and introduce **`Axle::Cooker`** (`Engine/Cooker`) plus standalone headless **`AxleCooker.exe`** (`Tools/AxleCooker`) at `Level 5` (`Zero-ImGui`, `Zero-Window`, `Zero-GPU-Device`), shared identically by CLI CI/linting and `EditorLayer`'s cancellable background export worker.
   - Ensure shipping builds configured with `AXLE_BUILD_EDITOR=OFF AXLE_BUILD_TESTS=OFF` exclude `Engine/Cooker`, `Tools/AxleCooker`, and the `ThirdParty/bc7enc_rdo` encoder target (`AxleBCnEncode`) completely from compilation.
2. **Unified `SceneComponentCodec`, Canonical `AssetKind::Prefab` (`.axleasset`) & Retirement of `.axle` `AssemblyNode`:**
   - Currently `Engine/SceneData`'s `IComponentCodec` only handles `CopyComponent()` while `SceneSerializer.cpp` (~1,700 lines) and `AssemblySerializer.cpp` (~1,880 lines) duplicate manual YAML-like component I/O. M21 introduces a single **`SceneComponentCodec`** (field-addressable `(ComponentName, PropertyPath)` property-tree read/write/diff/patch/revert) shared identically by `.axlescene`, `AssetKind::Prefab`, `PrefabComposer`, and `SceneTransactionHistory`.
   - Purge entity-prefab `.axle` (`AssetType::Assembly` and hardcoded `HasMesh`..`HasCharacterVFX` flags in `AssemblySerializer.hpp` that omit M17/M18 components such as `EntityStateComponent`, `LayerComponent`, `GameplayTagComponent`, `CameraComponent`, `PlayerControllerComponent`, `ScriptStackComponent`, `UICanvasComponent`, and `PrefabInstanceComponent`) onto canonical `.axleasset` (`Prefab { schemaVersion: 1 ... }`, AF-01 `# AxleFileIdentity: 1`), and cut over `ScriptableEntity::InstantiatePrefab` to `.axleasset`. Keep `.axlemesh` / `.axlebin` strictly for static mesh geometry.
3. **Zero-Disk-Side-Effect Snapshot-Diff Editor Scene Undo/Redo (`SceneTransactionHistory`):**
   - Establish a unified Scene transaction stack in `Engine/Scene` / `EditorLayer` built on deterministic per-entity/subtree `SceneComponentCodec` property-tree snapshots (never invoking `SceneSerializer::SaveCanvasDocuments` or writing `.axleasset` files to disk during undo capture), UUID-preserving entity restoration, and Jolt `EditorPhysics()` body synchronization.
   - Coalesce continuous gizmo drags, Inspector slider scrubs, `M17-12` Pilot Camera flights, hierarchy reparenting, and prefab override/revert mutations into single atomic undo steps without per-component command boilerplate.
4. **Sectioned 64-Bit Derived Container (`AXDC`) & Content-Addressed `DerivedCacheStore` (M23-Ready):**
   - Replace the disposable `.cook-cache` deleted on every export (`AssetCooker.cpp:424`) with a persistent, concurrency-safe `<ProjectRoot>/Intermediate/DerivedCache/` store keyed by a 256-bit SHA-256 `DerivedProductKey` and backed by a unified 64-bit `SectionedBinaryContainer` (`Magic = "AXDC"`, `AXDCHeader = 80B`, `AXDCSectionEntry = 40B`).
   - `.axlebin` v2 stores mandatory `LOD0` (`BASE`) in M21 so M23 (`M23-B1`, `M23-E1`, `M23-H1`) appends optional `LODS`, `MSHL`, and `CDAG` sections with automatic `LOD0` fallback and zero container format rewrite.
5. **End-to-End Desktop BCn Texture Pipeline (`.axletex`, `ImageTextureCache` & Unified `RG -> XYZ` Normal Unpack):**
   - Consolidate BCn compression/decompression onto **one** pinned permissive library (`ThirdParty/bc7enc_rdo`, MIT) split into **`AxleBCnEncode`** (`rgbcx` encode + `bc7enc`, `PRIVATE` to `Cooker` only) and tiny **`AxleBCnDecode`** (`rgbcx` decode + `bc7decomp`, `PRIVATE` to `Renderer` only when `AXLE_ENABLE_GL_COMPATIBILITY=ON` and tests). HDR (`CubemapHDR`) cooks to validated `RGBA16_FLOAT` mip chains (reserving `BC6H_UFLOAT` enum slot for optional future M25 tuning).
   - Extend `DecodedImage` (reusing its existing linear-light sRGB + alpha-weighted mip generator and adding `RenormalizeNormals`, `CookedPixelFormat`, and block-pitch helpers), and upgrade **`ImageTextureCache::GetNative`** (`RHIDevice::UploadData` / `nri::TextureUploadDesc` block `rowPitch`/`slicePitch`) and **`ImageTextureCache::GetGL`** (`glCompressedTexImage2D` + `AxleBCnDecode` CPU fallback), alongside `RHIStreamer::StreamTextureData`.
   - Note that `ForwardPBR.hlsl` and `SurfaceNormal.hlsl` already reconstruct tangent-space Z from `.rg` via `DecodeMaterialNormal(rg)`; unify the same unconditional `RG -> XYZ` reconstruction (`z = sqrt(saturate(1.0 - dot(xy, xy)))`) across `BuiltinMaterialLowerings.cpp::UnpackNormal`, `Checkerboard.frag`, and `VFXParticleUber.hlsl`.
6. **DXC-Free Shipping Shader + Reflection Prewarm (`.axleshader` via Content-Hash Lookup):**
   - Add binary `RHIShaderReflection` serialization and a content-hash VFS prewarm hook inside `RHIShaderCompiler::Compile()` & `LoadOrCompileFromFile()`, allowing both file shaders (Engine passes) and in-memory generated HLSL (`MaterialGraphRuntime`'s 10+ shader stages / 5 merged reflections including M20 `Particle*` variants, and M20 `VFXGpuCustomGraphCS`) to hit `.axleshader` (`AXDC` `SHDR`) blobs inside `Data.axlepak` transparently for selected `--backends=dx12,vulkan` (retaining GLSL `.vert`/`.frag` text for OpenGL).
   - Eliminate runtime `dxcompiler.dll` / `dxil.dll` requirements on 100% cache-hit shipping launches while keeping driver-specific PSO caches (`ID3D12PipelineLibrary` / `VkPipelineCache`) strictly outside `Data.axlepak` under user-local `<LocalAppData>`.
7. **Hardened 64-Bit Lock-Free `AXPK` v2 Archive, `LZ4_HC` Compression, Strict Package-Only VFS & Atomic Swap:**
   - Replace 32-bit `long` `fseek`/`ftell` (>2 GB overflow), unguarded shared `FILE*` reads, warn-only CRC mismatches, silent disk fallback in `FileSystem`, hardcoded `SchemaVersion: 1` `PackagedProject` YAML in `RuntimeBuild.cpp`, and destructive in-place `Data.axlepak` writes with 64-bit OS `pread` (`OVERLAPPED` `ReadFile` / `pread64`), pinned `ThirdParty/lz4` (`BSD-2-Clause`, `PRIVATE` to `Core`) bounded compression, hard CRC/bounds rejection, byte-identical lexicographic TOCs, `FileSystem::SetStrictPackageMode(true)`, and two-step atomic directory publication with `ExportReceipt.json` and `CookManifest`.

---

## 2. 6-Level Module Ownership (`scripts/architecture_rules.json`)

Every M21 subsystem adheres to [`scripts/architecture_rules.json`](../../../scripts/architecture_rules.json) and passes `scripts/check_architecture.py` with zero baseline allowances (`Engine/Cooker` and `Tools/AxleCooker` mirror `Engine/ScriptTooling` as `Level 5` Editor/CI tooling excluded when `AXLE_BUILD_EDITOR=OFF` and `AXLE_BUILD_TESTS=OFF`, while `Editor` gains an explicit `Axle::Cooker` entry in `allowed_target_links`):

| Layer / Module | Owns in M21 | Must Exclude |
| :--- | :--- | :--- |
| `Level 0` · `Engine/Core` | 64-bit lock-free `AXPK` v2 `Package` / `PackageWriter` (`ThirdParty/lz4` `LZ4_HC` private to `Core`, hard CRC32/bounds checks, deterministic TOC); `SectionedBinaryContainer` (`AXDC` `80B` header / `40B` entries) + SHA-256 `DerivedKey` utility; `FileSystem::SetStrictPackageMode(bool)` & atomic staging/swap helpers; `DecodedImage` (`RenormalizeNormals`, `CookedPixelFormat`, linear-light sRGB/alpha mips, block-pitch helpers) | `RHI`, `Renderer`, `Scene`, `Cooker`, `UI`, `Editor`, `<imgui.h>`, DXC, `bc7enc_rdo` |
| `Level 1` · `Engine/Platform` & `Engine/RHI` | **`RHI`:** `RHITextureFormat` `BC1`..`BC5`/`BC7` (`UNORM`/`SRGB`, `BC6H_UFLOAT` reserved) + NRI mappings + `RHIStreamer::StreamTextureData` aligned upload & capability queries; `.axleshader` (`META` + `BCOD` + `REFL`) binary reader/writer + content-hash prewarm hook inside `RHIShaderCompiler::Compile()` & `LoadOrCompileFromFile()` (zero `RHIDevice::Init` required for cooking). **`Platform`:** OS 64-bit lock-free file pread primitives & `<LocalAppData>` user cache path discovery | `Asset`, `Scene`, `Cooker`, `UI`, `Editor`, `<imgui.h>` |
| `Level 2` · `Engine/Asset`, `Renderer`, `Animation`, `VFX`, `UI2D`, `Project` | **`Asset`:** `AssetKind::Prefab` / `AssetType::Prefab` `.axleasset` (purging entity `.axle` `Assembly`), `.axlebin` v2 (`AXDC` `BASE` LOD0), `.axletex` metadata/schema, `AssetManager` (`Sync`/`RelocateAsset`/`RelinkPathReferences` for `basePrefabRef` & `ProjectConfig` v2), `BuiltinMaterialLowerings::UnpackNormal` `RG -> XYZ`, typed `Enumerate*Dependencies()` interfaces. **`Project`:** `ProjectConfig` (`SchemaVersion = 2`: `IncludedScenes`, `DynamicAssetRoots`, `DefaultCookProfile`, `CookProfiles`). **`Renderer`:** `ImageTextureCache::GetNative` (`RHIDevice::UploadData` block `rowPitch`/`slicePitch`), `ImageTextureCache::GetGL` (`glCompressedTexImage2D` + `AxleBCnDecode` private fallback when GL compat enabled), `CookManifest` lookup, `Checkerboard.frag` / `VFXParticleUber.hlsl` `RG -> XYZ` normal unpack & external driver PSO cache. **`Animation`, `VFX`, `UI2D`:** Domain typed dependency providers & shader prewarm keys | `ImGui`, `Editor`, `Cooker` orchestration, `AxleBCnEncode`, `PackageWriter` direct calls from `Scene`/`UI` |
| `Level 3` · `Engine/Scene` & `SceneData` | Unified **`SceneComponentCodec`** (field-addressable `(ComponentName, PropertyPath)` property-tree codec shared by `SceneSerializer`, `PrefabSerializer`, `PrefabComposer`, and `SceneTransactionHistory`); `PrefabComposer` (3-ID model, nested variant inheritance, `.axlescene` Prefab Instance Root + delta `InstanceOverrides[]`, cycle guard `<= 16`, `UnresolvedOverrides`, `Revert`/`Apply`/`Unpack`); `ScriptableEntity::InstantiatePrefab` `.axleasset` cutover; zero-disk `SceneTransactionHistory` (`EditorPhysics()` Jolt sync); `EntityStateComponent::EditorOnly` pre-traversal filtering; `MaterialTextureCache` `CookManifest` / `.axletex` transparency | `AssemblyNode` flag structs, duplicate YAML component loops, `<imgui.h>`, `PackageWriter`, `Cooker` |
| `Level 5` · `Engine/Cooker` & `Tools/AxleCooker` | **Allowed Links (`Cooker`):** `Axle::Core`, `Axle::Platform`, `Axle::RHI` (CPU `RHIShaderCompiler` only), `Axle::Asset`, `Axle::Project`, `Axle::SceneData`, `Axle::Animation`, `Axle::VFX`, `Axle::UI2D`, `Axle::Plugin`, `Axle::PluginRuntime`, `Axle::PluginServices`, `Axle::Scene`. Owns `CookGraphBuilder`, `AssetLinter` (`JSON v1` diagnostics + deterministic exit codes), `DerivedCacheStore`, `TextureCooker` (`AxleBCnEncode` `PRIVATE`), `ShaderPrewarmer`, `ProjectCooker`, `ExportReceipt.json`, `CookManifest`, and `AxleCooker.exe` headless CLI | **`Axle::UI`, `Editor`, `Runtime`, `Scripts`, `<imgui.h>`, `<ImGuizmo.h>`, `RHIDevice::Init`, OS windows** |
| `Level 5` · `Engine/UI`, `Editor`, `Runtime` | **`UI` & `Editor`:** `Editor -> Axle::Cooker`; `PrefabStudioPanel` (replacing `AssemblyEditorPanel`), `EntityInspector` variant override/revert/unresolved UI, `SceneHierarchyPanel` Prefab actions, `EditorLayer` Undo/Redo (`Ctrl+Z`/`Ctrl+Y`) + cancellable `ProjectCooker` export worker + shared preflight diagnostics; `RuntimeBuild.cpp` `ProjectSerializer` v2 serialization preserving `OPT-09` snapshots. **`Runtime`:** `FileSystem::SetStrictPackageMode(true)` in packaged startup, `--check-content`, DXC-free `.axleshader` hit path, `OpenGL` `AxleBCnDecode` fallback | Entity `.axle` `Assembly` dialogs, hardcoded `SchemaVersion: 1` project YAML in `RuntimeBuild.cpp`, `AxleBCnEncode`, loose disk fallbacks in strict packaged mode, `<imgui.h>` in `Runtime`/`Scripts` |

---

## 3. Core Architecture Diagrams

### 3.1. End-to-End Authoring, Dependency Graph, Derived Cache & Atomic Packaging Pipeline

```mermaid
flowchart LR
    Edit["SceneTransactionHistory & Prefab Variants (.axleasset via SceneComponentCodec)"] --> Snap["CookSnapshot & ProjectConfig v2"]
    Snap --> Graph["CookGraphBuilder (Typed Domain Edges & EditorOnly Pruning)"]
    Graph --> Lint["AssetLinter (Headless JSON v1 & Shared Editor Preflight)"]
    Graph --> Cache["DerivedCacheStore (SHA-256 Key -> AXDC Blobs)"]
    Cache --> Bin[".axlebin v2 (BASE LOD0 / M23 Ready)"]
    Cache --> Tex[".axletex (Linear/Normal Mips + BC1..BC5/BC7 & RGBA16F)"]
    Cache --> Shd[".axleshader (DXIL / SPIR-V + Reflection via Content Hash)"]
    Graph --> Stage["Staging Dir (AXPK v2 LZ4_HC + CookManifest + ExportReceipt.json)"]
    Bin --> Stage
    Tex --> Stage
    Shd --> Stage
    Stage --> Verify["Staged Package::VerifyIntegrity & AxleRuntime --check-content"]
    Verify --> Swap["Atomic Directory Swap (Prior Good Kept on Failure)"]
    Swap --> Pak["Strict Package-Only AxleRuntime (D3D12 / Vulkan / OpenGL)"]
```

### 3.2. Nested Prefab Variant 3-ID Identity & Delta Composition Model

```mermaid
flowchart TD
    Base["Base Prefab (.axleasset, SourceUUID_A)"] --> Variant["Variant Prefab (.axleasset, SourceUUID_B: basePrefabUUID + PropertyOverrides + Added/Removed Nodes)"]
    Variant --> Comp["PrefabComposer (Cycle Guard <= 16 + Root-to-Leaf Apply via SceneComponentCodec)"]
    Scene["Scene (.axlescene): PrefabInstance Root + NodeEntityUUIDMap + InstanceOverrides"] --> Comp
    Comp --> InstID["Node Address: CombinePrefabNodeUUID(MountUUID, NodeUUID) -> InstanceNodeUUID"]
    Comp --> EntID["Unique Scene Entity ID: IDComponent::ID (Remapped per Instance)"]
    InstID --> Valid["Live ECS Hierarchy & Component State"]
    EntID --> Valid
    Comp --> Unres["UnresolvedOverrides Bucket (Preserved Non-Destructively for Inspector Repair)"]
    Valid --> Undo["SceneTransactionHistory (Zero-Disk Property-Tree Diff & Jolt EditorPhysics Sync)"]
```

---

## 4. Detailed Subsystem Contracts

### 4.1. Unified `SceneComponentCodec`, Canonical Prefabs & Nested Variants (`AssetKind::Prefab`)

- **Unified `SceneComponentCodec` (`Engine/Scene` / `Engine/SceneData`):**
  - Extends `ComponentCodec`'s clone-only `IComponentCodec` boundary with a canonical property-tree codec (`WriteComponentTree` / `ReadComponentTree` / `DiffComponentTree` / `ApplyComponentPatch`) mapping every registered engine component (and Plugin `ExtensionDocument` section) to deterministic typed fields addressed by **`(ComponentName, PropertyPath)`**.
  - Eliminates the ~1,700-line duplicate manual YAML loops in `SceneSerializer.cpp` and `AssemblySerializer.cpp`; `.axlescene`, `AssetKind::Prefab`, `PrefabComposer`, `SceneTransactionHistory`, and `CookGraphBuilder` all read/write/diff through this one shared path.
- **Canonical File Format (`.axleasset`, `AssetKind::Prefab`):**
  - Permanently removes entity-prefab `.axle` (`AssetType::Assembly` and `AssemblyNode`). Root block `Prefab { schemaVersion: 1 ... }` carries an AF-01 `# AxleFileIdentity: 1 <UUID>` header. Static geometry `.axle`/`.axlemesh` files remain dedicated mesh inputs (`AssetKind::Mesh`).
  - `AssetManager` (`Sync`, `RelocateAsset`, `RelinkPathReferences`) updates `basePrefabRef`, `PrefabInstanceComponent::SourceAssetPath`, `AssetKind::Prefab` component asset refs, and `ProjectConfig` v2 scene/root paths on move/rename while preserving embedded UUIDs.
- **3-ID Prefab Identity & Scene Delta Persistence:**
  1. **`IDComponent::ID`:** Unique Scene Entity UUID allocated per spawned instance (`NodeEntityUUIDMap[InstanceNodeUUID] -> SceneEntityUUID`) so multiple instances of the same Prefab Variant coexist in one Scene without UUID collisions while keeping external `EntityRef` links stable across saves.
  2. **`PrefabInstanceComponent::SourceUUID`:** AF-01 embedded UUID of the `.axleasset` Prefab or Variant asset.
  3. **`PrefabInstanceComponent::InstanceNodeUUID`:** Deterministic node key inside the Prefab template; nested child prefabs resolve deterministically via **`CombinePrefabNodeUUID(MountNodeUUID, ChildNodeUUID)`** (64-bit SplitMix64/FNV-1a domain mix guaranteed non-zero).
  - **Scene Delta Serialization:** `.axlescene` stores each placed prefab instance as a Prefab Instance Root (`SourceUUID`, `SourceAssetPath`, `RootEntityUUID`, `RootTransform`, `NodeEntityUUIDMap[]`, `InstanceOverrides[]`, `AddedChildNodes[]`, `RemovedNodeUUIDs[]`) and composes live via `PrefabComposer` on load—ensuring edits to a Base Prefab propagate automatically into Variants and every referencing Scene without stale baked copies.
- **Variants, Cycle Safety, `ScriptableEntity` & Repair (`PrefabComposer`):**
  - A **Prefab Variant** stores `basePrefabUUID`, `basePrefabRef`, `AddedChildNodes[]`, `RemovedNodeUUIDs[]`, `AddedComponents[]`, `RemovedComponents[]`, and `PropertyOverrides[]` keyed by `(TargetNodeUUID, ComponentName, PropertyPath)` without mutating its base asset.
  - Resolves inheritance chains root-to-leaf up to **`MaxPrefabInheritanceDepth = 16`**; inheritance cycles or missing base prefabs emit typed errors and fail instantiation/linting cleanly.
  - Deleted/renamed base nodes or components move stale overrides into **`UnresolvedOverrides`** in `EntityInspector` for manual repair/revert rather than silent loss.
  - Supports `RevertProperty`, `RevertComponent`, `RevertAllOverrides`, `ApplyOverridesToBase` (atomic `WriteIdentifiedTextFile` on immediate base), and `UnpackPrefab`; cuts over **`ScriptableEntity::InstantiatePrefab`** (`Engine/Scene/include/Axle/ScriptableEntity.hpp`) onto `.axleasset` Prefab Variants with internal `EntityRef` remapping and fresh `IDComponent::ID` generation.

### 4.2. Editor Scene Undo/Redo (`SceneTransactionHistory`)

- **Unified Transaction API (`Engine/Scene` + `EditorLayer`):** Provides `BeginTransaction(label)`, `CommitTransaction()`, `CancelTransaction()`, `Undo()`, `Redo()`, and `Clear()` bounded by **`MaxTransactions = 128`** or **`64 MiB`** retained diff memory, tracking `WorkingRevision` vs `SavedRevision` alongside `EditorLayer::m_SceneSavedData`.
- **Zero-Disk-Side-Effect Property-Tree Diffs:**
  - Captures affected entity UUIDs (`IDComponent::ID`), `HierarchyComponent` `(ParentUUID, SiblingIndex)`, `PrefabInstanceComponent` provenance, and `SceneComponentCodec` property trees strictly in memory—explicitly **never** invoking `SceneSerializer::Serialize()` / `SaveCanvasDocuments()` so recording an undo step never writes Canvas `.axleasset` files to disk.
  - Undo/Redo restores exact `IDComponent::ID` UUIDs and sibling order, runs `EntityStateComponent` propagation, and rebuilds affected `EditorPhysics()` Jolt bodies deterministically.
- **Coalescing & Play/Stop Isolation:** Continuous gizmo drags, Inspector slider scrubs, and `M17-12` Pilot Camera mouse flights merge inside one open transaction keyed by `(TargetUUID, ComponentName, PropertyPath)` so mouse release commits **one atomic undo step**. Entering Play/Pause freezes Scene Undo recording; `OnSceneStop()` restores the pre-Play Edit snapshot while keeping the Edit transaction stack intact.

### 4.3. `ProjectConfig` v2, Typed Dependency Graph & Headless Linter (`CookGraphBuilder` + `AssetLinter`)

- **`ProjectConfig` (`SchemaVersion = 2`):** Extends `Project.hpp` / `ProjectSerializer` with:
  - `StartScene` (implicit root `#0`), `IncludedScenes[]` (additional packable scenes), `DynamicAssetRoots[]` (explicit runtime-spawned asset paths/folders such as dynamic prefabs/VFX), `DefaultCookProfile` (`Development` | `Shipping`), and typed `CookProfiles` (`MaxTextureResolution`, `TextureCompressionPolicy`, `CompressionLevel`).
  - `Editor/src/RuntimeBuild.cpp` serializes `PackagedProject` through `ProjectSerializer` (`SchemaVersion = 2`), retiring its legacy hardcoded `SchemaVersion: 1` string builder so all v2 fields survive `OPT-09` export.
- **Pre-Traversal `EditorOnly` Stripping & Typed Edges:**
  - `CookGraphBuilder` constructs an immutable `CookSnapshot` and evaluates **`TypedAssetEdge`** records (`{ SourceUUID, SourcePath, SourceFieldOrNode, TargetUUID, TargetPath, TargetKind, Requirement }`, where `Requirement` is `RequiredRuntime | OptionalWithFallback | EditorOnly | DynamicRuntimeTarget`).
  - During `Scene` and `Prefab` traversal, any entity subtree with `EntityStateComponent::EditorOnly == true` is **pruned before following outgoing component references**. Shared assets also referenced by non-`EditorOnly` entities remain included (`RequiredRuntime`), while `EditorOnly`-exclusive references are recorded solely for exclusion and orphan reporting.
- **Authoritative Domain Providers:**
  1. `Scene` & `Prefab`: Scenes, Prefab Instance Roots + delta overrides, nested base Prefab chains, `ScriptStackComponent` class names validated against static shipping script registration, and `Plugin` `ExtensionDocument` attachments.
  2. `Material` & `MaterialGraph`: Textures (`UsageTag` = `Color_sRGB` | `NormalMap` | `Data_Linear` | `HDR`), `TextureDescriptor` `.axleasset`s, custom HLSL snippets, and `MaterialGraph` texture/sub-graph nodes. Emits `LINT_CONFLICTING_TEXTURE_USAGE` when one raw image path is bound under incompatible color spaces (`sRGB` vs `Linear`/`NormalMap`), guiding authors to separate `TextureDescriptor` `.axleasset` assets.
  3. `Canvas2D` (`M18`): `UIDocumentDef::EnumerateDependencies()` (`Image`, `Font`, `CanvasTemplate`, ignoring `rt://` `DynamicRuntimeTarget`).
  4. `Animation` (`M19`): `Skeleton`, `SkeletalMesh` + `.skelgeom` v3, `AnimatorController`, `AnimationClip`, slot materials; explicitly strips `AnimationRetargetProfile` and raw `.fbx`/`.gltf`/`.glb` and flags runtime references to them as errors.
  5. `VFX` (`M20`): `ParticleEmitter` v3 textures/materials/`MeshSurface` `.axlemesh`/child sub-emitter `ParticleEmitter` refs + shader prewarm keys.
  6. `Audio` & `Plugins`: Audio buffers and `OPT-09` `Plugins/<plugin-id>/...` overlays (rejecting path escapes and overlay key collisions).
- **Headless Linter (`AxleCooker lint`) & Shared Editor Preflight:**
  - CLI command: `AxleCooker lint --project <path> [--profile Development|Shipping] [--format text|json] [--warnings-as-errors]`.
  - Runs strictly on CPU with zero UI/GPU/window creation, emitting deterministic diagnostics sorted by `(Severity, SourcePath, FieldOrNode, Code)` containing root-to-error dependency provenance chains.
  - **Machine-Readable `JSON v1` & Fixed Exit Codes:** `0` = Pass (`0` errors, or warnings only without `--warnings-as-errors`), `1` = Lint failure (`MissingRequired`, `PrefabCycle`, `UnresolvedPrefabOverride`, `InvalidProfileTexture`, `ConflictingTextureUsage`, `ShaderCompileError`, `PathEscape`, `DuplicateNormalizedKey`, `MissingScriptSymbol`, `EditorOnlyLeak`), `2` = CLI/argument/project load error, `3` = Internal/I/O error. Editor Export runs the exact same `AssetLinter` preflight before touching staging.

### 4.4. `SectionedBinaryContainer` (`AXDC`) & Content-Addressed `DerivedCacheStore` (M23 Seam)

- **64-Bit `AXDC` Container Format (Exact Naturally Aligned Sizes):** Shared by `.axlebin` v2, `.axletex`, `.axleshader`, and future M23 geometry derivatives:
  - **`AXDCHeader` (`80 bytes`, `static_assert(sizeof(AXDCHeader) == 80)`):** `char Magic[4] = {'A','X','D','C'}` (4B), `uint32_t ContainerVersion = 1` (4B), `char DomainFourCC[4]` (`MESH` | `TEX2` | `SHDR`, 4B), `uint32_t Flags` (4B), `uint32_t SectionCount` (4B), `uint32_t Reserved0 = 0` (4B explicit 8-byte alignment pad), `uint64_t PayloadOffset64` (8B), `uint64_t TotalSize64` (8B), `uint8_t ProductKey[32]` (SHA-256, 32B), `uint32_t HeaderCRC32` (4B), `uint32_t Reserved1 = 0` (4B).
  - **`AXDCSectionEntry` (`40 bytes` each, contiguous after header, `static_assert(sizeof(AXDCSectionEntry) == 40)`):** `char SectionFourCC[4]` (4B), `uint32_t SectionSchemaVersion` (4B), `uint32_t SectionFlags` (`Mandatory = 1 << 0`, `OptionalFallback = 1 << 1`, 4B), `uint32_t Reserved = 0` (4B), `uint64_t Offset64` (8B), `uint64_t Size64` (8B), `uint32_t SectionCRC32` (4B), `uint32_t UncompressedSizeOrFlags` (4B).
- **Content-Addressed Cache Store (`<ProjectRoot>/Intermediate/DerivedCache/`):**
  - `DerivedProductKey` = `SHA-256(CanonicalAssetUUID | NormalizedPath | SourceContentHash | TransitiveDepsHash | CookProfileHash | ProducerSchemaAndToolVersion)`.
  - Worker writes complete temp `.tmp.<pid>.<tid>` payload, validates header/section CRCs and bounds, and atomically renames into `<KeyHex[0..1]>/<KeyHex>.axdc`. Missing or corrupt cache entries automatically rebuild from the source snapshot without failing the cook.
- **Explicit M23 Geometry Forward-Compatibility:**
  - M21 migrates static mesh `.axlebin` onto v2 `AXDC` containing mandatory section **`BASE`** (`LOD0` vertex/index buffers + bounds).
  - M23 (`M23-B1`, `M23-E1`, `M23-H1`) appends optional sections **`LODS`** (autoLOD chain), **`MSHL`** (flat meshlets), and **`CDAG`** (cluster hierarchy) under `OptionalFallback`. Any reader or runtime encountering incompatible `SectionSchemaVersion` or corrupt optional section CRC emits a diagnostic and falls back cleanly to mandatory **`BASE`** (`LOD0`).

### 4.5. Texture Cooking, `ImageTextureCache` BCn Upload & Normal Unpack (`.axletex`)

- **Pinned CPU Encoder/Decoder Split (`ThirdParty/bc7enc_rdo`, MIT):**
  - **`AxleBCnEncode`** (`rgbcx` encode + `bc7enc`): linked `PRIVATE` **only** by `Engine/Cooker` (excluded completely from shipping `AxleRuntime`).
  - **`AxleBCnDecode`** (`rgbcx` decode + `bc7decomp`): linked `PRIVATE` by `Engine/Renderer` only when `AXLE_ENABLE_GL_COMPATIBILITY=ON` (and test suites) for OpenGL software BCn fallback.
- **Mip Generation & Profile Selection (`DecodedImage` + `TextureCooker`):**
  - Extends `Engine/Core`'s existing `DecodedImage` (`DecodeImage`) to reuse its linear-light sRGB and alpha-weighted mip filters, adding `ImageDecodeOptions::RenormalizeNormals` (3D unit-vector renormalization per mip), `CookedPixelFormat` (`RGBA8_UNORM`, `RGBA8_SRGB`, `RGBA16_FLOAT`, `RGBA32_FLOAT`, `BC1_UNORM`, `BC1_SRGB`, `BC3_UNORM`, `BC3_SRGB`, `BC4_UNORM`, `BC5_UNORM`, `BC7_UNORM`, `BC7_SRGB`, plus reserved `BC6H_UFLOAT`), and block-pitch helpers (`ComputeRowPitchBytes`, `ComputeSliceSizeBytes`).
  - Enforces profile `MaxResolution` (downscale or reject), keeps `UI`/non-multiple-of-4 or `< 4x4` textures uncompressed `RGBA8`, encodes `Color` -> `BC1_SRGB`/`BC7_SRGB`, `Color+Alpha` -> `BC7_SRGB`/`BC3_SRGB`, `NormalMap` -> `BC5_UNORM`, `Data` -> `BC7_UNORM`/`BC4_UNORM`, and validates `CubemapHDR` / HDR maps as **`RGBA16_FLOAT`** mip chains (zero extra BC6H vendor dependency).
- **`.axletex`, `CookManifest`, `ImageTextureCache` & Normal Shader Contract:**
  - `.axletex` (`AXDC` `TEX2`) holds `META` + `MIPS` (block-aligned mip payloads).
  - **`CookManifest`** in `Data.axlepak` maps `(NormalizedAuthoredRef, UsageTag)` -> `derived/tex/<hash16>.axletex` so raw images vs `TextureDescriptor` `.axleasset`s with different `sRGB`/`Linear`/`MaxResolution` settings never collide on one `.axletex` filename.
  - **`ImageTextureCache::GetNative`** (`Engine/Renderer/src/ImageTextureCache.cpp`) lifts the `width * height * bpp` assertion using `ComputeRowPitchBytes` / `ComputeSliceSizeBytes` for `RHIDevice::UploadData` (`nri::TextureUploadDesc` + D3D12 256B alignment / Vulkan texel pitch), and **`ImageTextureCache::GetGL`** uploads via `glCompressedTexImage2D` (`BPTC`/`S3TC`/`RGTC`) with `AxleBCnDecode` software decode fallback when unsupported. `RHIStreamer::StreamTextureData` receives matching block-pitch helpers.
  - **Normal Unpack Parity:** `ForwardPBR.hlsl` and `SurfaceNormal.hlsl` already reconstruct Z from `.rg` (`DecodeMaterialNormal(rg)`); update **`BuiltinMaterialLowerings.cpp::UnpackNormal`**, **`Checkerboard.frag`**, and **`VFXParticleUber.hlsl`** to apply the same unconditional tangent-space `RG -> XYZ` reconstruction (`z = sqrt(saturate(1.0 - dot(xy, xy)))`).

### 4.6. Offline Shader + Reflection Prewarm (`.axleshader`)

- **Unified Prewarm Closure (`--backends=dx12,vulkan`):** `ShaderPrewarmer` enumerates and compiles reachable `DXIL` (D3D12) and `SPIR-V` (Vulkan 1.3) permutations across:
  1. Engine fixed passes (`ForwardScene`, `ForwardPBR`, `Skybox`, `Velocity`, `Shadow`, `GeometrySurface`, `Canvas2D`, `VFXParticleUber`, `VFXSimulationCS`, `TAA`, `HiZ`, `Bloom`, `ToneMapping`, `SkeletalMesh`). (Deferred M16 RT permutations stay gated until M16 RT activates.)
  2. Reachable M16 `MaterialGraph` lowered HLSL variants (all 10+ bytecode blobs & 5 merged reflections across static, skinned, and M20 `Particle*` stages).
  3. Reachable M20 `VFXGpuCustomGraphCS` compute shaders (`M20-C3.1` prewarm keys).
  - OpenGL GLSL shaders (`.vert`/`.frag`) remain packaged as text in `Data.axlepak` (no DXIL/SPIR-V prewarm for GL).
- **`.axleshader` (`AXDC` `SHDR`) & Content-Hash Prewarm Hook:**
  - Each `.axleshader` entry stores `META` (`ShaderContentKey`, backend, shader model, compiler identity, transitive `#include` hash), `BCOD` (`DXIL` or `SPIR-V`), and `REFL` (deterministic binary-serialized `RHIShaderReflection`).
  - `RHIShaderCompiler::Compile()` and `LoadOrCompileFromFile()` check the VFS `.axleshader` index by **`SHA-256(SourceOrPreprocessedKey | EntryPoint | Stage | Format | ShaderModel | SortedMacros | IncludesHash)`**—so both file shaders and in-memory generated HLSL (`MaterialGraphRuntime` & `VFXCompileQueue`) hit prewarmed `BCOD` + `REFL` directly in **Shipping** mode with **zero `dxcompiler.dll` or `dxil.dll` load** on 100% cache hit. `Development` mode permits logged VFS DXC fallback on miss.
  - Driver/hardware PSO caches (`ID3D12PipelineLibrary` / `VkPipelineCache`) stay strictly outside `Data.axlepak` under `<LocalAppData>/AxleEngine/PSOCache/`.

### 4.7. `AXPK` v2 Archive, Strict Package-Only VFS & Atomic Generation Publication

- **64-Bit Lock-Free `AXPK` v2 Binary Format (`Engine/Core/include/Axle/Package.hpp`):**
  - `PackageHeader` v2 (`Magic = "AXPK"`, `Version = 2`, `Flags`, `EntryCount`, `TableOfContentsOffset64`, `TableOfContentsSize64`, `DataOffset64`, `TotalDataSize64`, `TOCCRC32`) + `PackageEntry` v2 (`AssetUUID`, `Type`, `VirtualPath`, `Offset64`, `Size64`, `CompressedSize64`, `CompressionCodec`, `UncompressedCRC32`).
  - **Concurrency & Bounds Safety:** Replaces `fseek(long)`/`ftell()` and single shared `FILE*` with stateless **64-bit OS `pread`** (`OVERLAPPED` `ReadFile` on Windows, `pread64` on POSIX) so `enkiTS` workers decompress concurrent entries lock-free across `> 4 GiB` archives.
  - **Bounded Compression & Hard Integrity:** Uses pinned `ThirdParty/lz4` (`BSD-2-Clause`, `PRIVATE` to `Core`, `LZ4_HC`) when saving `>= 2%`, enforcing `CompressedSize <= MaxCompressedEntryBytes` and `UncompressedSize <= MaxEntryUncompressedBytes`. Any TOC truncation, bounds overflow, duplicate normalized key, LZ4 decode error, or CRC32 mismatch **fails hard**.
  - **Bit-Exact Determinism:** `PackageWriter::Finish()` sorts `m_PendingEntries` lexicographically by canonical normalized `VirtualPath` and omits timestamps so identical inputs produce bit-identical `Data.axlepak` SHA-256 digests.
- **Strict Package-Only VFS (`FileSystem::SetStrictPackageMode`):**
  - Packaged `AxleRuntime` sets `FileSystem::SetStrictPackageMode(true)` immediately after mounting `Data.axlepak`, blocking **all** loose disk fallback reads against `assets/`, `Engine/Resources/`, or `cwd` across `ReadTextFile`, `ReadBinaryFile`, `Exists`, and `ResolveAssetPath` (external `<LocalAppData>` PSO cache paths bypass asset lookup explicitly).
- **Cancellable Staging, Receipt & Atomic Publication:**
  - `EditorLayer` runs `ProjectCooker` on a background worker with bounded cancellation checkpoints.
  - Cooking writes into `<OutputDir>.staging/`, validates `Package::VerifyIntegrity()`, runs `AxleRuntime --check-content` against the staged directory, emits **`ExportReceipt.json`** (toolchain, project/snapshot hash, profile, entry count, SHA-256 digests, cache hit/miss stats), and swaps `<OutputDir>.staging/` -> `<OutputDir>` atomically (keeping the prior good export untouched on failure or cancel).

---

## 5. Critical Architectural Invariants

1. **Zero-ImGui, Zero-GPU & No Encoder Bloat in Runtime:** `Engine/Cooker`, `Tools/AxleCooker`, and `ThirdParty/bc7enc_rdo` (`AxleBCnEncode`) are excluded from `AxleRuntime` shipping builds (`AXLE_BUILD_EDITOR=OFF AXLE_BUILD_TESTS=OFF`); `Cooker` never links `UI`/`Editor`/`Runtime`/`Scripts` or calls `RHIDevice::Init`.
2. **Single Component Serialization Authority (`SceneComponentCodec`):** `.axlescene`, `AssetKind::Prefab`, `PrefabComposer`, and `SceneTransactionHistory` share one field-addressable property-tree codec; entity `.axle` `AssemblyNode` is permanently purged.
3. **3-ID Prefab Safety & Zero-Disk Undo:** `IDComponent::ID` (unique per Scene entity), `SourceUUID` (Prefab asset), and `CombinePrefabNodeUUID` (nested node key) stay cleanly separated; `SceneTransactionHistory` never invokes disk Canvas writes during undo capture.
4. **`EditorOnly` Subtree Pruning Before Closure:** `EntityStateComponent::EditorOnly == true` entities and exclusive references never enter `Data.axlepak`, while shared runtime assets remain intact.
5. **64-Bit Lock-Free VFS & Hard Integrity Failure:** `Package` handles `> 4 GiB` archives via stateless 64-bit OS `pread`; corrupt headers, bounds overflows, LZ4 decode errors, or CRC mismatches fail hard.
6. **Strict Package-Only Runtime Isolation:** When `FileSystem::SetStrictPackageMode(true)` is active in packaged `AxleRuntime`, zero loose disk `assets/` or `Engine/Resources/` fallbacks can mask missing pak entries.
7. **DXC-Free Shipping Cache-Hit Path:** Shipping `Data.axlepak` launches hit `.axleshader` (`BCOD` + `REFL`) via content hash across file and in-memory generated HLSL with zero runtime `dxcompiler.dll` / `dxil.dll` load; driver PSO caches stay external.
8. **Collision-Free `CookManifest` & Bit-Identical Pak Determinism:** `(AuthoredRef, UsageTag)` keys prevent `sRGB`/`Linear` texture collisions while lexicographic TOCs yield byte-identical `Data.axlepak` SHA-256 outputs.
9. **Atomic Generation Swap & Rollback Preservation:** Linter rejection, staging failure, `--check-content` failure, or cancellation leaves any prior valid export directory untouched.
10. **M23 Forward-Compatible Derived Sections:** `.axlebin` v2 `AXDC` (`80B`/`40B`) mandatory `BASE` (`LOD0`) coexists cleanly with future M23 optional `LODS`/`MSHL`/`CDAG` sections and automatic `LOD0` fallback.

---

## 6. Cross-Milestone Integration Contracts

- **Upstream Inputs:**
  - **[M16 Material Graph Studio (`MAT-E`)](../MILESTONE_16_RAY_TRACING/PLAN.md#material-graph-studio):** Supplies `MaterialGraph` HLSL multi-stage generation (`MaterialGraphRuntime`) + dependency edges for prewarm (`M21-B3.2`). Hardware Ray Tracing (`RT-01`..`RT-09`) stays deferred per [`ROADMAP.md`](../../../ROADMAP.md); RT shader prewarm permutations remain gated until M16 RT activates.
  - **[M17 Core Systems](../MILESTONE_17_CORE_SYSTEMS/ARCHITECTURE.md):** Supplies `PrefabInstanceComponent`, `EntityStateComponent::EditorOnly`, `ScriptStackComponent`, `Pilot` Camera (`M17-12` undo integration), and `InputActionMap` persistence.
  - **[M18 Canvas2D](../MILESTONE_18_CANVAS2D/ARCHITECTURE.md), [M19 Animation](../MILESTONE_19_ANIMATION/ARCHITECTURE.md), [M20 VFX](../MILESTONE_20_VFX/ARCHITECTURE.md):** Supply `UIDocumentDef::EnumerateDependencies()`, `Animation*` dependency edges (`.skelgeom` v3, excluding `AnimationRetargetProfile`/raw DCC), and `ParticleEmitter` v3 dependencies + `VFXGpuCustomGraphCS` prewarm keys + VFS `IDxcIncludeHandler`.
  - **[OPT-09 Export Baseline](../../reviews/OPT_09_IMPLEMENTATION.md):** `RuntimeBuild` static module composition (upgraded to emit `ProjectSerializer` v2), toolchain cache locking, `--check-content`, and `Plugins/<id>/...` overlays remain authoritative and integrate directly with `ProjectCooker` + `ExportReceipt.json`.
- **Downstream Handoffs:**
  - **[M22 Simulation Scale](../MILESTONE_22_SIMULATION_SCALE/PLAN.md):** Reuses `AssetKind::Prefab` and M21's integrated packaged scene baseline for scale stress testing.
  - **[M23 Scalable Geometry](../MILESTONE_23_GEOMETRY_VISIBILITY/ARCHITECTURE.md):** Directly consumes M21's `SectionedBinaryContainer` (`AXDC`), `DerivedCacheStore`, `.axlebin` v2 `BASE` fallback contract, and canonical packaged gameplay fixture + deterministic replay trace (`LODS`/`MSHL`/`CDAG` sections).
  - **[M25 Performance & Rollout](../MILESTONE_25_PERFORMANCE_ROLLOUT/PLAN.md):** Benchmarks BCn VRAM/bandwidth savings (plus optional `BC6H_UFLOAT` HDR evaluation), `LZ4_HC` archive load/size budgets, DXC-free shader prewarm cold-start timings, and final shipping defaults atop M21 artifacts.
