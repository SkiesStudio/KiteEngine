# M52 Wave 0 · Material measurement report

**2026-12-12 · HOLD** · [Plan](../milestones/MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/PLAN.md) · [Frozen gates](../milestones/MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/ARCHITECTURE.md#5-performance-and-release-decisions) · [Machine-readable evidence](M52_WAVE0_EVIDENCE.json)

The light scene reproduces slow Debug frames on both sides of the M51 boundary. On this hardware the main thread spends most of that interval waiting for a render-worker slot. The heavy fixture has a separate bottleneck in software rasterization of displaced geometry. Keep the two findings separate when prioritizing work. No production shader, preset, asset or scene was tuned.

## Scope and provenance

- R01 pins the project and revision table in [m52_replay.py](../../scripts/m52_replay.py). `git archive` reads `Samples/Sandbox` at `c2704ab1`. The light copy removes the final Terrain entity and native plugin list. Four entities remain. This controls for local edits and avoids plugin builds. The screenshot's live scene, private assets and exact camera are outside this trial.
- Mainline `c0b50b75`, M50 `6605f4c1` and M50/M51 `a3efa81d` used existing local builds associated with those checkouts. Their binary provenance is weaker than a clean rebuild. The pre-M51 Debug build used the pinned source archive. M51 closure `97ea4d23` is pinned but unmeasured. The original M50 base includes M51 through `58f99013`.
- The candidate descends from `a3efa81d` via planning and R01–R03. Candidate manifests identify HEAD `bf8b840b` during R04 development. The R04 commit containing this report includes the measurement changes. Earlier serial controls precede the compute timestamp patch. The native series includes it. The final geometry check adds an isolated fallback outside timing. Compare variants within each series. Reproduce from the report commit for a fresh comparison.
- Windows x64, RTX 3070 8 GiB, driver 32.0.16.1088, Balanced power plan. AC state and clock throttling were not independently logged. Display reported by WMI at 1920×1080, 143 Hz. The maximized Editor reported 2560×1392 with a 1472×838 scene view. MSVC 19.44.35228 Release `/O2 /Ob2 /DNDEBUG`, Debug `/Ob0 /Od /RTC1`. Edit mode, project quality and scale, VSync off, engine cap setting unchanged. No debugger attached to timing runs.
- R02 captures profiler frames and delayed GPU queries, including timestamp frequency in Hz, peak process working set, committed GPU memory, PSO events, CPU scopes and waits. The `frame` column joins data by profiler ID. `render_frame` is a diagnostic snapshot that can lag. Wall time includes CPU waits. The GPU value spans the main view. The final Editor series records offscreen GPU durations and pass timings separately in `previews.csv` and `passes.csv`. View 0 is the main view. Positive view numbers identify previews within the same frame. The `async_overlap` column is the existing batch-to-pass ratio. It cannot quantify elapsed overlap. Present includes queuing and back-pressure. CPU scopes may overlap each other and GPU execution. Never add the columns.
- Warm-up of 120 frames precedes measured runs. Nearest-rank p50, p95 and p99 include all timed frames. Release comparisons use the median of three run medians and the worst run p95 and p99, 1,000 frames each. Short runs are exploratory. RHI validation off for timing, on for separate correctness checks. Test processes ran serially. The [reporter](../../scripts/m52_report.py) rejects absent or invalid GPU timings, incomplete frames, drops, shader activity, changing dimensions, PSO churn, VSync and mismatched RHI or validation. The JSON retains rejection reasons and CSV hashes. Raw data stays local under `build/m52` with logs under `build/integration`.

## Light Editor

| Release series | RHI | Track | Wall p50 | Worst p95 | Worst p99 | Main GPU p50 | Present p50 |
|---|---|---|---:|---:|---:|---:|---:|
| Default queues | D3D12 | Idle | 4.256 | 5.868 | 7.382 | 2.736 | 3.631 |
| Default queues | D3D12 | Orbit | 4.188 | 5.324 | 6.845 | 2.687 | 3.380 |
| Default queues | Vulkan | Idle | 3.756 | 5.347 | 6.782 | 2.572 | 3.133 |
| Default queues | Vulkan | Orbit | 3.727 | 4.731 | 5.589 | 2.557 | 2.913 |
| Serial | D3D12 | Idle | 3.341 | 4.197 | 5.821 | 1.432 | 2.837 |
| Serial | D3D12 | Orbit | 3.453 | 4.432 | 5.309 | 1.444 | 2.749 |
| Serial | Vulkan | Idle | 3.567 | 4.956 | 6.013 | 1.666 | 2.929 |
| Serial | Vulkan | Orbit | 3.619 | 4.815 | 6.030 | 1.673 | 2.798 |

Default idle p50 corresponds to about 235 FPS on D3D12 and 266 on Vulkan. The light fixture is inside 5.56 ms median and 6.94 ms p95. Its wall and CPU profiler durations are identical by construction. The user's live scene and a separate capped run remain unverified. The `cells` case moves the camera in this light scene and provides only a path smoke test.

The original 300-frame `async` run is a retained negative control. Graphics-only queries had no durations for ClusterLightCull, AtmoSkyView, GTAOCompute and GTAOUpsample. R04 records durations within the active command buffer, checks compute timestamp support and units, and waits for the existing final graphics join before reading results. Absolute timestamps from different queues are never compared. Copy queues and devices with unsupported clocks remain unmeasured. Serial controls set `fx async_compute=off`. The Editor worker still runs in that mode.

## Debug and historical comparisons

| Debug, 300 frames each | RHI | Wall p50 | p95 | p99 | Main GPU p50 | Present p50 | Slot wait p50 when waiting |
|---|---|---:|---:|---:|---:|---:|---:|
| Default idle | D3D12 | 26.253 | 32.143 | 45.325 | 13.918 | 22.501 | 22.200 |
| Default idle | Vulkan | 25.039 | 30.625 | 43.122 | 13.274 | 21.429 | 21.077 |
| Serial idle | D3D12 | 22.285 | 27.033 | 39.142 | 1.581 | 18.739 | 18.4245 |
| Serial idle | Vulkan | 21.907 | 24.871 | 37.638 | 5.432 | 18.501 | 18.172 |
| Serial orbit | D3D12 | 25.003 | 28.793 | 44.916 | 4.174 | 20.425 | 20.104 |
| Serial orbit | Vulkan | 22.788 | 26.927 | 36.950 | 3.134 | 18.369 | 18.021 |

Default Debug reproduces about 38–40 FPS at rest. Waiting occurred on 292/300 frames in each default run. GPU frame spans can include gaps between submissions. A long span alone cannot assign the delay to a particular shader.

In the serial Debug probe, `Editor::WaitForRenderSlot` ran on 293/300 frames on each backend. Its conditional p50 was 18.4245 ms on D3D12 and 18.172 ms on Vulkan, inside Present at 18.739 and 18.501 ms. [EditorRenderContext::Present](../../Editor/src/EditorRenderContext.cpp) waits when two frames are outstanding. The observation localizes back-pressure. It does not isolate the worker's underlying CPU work, driver or GPU dependency. Inspect command recording, descriptor updates and sync on the worker before changing shader math.

Historical D3D12 runs share the same input hash within each configuration. Their `log_perf` snapshots are smoothed, sampled once per ten camera commands plus the final log. They cannot supply per-frame tail percentiles.

| Historical checkout | Config | Samples | Frame median | App CPU | Render CPU | Render GPU |
|---|---|---:|---:|---:|---:|---:|
| Pre-M51 | Debug | 16 | 24.99 | 20.92 | 20.92 | 5.20 |
| Mainline | Debug | 16 | 23.53 | 20.145 | 20.145 | 4.665 |
| M50 | Release | 51 | 3.34 | 2.44 | 2.44 | 1.43 |
| Integration | Release | 51 | 3.44 | 2.58 | 2.58 | 1.43 |
| Mainline | Release | 51 | 3.16 | 2.32 | 2.32 | 1.40 |

These samples give no reproducible interval for a 180-to-43 FPS regression within the same build configuration. The historical Debug snapshots imply about 40–43 FPS. No bisection or 10% Debug gate decision is justified from them. Pre-M51 Debug and mainline Release each failed one cold Editor start at RenderWorker initialization. Warm retries succeeded. Both failures are retained in the JSON and excluded from steady-state samples.

## Preview controls

| Release, serial | Closed p50 / p95 | Static p50 / p95 | Static minus closed p95 | Active p50 / p95 | Preview CPU p50 on edit |
|---|---:|---:|---:|---:|---:|
| D3D12 | 3.666 / 4.753 | 3.771 / 4.793 | +0.040 | 4.790 / 6.744 | 3.846 |
| Vulkan | 3.322 / 4.266 | 3.750 / 4.938 | **+0.672** | 4.701 / 6.671 | 3.629 |

The difference of worst-run p95 values exceeds the 0.25 ms budget on Vulkan. Individual Vulkan static p95 values were 4.213, 4.866 and 4.938 ms. Closed values were 4.100, 4.193 and 4.266 ms. These initial serial measurements predate preview GPU instrumentation. Active samples are diagnostic only and the reporter rejects them for timing. Keep the budget unchanged.

Every closed and static run recorded zero calls to `Editor::AssetPreview`. Every active run recorded 500 calls for 500 light changes. The six static runs cover 6,000 frames across both backends. The active path is a positive control for the scope. The initial 350-frame checks are retained separately. The final controls below repeat the comparison with separate GPU queries for the preview.

### Final interleaved run with default queues

Each backend ran closed → static → active, static → active → closed, then active → closed → static. The six active runs returned 3,000 separate preview GPU measurements for 3,000 edits. The six static runs returned zero preview GPU frames and no shader compilations. Each cell gives the median of medians and worst p95 in ms. The preview-only column includes edited frames only.

| RHI | Closed wall | Static wall | Static p95 change | Active wall | Active preview GPU |
|---|---:|---:|---:|---:|---:|
| D3D12 | 3.750 / 5.438 | 3.997 / 5.259 | −0.179 | 5.191 / 7.976 | 0.561 / 0.932 |
| Vulkan | 3.375 / 4.516 | 3.947 / 5.410 | **+0.895** | 4.903 / 6.827 | 0.463 / 0.835 |

Vulkan exceeded the static budget again. The individual p95 differences were +0.567, +1.245 and +0.949 ms. In the same series, median CPU time in `Application::ImGuiRender` increased from 0.383 to 1.199 ms for Vulkan and from 0.375 to 1.083 ms for D3D12. Profile UI work inside that scope at R13. Its duration overlaps other work and does not directly predict wall time. The negative D3D12 difference of worst p95 values does not establish a speedup. Deltas use unrounded times.

## Heavy scorecard

The [M51 scorecard](../../Tests/src/Test_M51MaterialScorecard.cpp) submits a headless 1280×720 mixed scene with POM, a displaced plane, a terrain material, caster and ray-query shadows. Wall time spans the render call including waits. There is no swapchain Present. `--control-no-tess` changes only the tessellation enable bit in this fixture. Both workloads use the serial control.

| Release | Tessellation | Wall p50 / p95 / p99 | GPU p50 / p95 / p99 |
|---|---|---:|---:|
| D3D12 | On | 20.797 / 23.096 / 24.180 | 20.742 / 21.685 / 22.056 |
| D3D12 | Off | 2.245 / 2.987 / 3.787 | 1.723 / 2.225 / 2.470 |
| Vulkan | On | 19.465 / 21.398 / 22.269 | 19.391 / 20.341 / 20.708 |
| Vulkan | Off | 2.223 / 2.816 / 3.207 | 1.352 / 1.834 / 2.073 |

Debug, one 120-frame trace each with tessellation enabled, had wall / GPU medians of 20.883 / 21.130 ms on D3D12 and 39.430 / 19.319 ms on Vulkan. Use the Release distributions as the starting point for the relative 5% p95 and 10% p99 limits.

In run one, GPU p50 for VisBufferSWRaster alone was 18.817 ms on D3D12 and 17.870 ms on Vulkan. Switching off tessellation changes the surface and is useful for attribution only. Retain displacement until a quality-matched reduction passes R15. The headless workload cannot explain the light Editor measurements by itself.

## Geometry and visual verification

The [preview fixture](../../scripts/m52_preview_fixture.py) adds a graph, instance and broken texture reference to a disposable project. D3D12 verification at 512×512 with one sample returned VisibilityTaskMesh for legacy Grass, graph and instance with tessellation disabled. A mismatched expected route and a missing base-color map each returned exit 1. Requesting tessellation on the old Grass without suitable height produced VisibilityIndexedIndirect without dicer counters and failed verification. Map presence here checks file resolution. It does not certify shader sampling or color transfer.

The validation-on scorecard runs first capture tessellation off and on for each receiver using VisibilityIndexedIndirect. At least 16 pixels covered in both runs must differ by more than 0.000001 in depth. Off has no tessellation counters. On must have nonzero generated and rasterized micro-triangles and written pixels.

| RHI | Receiver, material index | Generated | Rasterized | Written | Changed overlap |
|---|---|---:|---:|---:|---:|
| D3D12 | Scene, 1 | 12,800 | 10,274 | 84,312 | 65,287 |
| Vulkan | Scene, 1 | 12,800 | 10,273 | 84,317 | 65,287 |
| D3D12 | Terrain, 2 | 3,200 | 2,560 | 642,066 | 634,375 |
| Vulkan | Terrain, 2 | 3,200 | 2,560 | 642,066 | 634,375 |

A separate thumbnail view of the scene mesh forces an actual fallback. Both backends reported GPUCulledIndexedIndirectLOD with reason `view_kind_uses_forward_indirect`. The same check used by the Editor rejected the requested visibility route and accepted the observed fallback.

The [capture](../../Engine/SceneRendering/src/MaterialGeometryCapture.cpp) stores the resolved geometry route, material index, raw reversed-Z D32 depth, coverage mask and view-space geometric normals reconstructed from depth. Normals at silhouettes can be undefined. These are separate isolated scorecard receivers with identical projection and transforms, using different materials. The terrain receiver exercises the splat material on a mesh. Common Grass input through preview, scene and terrain, shading-normal readback, runtime clipmaps, art approval and matched UE captures are still open.

## Cooker exit

| Run | New shader compilations | Exit | Seconds |
|---|---:|---|---:|
| Initial empty shader cache | 548 | 0xc0000409 | 1108.94 |
| Reuse that cache | 0 | 0 | 12.25 |
| Single missing shader, deferred DXC shutdown | 1 | 0xc0000409 | 30.48 |
| Same missing shader, explicit DXC shutdown | 1 | 0 | 24.73 |
| Explicit shutdown and empty script handle guard | 1 | 0 | 15.31 |
| Reuse guarded run cache | 0 | 0 | 12.89 |
| Rebuilt with empty shader cache | 548 | 0 | 654.61 |
| Reuse rebuilt cache | 0 | 0 | 11.81 |

Both rebuilt runs completed without the script shutdown rejection. Cold elapsed times include unrelated machine load and serve as diagnostics only. The controlled miss omitted `c50b702488408819ea0e2bca99f398cd1b25347e9dce1c52df1330a251249d99.kiteshader` from a copy of the warm cache, triggering one Vulkan CSMain compile (31,464 bytes). A local Win64 debug-event probe captured second-chance 0xc0000409, parameter 7. Top frames in dxcompiler.dll 1.9.2609.5 were +0xf003ad, +0xef7f50 and +0xef782d. The stack continues through ntdll, DXC, KiteEngine and UCRT teardown. See JSON for module offsets and the probed engine hash. There are no symbols establishing a specific DXC source line.

The script shutdown warning also appeared on successful runs. The reversible experiment implicates compiler lifetime during teardown. [CookerLint](../../Tests/src/Test_CookerLint.cpp) now shuts down the shader compiler before logging ends and asserts the script module is unloaded. The [script manager](../../Engine/Scene/src/ScriptHotReloadManager.cpp) skips an empty destructor unload. A live unload still uses the owner-thread check. The diagnostic switch `--diagnose-deferred-dxc-exit` intentionally restores the failing order for isolated investigation.

## Decision and remaining evidence

Release and Debug builds of the Editor and scorecard succeeded. All seven selected CPU tests passed, including the M52 contracts and architecture boundaries. All four selected M51 GPU tests passed sequentially. The evidence JSON lists the exact tests. Separate 24-frame scorecards returned zero validation errors on each backend. The final Editor correctness probes on both backends validated 120 main frames each with the preview closed and another 120 each with 60 preview edits. The latter ran during the cold Cooker check and carry no performance credit.

The first baseline is usable for controlled experiments. **Hold promotion.** R01 has reproducible idle and orbit inputs. R02 records main, compute and preview timings with explicit rejection of incomplete samples. R03 proves displacement and two independent negative controls. R04 isolates the Cooker teardown failure and bounds the Debug observation. The performance, appearance and compatibility gates remain open.

The local archive contains 513 files. 69,314 frames passed trace integrity checks across timing, validation and short probes. Eight earlier runs are retained as rejected controls, including seven without preview GPU timestamps and one without compute timestamps. The archive check verified every CSV digest, the camera and command hashes, preview counts, and the link between each accepted Editor run and its manifest. The evidence JSON names the interleaved runs `gpu-*`, the first default series `native*` and the earlier serial preview trials `preview-*`.

- Finish the historical matrix with the closure build, matching per-frame Debug instrumentation, and a matched user-scene comparison. Record clock and power telemetry, the frame cap and the conditions behind the two cold Editor startup failures.
- Confirm common material identity through Studio, Scene and Terrain, including the clipmap. Keep separate approval for the visual set. The 512 px preview does not establish reference equivalence.
- Resolve static preview variance and profile worker scheduling before drawing conclusions about Debug. Retest heavy geometry at equivalent quality. Keep the frozen limits. Treat independent M50 traversal, shipping and vendor coverage as later checks.

## Reproduce

Run from this worktree root with the profiler enabled and the project toolchain configured. Each invocation uses a unique case directory. Capture the actual host settings in `build/m52/host.json` with keys `gpu`, `driver`, `display`, `power`, `compiler` and `cache`. See `hosts` in the JSON for the measured values. Keep a separate local shader cache for Cooker, Editor and timed experiments. Do not direct a command at the live Sandbox.

```powershell
function Invoke-MaterialCheck {
    python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- @args
    if ($LASTEXITCODE -ne 0) { throw 'Measurement failed. Retain the raw files.' }
}
Invoke-MaterialCheck cmake --build build --config Release -j 8 --target KiteEditor KiteM51MaterialScorecardTests KiteCookerLintTests
Invoke-MaterialCheck ctest --test-dir build -C Release -R '^M52MeasurementContracts$' -V -j 8

$root = Join-Path $PWD 'build/m52'
$case = Join-Path $root 'repeat-dx12'
$env:LOCALAPPDATA = (New-Item -ItemType Directory -Force "$root/Local").FullName
Invoke-MaterialCheck python scripts/m52_replay.py $case --host "$root/host.json" --light --backend dx12 --track idle --preview closed
foreach ($i in 1..3) {
    Invoke-MaterialCheck build/Editor/Release/KiteEditor.exe --project "$case/Sandbox/Sandbox.kiteproj" "--capture-plan=$case/plan.txt" --strict-rhi --rhi=dx12
    Rename-Item -LiteralPath "$case/trace" -NewName "run$i"
}
Invoke-MaterialCheck python scripts/m52_report.py "$case/run1" "$case/run2" "$case/run3" --editor --backend dx12 --aggregate

$score = 'build/Tests/Release/KiteM51MaterialScorecardTests.exe'
Invoke-MaterialCheck $score --gpu --backend dx12 --serial --frames 24 --trace-dir "$root/verify-dx" --geometry-dir "$root/buffers"
foreach ($i in 1..3) {
    Invoke-MaterialCheck $score --gpu --backend dx12 --serial --no-validation --frames 1000 --trace-dir "$root/heavy-repeat-$i"
}
Invoke-MaterialCheck python scripts/m52_report.py "$root/heavy-repeat-1/Direct3D12" "$root/heavy-repeat-2/Direct3D12" "$root/heavy-repeat-3/Direct3D12" --backend dx12 --aggregate

$fixture = Join-Path $root 'verify-repeat'
Invoke-MaterialCheck python scripts/m52_replay.py $fixture --host "$root/host.json" --light
Invoke-MaterialCheck python scripts/m52_preview_fixture.py $fixture
Invoke-MaterialCheck build/Editor/Release/KiteEditor.exe --project "$fixture/Sandbox/Sandbox.kiteproj" --strict-rhi --rhi=dx12 --verify-material-preview "$fixture/Sandbox/Content/materials/Grass_Patchy.kiteasset" --output "$fixture/grass.png" --no-tess --expect-geometry VisibilityTaskMesh
```

- Repeat with `vulkan` and the `Vulkan` output directory. Keep runs sequential. Use `--track orbit` or `--track cells` for movement. Use `--preview static` and `--preview active` to vary preview activity. For historical runs pass the matching `--revision`, configuration, host file and executable. Historical commands emit snapshots only. For validation specify `--validation` on replay and report plus `--rhi-validation` on the Editor.
- Compare `inputs_sha256` and configuration before aggregating. Use `--serial` on replay or scorecard for the single-queue control. Add `--control-no-tess` only to the heavy timing control, in a distinct directory. Keep `--geometry-dir` out of timing trials. For Cooker choose a new empty `LOCALAPPDATA` directory and run `Invoke-MaterialCheck build/Tests/Release/KiteCookerLintTests.exe` twice in the same environment.
- Raw CSV, summary, camera commands and input manifests are archived locally in `build/m52/M52_WAVE0_RAW.zip`. SHA-256 is recorded in the evidence JSON. The archive excludes the source assets, screenshots, binaries and user settings. Geometry readbacks are separate under `build/m52/geometry3`. No external upload.
