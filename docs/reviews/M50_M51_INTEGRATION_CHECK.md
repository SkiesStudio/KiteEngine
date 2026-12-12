# M50 and M51 integration check

**12 December 2026 · Release · Windows x64 · NVIDIA GeForce RTX 3070**

**Decision — hold promotion.** The candidate builds and all 32 distinct selected CTest cases passed individually, including successful retries. One direct lint process exited abnormally during teardown and several successful cases emitted a shutdown diagnostic. Reproduce and classify these before promoting. This report covers integration only. It cannot clear the existing [M50 release hold](M50_OPEN_WORLD_SCORECARD.md) or the [M51 quality gaps](M51_MATERIAL_GAP_REVIEW.md).

## Candidate identity

Base `codex/m50-open-world` at `6605f4c1` already contained mainline through `58f99013`. Candidate `codex/m50-m51-integration` at `a3efa81dd97cd1a4b634e026e61a3b45d15991ce` adds the ten mainline commits in their original order with `-x` provenance. The M52 documentation lives on a separate descendant branch. The original project scenes were not part of the integration.

| Mainline | Candidate | Scope |
|---|---|---|
| `29918cc7` | `29987c58` | Displacement shadow and silhouette checks |
| `47debd28` | `130dd9c5` | Studio environment |
| `ed1774e8` | `e6628951` | Preview telemetry and verification |
| `2bfc633f` | `c312a824` | Masters, attributes and Cooker file names |
| `c034ef74` | `3d1bb0ef` | Fab calibration |
| `5ad19e1b` | `362500a6` | Parameter collections |
| `21355301` | `acb97ccd` | Dynamic instances and resource reclamation |
| `ab8438b6` | `2798e33d` | Studio and instance tooling |
| `97ea4d23` | `0c444910` | Lint, shader audit and original closure |
| `c0b50b75` | `a3efa81d` | On-demand preview and Sandbox ground maps |

**Conflicts.** Preserved [M50 VSM bounds](../../Engine/SceneRendering/src/VSMPageCache.cpp#L288), which include nonnegative WPO plus the greater of mesh and material displacement and retain HLOD proxy identity. Kept both OpenWorld units and renamed Material units in [Cooker](../../Engine/Cooker/CMakeLists.txt#L9). Retained M50's hold and the M51 delivery record in the roadmap and milestone index. Eight CRLF lines flagged by default Git whitespace checks are inherited from mainline. The check with `core.whitespace=cr-at-eol` passed.

## Results

Fresh Ninja Multi-Config Release build, MSVC, separate shader cache and test scratch directory. The build used local dependency source directories from the main checkout. All long-running commands used the 120-second inactivity watchdog. GPU cases ran serially. Logs listed below are local to `build/integration/` in the integration worktree.

| Check | Observed | Log |
|---|---|---|
| Build | 20 targets, 1,016 steps, 718.34 s. MSVC D9025 debug-information option overrides. | `build-release.log` |
| Architecture | 1,383 files and 37 CMake files, PASS | `architecture.log` |
| M50/M51 CPU | 16/16, including 7 M50 and 9 M51 cases, 172.90 s | `cpu-release.log` |
| M50/M51 GPU | 12/12, including 4 M50 and 8 M51 cases, 438.52 s | `gpu-release.log` |
| Editor | Empty startup, five UI frames, exit 0 | `editor-release.log` |
| Plugin panel | PASS, 0.07 s before a sibling timeout | `aux-cpu.log` |
| Graph nodes | Initial silent-run watchdog timeout. Isolated verbose CTest PASS in 67.72 s | `graph-verbose.log` |
| Material instances | PASS in 85.78 s | `aux-gpu.log` |
| Cooker lint | Two CTest timeouts at 120 s. Direct process failed after 207.64 s. Warm CTest PASS in 11.66 s. | `cooker-release.log`, `cooker-retry.log`, `cooker-unfiltered-binary.log`, `cooker-final.log` |

The short validation-on scorecard at 1280×720 reported 24 frames, two tessellated instances and ray query active. GPU p50/p95 was 21.477/50.797 ms on D3D12 and 20.855/21.278 ms on Vulkan. PSNR was 57.151 dB and SSIM rounded to 1.000. Texture, buffer and PSO deltas and validation error counters were zero. D3D12 p95 warrants a longer matched trial. Do not infer a steady-state Editor FPS regression from this run.

The master POM instance versus flat synthetic fixture measured 120 dB on D3D12 and 73.0872 dB on Vulkan. The same instance across APIs measured 120 dB. MID end-state Forward versus Visibility measured 44.9334 and 44.9337 dB. The actual cross-API MID result was 95.0462 dB. These are separate comparisons with different thresholds.

## Follow-up before promotion

The later [M52 Wave 0 investigation](M52_WAVE0.md#cooker-exit) reproduces the teardown failure, captures the stack and verifies the fix with empty and warm shader caches on the descendant branch. The original integration revision and its decision remain unchanged.

1. **R01–R04 · Reproduce teardown.** Direct `KiteCookerLintTests.exe` ended with `0xC0000409` immediately after a shutdown rejection. The [guard](../../Engine/Scene/src/ScriptHotReloadManager.cpp#L395) also logged on successful Cooker, Studio, master import and collection/instance tests. This correlation is insufficient to attribute the crash. Capture first-failure stack and lifetime order with isolated empty and warm caches. Compare mainline, M50 and candidate before assigning ownership. Require clean exits, no shutdown error and repeatable cold and warm results.
2. **R02 · Improve observation.** Verbose output separates shader compilation from silence. Investigate the CTest wall limit and cold shader workload independently of the watchdog. Keep failures visible. The GPU log includes pipeline cache misses, feature-query warnings and unused Vulkan vertex attributes. Check these separately from the zero NRI error count.
3. **R16 and R21–R24 · Preserve scope.** Debug integration, cross-vendor hardware, interactive desktop review, matched UE5 rendering, the long M50 traversal and the full Shipping export matrix on this candidate were **NOT RUN**. Use the [M52 gates](../milestones/MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/ARCHITECTURE.md#5-performance-and-release-decisions) before any performance or release claim.
