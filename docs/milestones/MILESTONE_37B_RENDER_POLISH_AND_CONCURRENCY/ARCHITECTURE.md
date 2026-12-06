# Milestone 37B — Post-M37 Render Polish, Shading-Tile Binning, Live `RenderWorker` & Core Hygiene Architecture

**Status:** Proposed (`Phase 66B.0`–`66B.2` — `3` Release Waves / `6` Batches `M37B-A0`..`M37B-C2` / `12` Atomic Checkpoints `M37B-A0.1`..`M37B-C2.2`, covering `9` Canonical Requirements `C37B-01`..`C37B-09`).  
**Baseline:** Post-[M36B](../MILESTONE_36B_RENDER_OPTIMIZATION_AND_REVERSED_Z/ARCHITECTURE.md) (VSM/Vulkan optimization, Main-View Reversed-Z, `RenderFrameBlackboard`, zero-alloc RDG) and [M37](../MILESTONE_37_LIGHTING_AND_ATMOSPHERE_2_0/ARCHITECTURE.md) (Physical Sky, Volumetric Clouds, 3-Cascade DDGI, Area Light VSM, Stochastic SSR, IES/Cookies/Channels, Cinema Color & Lens Effects).  
**Scheduling & Handoffs:** Executes sequentially after **M37** (`M30 -> M36 -> M36B -> M37 -> M37B`). Splitting [`VisDeferredLighting.hlsl`](../../../Engine/Resources/Shaders/VisDeferredLighting.hlsl) only after M37 locks all lighting inputs avoids maintaining dual permutations mid-M37; activating live `RenderWorker`, splitting the remaining 4 oversized core TUs, rewriting live architecture docs, and executing multi-vendor/visual qualification closes all remaining technical debt before M38/M39.  
**Execution Plan:** [`PLAN.md`](PLAN.md).

---

## 1. Clean-Slate Architecture & 4 Closure Pillars

1. **`VisDeferredLighting` Shading-Tile Binning (`C37B-01`..`C37B-02`):**
   - *Observed Root Cause:* [`VisDeferredLighting.hlsl`](../../../Engine/Resources/Shaders/VisDeferredLighting.hlsl) executes one monolithic compute kernel over the entire viewport (including empty sky tiles and simple Lambert/GGX tiles), carrying worst-case VGPR pressure from Clearcoat, Anisotropy, Charlie Sheen, LTC Area VSM, IES/Cookies, and 3-Cascade DDGI 2.0 (`4.26–5.93 ms` at 1080p–1440p pre-M37).
   - *Resolution:* Introduce an `8x8` tile classifier (`Engine/Resources/Shaders/VisDeferredTileClassify.hlsl`) inspecting Extended GBuffer `ShadingModelID` + receiver metadata and emitting 3 indirect dispatch queues: `Empty/Sky` (skipped), `SimpleStandardPBR` (`CSMainSimplePBR` low-VGPR fast path), and `FullExtendedUber` (`CSMainFullExtended`), surfacing `SimpleTiles` / `ExtendedTiles` / `SkippedTiles` telemetry in [`ProfilerPanel.cpp`](../../../Editor/UI/src/ProfilerPanel.cpp) and `ExportSummaryJson` `schemaVersion: 2`.

2. **Live `RenderWorker` Adoption in `KiteRuntime` & `KiteEditor` (`C37B-03`..`C37B-05`):**
   - *Observed Root Cause:* While [`RenderWorker.hpp`](../../../Engine/SceneRendering/include/Kite/RenderWorker.hpp) passed 500-frame synthetic stress tests in M29B, both `KiteRuntime` ([`RuntimeLayer.cpp`](../../../Runtime/src/RuntimeLayer.cpp), [`RuntimeRenderContext.cpp`](../../../Runtime/src/RuntimeRenderContext.cpp)) and `KiteEditor` still execute rendering synchronously on the Main Thread (`0` live references in `Runtime/` or `Editor/`).
   - *Resolution:* Wire `RenderWorker` as the default render loop in `KiteRuntime` (`QueueCapacity = 2`, 1-frame pipelined Main Thread Simulation/Extraction/`Canvas2D` vs `RenderWorker` SwapChain Acquire/Record/Submit/Present, retaining `--sync-render` CLI fallback) and in `KiteEditor` via deep-copied `ImDrawData` snapshot marshaling, async `RHIObjectPicker` readback, Preview/PiP isolation, and a live `UseAsyncRenderThread` toggle, hardened across resize, minimize/restore, M40 DPI rebuilds, and `DEVICE_LOST` `DeviceEpoch` recovery.

3. **Core `RHI` & `Renderer` TU Decomposition (`<= 1,000` Lines/TU, `C37B-06`):**
   - *Observed Root Cause:* While M29B brought all 112 `Engine/SceneRendering/src/*.cpp` TUs under `1,000` lines, 4 foundational TUs in `Engine/RHI` and `Engine/Renderer` still exceed `1,000` lines: [`RHIShader.cpp`](../../../Engine/RHI/src/RHIShader.cpp) (`2,410` lines), [`RenderContracts.cpp`](../../../Engine/Renderer/src/RenderContracts.cpp) (`2,068` lines), [`RenderGraph.cpp`](../../../Engine/Renderer/src/RenderGraph.cpp) (`1,536` lines), and [`RHIResource.cpp`](../../../Engine/RHI/src/RHIResource.cpp) (`1,307` lines).
   - *Resolution:* Mechanically decompose all 4 TUs into single-responsibility files `<= 1,000` lines (`0` behavioral changes), achieving `0` oversized `.cpp` files across `Engine/RHI`, `Engine/Renderer`, and `Engine/SceneRendering`.

4. **Architecture Docs Sync & Multi-Vendor / Visual Verification (`C37B-07`..`C37B-09`):**
   - *Observed Root Cause:* [`RENDERING_SYSTEM.md`](../../architecture/RENDERING_SYSTEM.md) and [`MATERIAL_SYSTEM.md`](../../architecture/MATERIAL_SYSTEM.md) lag behind live code (still marking M28 Active and M29/M29B Planned), all GPU scorecards only ran on a single NVIDIA RTX 3070, and live `KiteEditor` eye-checks were frequently `NOT RUN`.
   - *Resolution:* Rewrite both architecture docs to reflect the exact post-M37B stack (`M28`–`M37B`), execute a formal multi-vendor GPU smoke/parity matrix (AMD RDNA Wave64 / Intel Arc + `R64_UINT` buffer fallback) and a structured live `KiteEditor` visual checklist, logging an explicit `NOT RUN` ledger for any unavailable second-vendor hardware per [`GEMINI.md`](../../../GEMINI.md).

---

## 2. Layered Module Ownership (`scripts/architecture_rules.json`)

| Layer | Module(s) | Owns in M37B | Must Exclude |
|---|---|---|---|
| **Level 0** | `Core` (`OBJECT`) | `ExportSummaryJson` `schemaVersion: 2` deferred tile counter fields. | `RHI`, `Renderer`, `Scene`, `SceneRendering`, `Editor` |
| **Level 1** | `RHI` (`OBJECT`) | Mechanical split of `RHIShader.cpp` (`4` TUs) & `RHIResource.cpp` (`2` TUs), cross-thread SwapChain/epoch hardening. | `Scene`, `Asset`, `SceneRendering`, `Editor` |
| **Level 2** | `Renderer` (`OBJECT`) | Mechanical split of `RenderContracts.cpp` (`3` TUs) & `RenderGraph.cpp` (`3` TUs); `RenderPassDiagnostic` deferred tile counters. | `Scene`, `SceneRendering`, `<imgui.h>`, `Editor`, `Jolt/` |
| **Level 3** | `Scene` (`OBJECT`) | Unchanged (`0` RHI/SceneRendering leakage). | `SceneRendering`, GPU/RHI headers |
| **Level 4** | `SceneRendering`, `Resources/Shaders` | `VisDeferredTileClassify.hlsl` + `CSMainSimplePBR` / `CSMainFullExtended` indirect dispatch wiring in `VisibilityBufferPass` & `VisibilityBufferScenePass`. | `<imgui.h>`, `Editor` headers |
| **Level 5** | `Runtime`, `Editor`, `Editor/UI`, `Cooker`, `Tests`, `docs` | Live `RenderWorker` loop in `Runtime/` and `Editor/` (`ImDrawData` snapshot), `ProfilerPanel` tile counters, `ShaderPrewarmer` sync, `RENDERING_SYSTEM.md` & `MATERIAL_SYSTEM.md` rewrite, `KiteM37B*` suites. | Bypassing `RenderService` |

---

## 3. Architecture & Pipelined Execution Flow

```mermaid
flowchart LR
    subgraph MainThread ["Main Thread (Frame N)"]
        Sim["ECS + Physics + Anim + SceneExtraction + Canvas2D / ImDrawData Snapshot"]
    end

    subgraph WorkerThread ["Live RenderWorker Thread (Frame N-1)"]
        RDG["Unified RDG + RenderFrameBlackboard"] --> TileBin["VisDeferredTileClassify (8x8)"]
        TileBin -->|"SimpleTiles"| Simple["CSMainSimplePBR (Low-VGPR Indirect)"]
        TileBin -->|"ExtendedTiles"| Ext["CSMainFullExtended (Clearcoat/Area/DDGI2 Indirect)"]
        TileBin -->|"Empty/Sky"| Skip["Skipped (0 Shader Cost)"]
        Simple --> Post["M37 Post + Present"]
        Ext --> Post
    end

    Sim -->|"std::move RenderWorld + ImDrawData Snapshot (QueueCapacity = 2)"| WorkerThread
```

---

## 4. Detailed Subsystem Contracts (`4.1`–`4.3`)

### 4.1 `VisDeferredLighting` Shading-Tile Binning (`C37B-01`..`C37B-02`)
- **Classifier Contract:** `VisDeferredTileClassify.hlsl` evaluates `8x8` pixel tiles using wave ballots (`WaveActiveBitOr` with groupshared reduction fallback) across `g_GBuffer2.w` (`shadingModelID`), `g_SceneDepth` sky checks (`KiteIsSkyDepth`), and active frame lighting flags, appending tile coordinates `(tileX | (tileY << 16))` into `SimpleTileQueue` or `ExtendedTileQueue` and writing `IndirectDispatchArgs` (`[groupsX, 1, 1]`).
- **Parity Invariant:** Both `CSMainSimplePBR` and `CSMainFullExtended` include [`SurfaceLightingCommon.hlsli`](../../../Engine/Resources/Shaders/SurfaceLightingCommon.hlsli) and must produce `PSNR >= 40 dB` (target bit-exact) parity against the monolithic kernel across D3D12 & Vulkan 1.3.

### 4.2 Live `RenderWorker` in `KiteRuntime` & `KiteEditor` (`C37B-03`..`C37B-05`)
- **Runtime Loop:** `RuntimeLayer` extracts `RenderWorld` + `CanvasRenderPacket` batches on the Main Thread and calls `RenderWorker::Submit(...)`, pipelining 1 frame (`QueueCapacity = 2`). Passing `--sync-render` routes cleanly to `RenderWorker::RenderSynchronously(...)` for deterministic single-thread capture/debug.
- **Editor Loop:** `EditorLayer` freezes an owned `ImDrawData` snapshot (copied vertex/index draw lists + `ImGui::GetPlatformIO()` viewport/texture IDs guarded by `RHIResourceLease`) at the end of `OnImGuiRender()` and dispatches it inside `RenderWorkerFrame` when `UseAsyncRenderThread` is enabled. SwapChain resize, minimize, M40 DPI rebuild, and `DEVICE_LOST` synchronize cleanly via a bounded drain barrier (`DrainAndWait()`).

### 4.3 Mechanical TU Split & Architecture Docs Sync (`C37B-06`..`C37B-09`)
- Each of the 4 `> 1,000`-line TUs (`RHIShader.cpp`, `RenderContracts.cpp`, `RenderGraph.cpp`, `RHIResource.cpp`) is split strictly without changing public headers or runtime semantics (`<= 1,000` lines/TU verified automatically).
- [`RENDERING_SYSTEM.md`](../../architecture/RENDERING_SYSTEM.md) and [`MATERIAL_SYSTEM.md`](../../architecture/MATERIAL_SYSTEM.md) are updated to document M28–M37B truthfully, removing outdated M28/M29/M29B "Active/Planned" placeholders.

---

## 5. Error Handling & Fallback Matrix

| Failure / Edge Case | Required Behavior |
|---|---|
| `--sync-render` flag passed or `UseAsyncRenderThread == false` | `KiteRuntime` and `KiteEditor` execute synchronously via `RenderSynchronously` with identical visual output (`PSNR = 120 dB`) and `0` background worker threads spawned. |
| Window resize, minimize (`0x0`), DPI change, or `DEVICE_LOST` while `RenderWorker` has frames in flight | Main Thread issues `DrainAndWait()` prior to SwapChain recreate or `DeviceEpoch` recovery, discarding stale queued frames cleanly without dangling `RHIResourceLease` handles. |
| Tile queue capacity exceeded at extreme resolution (`> 4K`) | `VisDeferredTileClassify` clamps queue writes and falls back cleanly to monolithic `CSMain` dispatch for overflow or fallback capability routes (`0` black/missing tiles). |
| Second-vendor GPU (AMD / Intel) unavailable in local environment | Execute all D3D12/Vulkan tests plus forced `R64_UINT` buffer fallback and Wave-off paths locally, and record an explicit `NOT RUN` ledger for physical AMD/Intel hardware in `M37B_CLOSURE_REPORT.md` per [`GEMINI.md`](../../../GEMINI.md). |
