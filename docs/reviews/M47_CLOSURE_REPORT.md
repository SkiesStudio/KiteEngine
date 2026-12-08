# Milestone 47 — Hardware Ray Tracing 2.0 Closure Report

- **Milestone:** `MILESTONE_47_HARDWARE_RAY_TRACING` (`Phase 76.0`–`76.3`)
- **Status:** **Completed & Verified** (`4` Release Waves / `8` Batches `M47-A0`..`M47-D2` / `16` Atomic Checkpoints `M47-A0.1`..`M47-D2.2` + `fix(m47)` `e6d48109`; windowed D3D12 swapchain export & manual desktop UI `NOT RUN / BLOCKED` under headless DXGI output state — see §5)
- **Commit Span on `main`:** `6e9fa4b7` (`M47` docs) .. `e6d48109` (`fix(m47)`) + `M47-D2.2` closure commit
- **Companion Docs:** [M47 PLAN](../milestones/MILESTONE_47_HARDWARE_RAY_TRACING/PLAN.md) · [M47 ARCHITECTURE](../milestones/MILESTONE_47_HARDWARE_RAY_TRACING/ARCHITECTURE.md) · [M47 Scorecard](M47_RAY_TRACING_SCORECARD.md)

---

## 1. Executive Summary Across Waves 0–3

Milestone 47 reopened deferred M16 hardware ray tracing (`RT-01`..`RT-09`) natively atop KiteEngine's modern renderer (`RenderGraph v2`, `space9` bindless materials, Reversed-Z, M38 skeletal arena, M44 `"RTPR"` proxies, and M46 Physical Sky Atmosphere) across four release waves under strict `<= 64`-DWORD D3D12 Root Signatures and `0` architecture violations:

1. **Wave 0 (`M47-A0`–`A1`, Phase `76.0`) — RHI `RayTracingInterface`, AS Lifetimes, Shader Compiler & Policy Activation:**
   Loaded optional `nri::RayTracingInterface` inside `RHIDevice`, published `SupportsRayQuery` / `SupportsRayTracingPipeline` / `SupportsOpacityMicromap` capability flags and AS/SBT alignments, updated `RHIShaderDxcCompile.cpp` for SPIR-V `SPV_KHR_ray_query` / `SPV_KHR_ray_tracing` + `lib_6_6`, implemented `RHIAccelerationStructure` (BLAS/TLAS build, refit, compaction, scratch allocation, and `RHICompletionToken`-guarded `RHIAccelerationStructureRetireQueue`) plus `RenderGraph` AS dependency barriers, unlocked `RayTracingIntegrationMode::ActiveM16RT` with `Tier < 2` fallback, and verified via `KiteM47RayTracingFoundationTests`.
2. **Wave 1 (`M47-B1`–`B2`, Phase `76.1`) — Scene BLAS/TLAS Builder, `"RTPR"` Proxy Bridge & `space9` Material Evaluation:**
   Built `RayTracingASManager` with persistent GPU static BLAS caching preferring M44 `"RTPR"` triangle proxies (with automatic base-mesh fallback and background compaction), per-frame M38 skeletal/morph dynamic BLAS refit (`ComputeDeformedArena`), camera-relative LWC (`ViewOriginD`) TLAS streaming with distance/budget culling and `g_RTInstanceMeta`/`space9` material tables, `RayTracingCommon.hlsli` inline cutout alpha testing + `DecalRayTracingHitPolicy` + M46 `SkyViewLUT`/`TransmittanceLUT` miss radiance, and verified via `KiteM47SceneTLASAndMaterialTests`.
3. **Wave 2 (`M47-C1`–`C2`, Phase `76.2`) — Core RT Lighting Effects (`RTShadows`, `RTReflections`, `RT-DDGI`) & SVGF Reconstruction:**
   Shipped shared `RTSVGFDenoiser` (`RTSVGFDenoise.hlsl` temporal reprojection + 3-pass Atrous variance-guided spatial filtering over Reversed-Z depth, normals, and motion vectors); implemented `RayTracedShadowPass` (`RayTracedShadows.hlsl` soft directional sun cones coupled to M46 `SolarAngularRadius` + bounded local point/spot rays w/ VSM fallback); implemented `RayTracedReflectionPass` (`SSRBackendMode::RTReflection` GGX reflections w/ M46 sky miss & roughness fade back to `Hi-Z SSR`); activated `DDGIBackendMode::RTDDGI` in `GIService` & `DDGIPass_RayTracing.cpp` (`DDGIRayTrace.hlsl` 3-cascade toroidal probes); and verified via `KiteM47RayTracedEffectsTests` (`PSNR = 74.785 dB`) and Wave 2 comparison captures.
4. **Wave 3 (`M47-D1`–`D2`, Phase `76.3`) — Editor Presets, Debug Views, Cooker/Linter, Scorecards & Closure:**
   Added `RayTracingQualityPreset` (`Off`/`Medium`/`High`/`Ultra`/`Custom`) and synced `Project.hpp` / `ProjectSerializer.cpp` / `RenderQualityPreset.cpp`; added per-entity `RTParticipation`, `CastRTShadows`, and `VisibleInRTReflections` with YAML codecs and hardware instance masks; built `RTDebugViewPass` (`RTDebugView.hlsl` SM `6_0`/`6_6` covering `ASBounds`, `RayHitDist`, `ShadowMask`, `Reflections`, `DDGI` — including `fix(m47)` `e6d48109` reading `base->HDR` before `PostProcessPass` when TAA is active), Viewport Render FX controls, and `ProfilerPanel` AS/VRAM metrics; extended `ShaderPrewarmer` (`AuditM47RTShaders` DXIL/SPIR-V SM `6_6` `<= 64` DWORDs) and `AssetLinter` rules **`R001`**–**`R002`** (`AssetLinter_RayTracing.cpp`, `452` lines); delivered `KiteM47RayTracingScorecardTests` (`1080p`/`1440p` D3D12/Vulkan + `1,000`-frame `deltaASBytes=0 B` soak); and captured verified live `KiteEditor` Showcase & RT Debug View screenshots.

---

## 2. Canonical Requirement Traceability (`C47-01`..`C47-12`)

| Req ID | Requirement Summary | Owning Checkpoints | Verification Suite | Status |
|---|---|---|---|---|
| `C47-01` | NRI `RayTracingInterface` loading, tier detection & DXC `SPV_KHR_ray_query` / `lib_6_6` dual-backend compile | `M47-A0.1`, `M47-A1.2` | `KiteM47RayTracingFoundationTests` | **Verified** |
| `C47-02` | `RHIAccelerationStructure` (BLAS/TLAS build, refit, compaction, `RHICompletionToken` retirement) & `RenderGraph` AS barriers | `M47-A0.2`, `M47-A1.2` | `KiteM47RayTracingFoundationTests` | **Verified** |
| `C47-03` | `RayTracingIntegrationMode::ActiveM16RT` arbitration, triangle `RayQuery` parity & clean non-RT fallback | `M47-A1.1`, `M47-A1.2` | `KiteM47RayTracingFoundationTests` | **Verified** |
| `C47-04` | Cached Static BLAS builder preferring M44 `"RTPR"` proxies (`StaticRTFallbackProxyData`) + `space9` `MaterialIndex` LUT | `M47-B1.1`, `M47-B2.2` | `KiteM47SceneTLASAndMaterialTests` | **Verified** |
| `C47-05` | LWC (`ViewOriginD`) TLAS streaming, M38 skeletal/morph refit, radius culling & capped VRAM/instance guardrails | `M47-B1.2`, `M47-B2.2` | `KiteM47SceneTLASAndMaterialTests` | **Verified** |
| `C47-06` | Inline `Cutout` opacity testing (`space9`), `DecalRayTracingHitPolicy`, hit material eval & M46 `SkyViewLUT` miss radiance | `M47-B2.1`, `M47-B2.2` | `KiteM47SceneTLASAndMaterialTests` | **Verified** |
| `C47-07` | `RayTracedShadowPass` (M46 `SolarAngularRadius` soft sun cone + local bounded shadows) & SVGF denoiser | `M47-C1.1`, `M47-C2.2` | `KiteM47RayTracedEffectsTests` | **Verified** |
| `C47-08` | `RayTracedReflectionPass` (`SSRBackendMode::RTReflection` GGX, M46 sky miss, SVGF denoise & `Hi-Z SSR` fallback) | `M47-C1.2`, `M47-C2.2` | `KiteM47RayTracedEffectsTests` | **Verified** |
| `C47-09` | `RT-DDGI` (`DDGIBackendMode::RTDDGI`) 3-cascade toroidal probe tracing w/ M46 sky miss & relocation/classification | `M47-C2.1`, `M47-C2.2` | `KiteM47RayTracedEffectsTests` | **Verified** |
| `C47-10` | Render Quality tiers, Render FX/Inspector RT controls, Viewport RT debug views & `ProfilerPanel` AS telemetry | `M47-D1.1`, `M47-D2.1` | `KiteM47RayTracingScorecardTests`, `KiteEditor` captures | **Verified** |
| `C47-11` | `ShaderPrewarmer` `RayQuery` dual-backend coverage (`<= 64` DWORDs) & `AssetLinter` `R001`–`R002` checks | `M47-D1.2`, `M47-D2.1` | `KiteCookerLintTests`, `KiteM47RayTracingScorecardTests` | **Verified** |
| `C47-12` | D3D12/Vulkan `1080p`/`1440p` RT Scorecard, `1,000`-frame zero-leak soak, `check_architecture.py`, export check & closure docs | `M47-D2.1`, `M47-D2.2` | `ArchitectureBoundaryChecks`, `KiteM47RayTracingScorecardTests`, `verify_runtime_export.py` *(partial)* | **Verified (see §5)** |

---

## 3. Atomic Checkpoint & Fix Commit Ledger

| Hash | Checkpoint / Fix | Commit Subject |
|---|---|---|
| `6e9fa4b7` | `M47` Docs | `docs(m47): add Milestone 47 Hardware Ray Tracing 2.0 plan and architecture` |
| `87f34d03` | `M47-A0.1` | `feat(rhi): query NRI RayTracingInterface and add DXC RayQuery SPIR-V/lib_6_6 compilation` |
| `c122daa8` | `M47-A0.2` | `feat(rhi,renderer): implement RHIAccelerationStructure lifetimes and RenderGraph AS barriers` |
| `37a21698` | `M47-A1.1` | `feat(m47-a1.1): activate hardware RT policy gate, capabilities, and diagnostics` |
| `1c6bee4c` | `M47-A1.2` | `test(m47-a1.2): add Ray Tracing foundation CPU/GPU verification suite` |
| `7f4af1d1` | `M47-B1.1` | `feat(m47-b1.1): add static BLAS cache, M44 RTPR proxy bridge, and space9 RT material LUT` |
| `6af14639` | `M47-B1.2` | `feat(m47-b1.2): add LWC TLAS builder, M38 skeletal refit, culling, and RenderFeature_RayTracing` |
| `df856911` | `M47-B2.1` | `feat(m47-b2.1): add RayTracingCommon.hlsli shared RayQuery material, cutout, and M46 sky miss library` |
| `86e3487f` | `M47-B2.2` | `feat(m47-b2.2): add KiteM47SceneTLASAndMaterialTests and fix RT AS barriers and graph culling` |
| `27787165` | `M47-C1.1` | `feat(m47-c1.1): add shared RTSVGFDenoiser and RayTracedShadowPass` |
| `54689b8f` | `M47-C1.2` | `feat(m47-c1.2): wire RayTracedReflectionPass for SSRBackendMode::RTReflection` |
| `59f3a2d8` | `M47-C2.1` | `feat(m47-c2.1): add hardware RayQuery RT-DDGI probe update path` |
| `16429903` | `M47-C2.2` | `feat(m47-c2.2): add M47 RT effects tests and Wave 2 captures` |
| `160b4705` | `M47-D1.1` | `feat(m47-d1.1): add RT presets, entity flags, debug views, and profiler telemetry` |
| `5421b3d3` | `M47-D1.2` | `feat(m47-d1.2): add RT SM6.6 ShaderPrewarmer and AssetLinter R001-R002` |
| `ea030a11` | `M47-D2.1` | `test(m47-d2.1): add M47 RT scorecard benchmark and 1000-frame zero-leak soak` |
| `e6d48109` | `fix(m47)` | `fix(m47): read resolved HDR target instead of TAAHistoryWrite in RTDebugViewPass` |
| *closure commit* | `M47-D2.2` | `docs(m47-d2.2): archive M47 scorecard, closure report, and mark M47 completed` |

---

## 4. Verification Ledger (Post-Final-Edit `e6d48109`)

- **Architecture Boundary Check:** `python scripts/check_architecture.py` -> `Files scanned: 1251; CMake files: 36; KITE_ARCH_CHECK PASS` (`0` violations).
- **Release & Debug CPU Tests (`-L cpu -j 8 -R "M47|M46|M30|KiteCookerLintTests|ArchitectureBoundaryChecks"`):** Release **`12/12` PASS** (`4.88 s`); Debug **`12/12` PASS** (`6.08 s`).
- **Release & Debug GPU Suites (`-L gpu -j 1 -R "M47|PhysicalAtmosphereAndCloudsTests|M46"`, NRI Validation ON):** Release **`9/9` PASS** (`50.73 s`); Debug **`9/9` PASS** (`105.09 s`), zero validation errors across D3D12 (`ID3D12Device14`) & Vulkan `1.3`.
- **Release `1,000`-Frame `1080p`/`1440p` Scorecard & Zero-Leak Soak (`--gpu --frames 1000 --soak --res both --no-validation`):** **PASS** (`14.52 s` hot PSO cache; `D3D12 1080p RTUltra = 5.188 ms`, `1440p = 8.822 ms`; `Vulkan 1080p RTUltra = 5.795 ms`, `1440p = 9.790 ms`; `PSNR = 71.707 dB` @ `1080p` / `71.766 dB` @ `1440p`; `deltaASBytes = 0 B`, `pendingCompactions = 0` on both APIs).
- **Automated `KiteEditor` Verification & Visual Captures (`Vulkan 1.3`):** `--verify-empty-startup` (`4.14 s`), `--verify-profiler-panel` (`3.67 s`, `53` passes), plus visually inspected Showcase, `RTDebugView` (`ASBounds`, `RayHitDist`, `ShadowMask`, `Reflections`, `DDGI`), and `Profiler` captures (`0` warnings/errors, `0` failedViews).

---

## 5. Explicit `NOT RUN` & Environment-Blocked Ledger

1. **Strict VFS Export `-dx12` & Multi-Plugin Fixtures (`verify_runtime_export.py`):** `--configuration Release` passed `empty-export` (`0`, `875` entries / `25266 KB`), `empty-packaged-preflight` (`0`), `empty-imports` (`0`), and standalone `KiteRuntime.exe --rhi=vulkan --no-fallback --frames=5` (`0`, `3.33 s`, `5` frames presented, `hits=258 dxc=0 initialized=0`), then failed on `empty-dx12` (`exit 1`) because `nri::HasOutput()` returns `false` when no active physical DXGI display output is connected (`Backend Direct3D 12: required SwapChainInterface unavailable`). Consequently, `empty-missing-package`, `vehicle`, `spline`, `terrain`, and `project` fixtures are **NOT RUN / BLOCKED** in the unattended host session (`0` defects in offscreen D3D12 tests).
2. **Manual Interactive Desktop UI & Third-Party GPUs:** Interactive desktop mouse/keyboard controls (`Render FX` UI clicks, Inspector edits, viewport camera flight) and non-NVIDIA GPU vendors (`AMD RDNA` / `Intel Arc`) are **NOT RUN**.
3. **Unfiltered Non-M47/M46/M30 CTest Targets:** Suites outside `-R "M47|M46|M30|KiteCookerLintTests|ArchitectureBoundaryChecks|PhysicalAtmosphereAndCloudsTests"` were **NOT RUN** post-final-edit.
