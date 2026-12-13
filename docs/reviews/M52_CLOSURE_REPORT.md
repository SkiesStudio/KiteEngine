# M52 Material Quality, Performance & Authoring — Closure Report

**Status:** **24/24 implementation checkpoints completed (`R01`–`R24`) · Promotion on `HOLD`** (pending Wave 2 manual artist visual sign-off & interactive UI review; M50 release blockers remain independently on `HOLD`).  
**Scope:** Baseline instrumentation, reference material import & PBR fidelity fixes, preview transfer & lighting calibration, performance budgets & adaptive fallback, `MaterialLayer`/`MaterialLayerBlend` authoring & runtime MID/MPC workflows, streaming residency (`M49`/`M50`), backward compatibility, Shipping package/lint closure, and documentation.  
**Hardware / Backends Verified (Waves 1–5):** Windows 11, RTX 3070, Direct3D 12 (DXIL) and Vulkan 1.3 (SPIR-V) with NRI Validation enabled where noted.

---

## 1. Implementation Checkpoints (`R01`–`R24`)

| Checkpoint | Wave | Summary | Commit | Verification / Report |
|---|---|---|---|---|
| **R01** | Wave 0 | Pin disposable Sandbox inputs & deterministic Editor replay tracks | `ceb90601` | [Wave 0 Report](M52_WAVE0.md) |
| **R02** | Wave 0 | Join Editor/scorecard CPU scopes with delayed GPU queries | `4a6e9043` | [Wave 0 Report](M52_WAVE0.md) |
| **R03** | Wave 0 | Verify material preview routes & capture scene/terrain depth counters | `bf8b840b` | [Wave 0 Report](M52_WAVE0.md) |
| **R04** | Wave 0 | Publish frame/geometry baselines & fix Cooker DXC teardown | `dcbb32a9` | [Wave 0 Report](M52_WAVE0.md) |
| **R05** | Wave 1 | Report material source hashes, dimensions, scale units & lint errors | `fc0fee79` | [Wave 1 Report](M52_WAVE1.md) |
| **R06** | Wave 1 | Standalone/graph height routing, opposing GPU ramps & terrain depth alignment | `7554e41b` | [Wave 1 Report](M52_WAVE1.md) |
| **R07** | Wave 1 | Wire master fidelity controls (`Specular`, `SpecularAA`, `MicroShadow`, foliage, PDO) | `cfe6d269` (`0b37a556`) | [Wave 1 Report](M52_WAVE1.md) |
| **R08** | Wave 1 | Rehearse reversible reference reimports (`Grass_Patchy`) & publish Wave 1 evidence | `6cbeab0c` (`46258a43`) | [Wave 1 Report](M52_WAVE1.md) |
| **R09** | Wave 2 | Measure preview UVs in meters on planes & spheres | `2c4dac10` | [Wave 2 Report](M52_WAVE2.md) |
| **R10** | Wave 2 | Lock preview transfer & calibrated lighting controls | `2317121a` | [Wave 2 Report](M52_WAVE2.md) |
| **R11** | Wave 2 | Reconcile detail normals, cavity attenuation & shadow resources | `b50be978` | [Wave 2 Report](M52_WAVE2.md) |
| **R12** | Wave 2 | Compare measured previews, ground relief & isolated shadow views | `c74a8db7` (`06984a8b`, `429b1a5a`) | [Wave 2 Report](M52_WAVE2.md) |
| **R13** | Wave 3 | Eliminate per-frame disk I/O in static preview & add worker wait scopes | `d31722b3` | [Wave 3 Report](M52_WAVE3.md) |
| **R14** | Wave 3 | Bound POM & self-shadow traces by projected pixel footprint | `06873d92` | [Wave 3 Report](M52_WAVE3.md) |
| **R15** | Wave 3 | Parallelize tessellation micro-triangle rasterization & fallback budgets | `fae41179` | [Wave 3 Report](M52_WAVE3.md) |
| **R16** | Wave 3 | Publish Wave 3 performance comparison, preset costs & evidence | `00116be1` | [Wave 3 Report](M52_WAVE3.md) |
| **R17** | Wave 4 | Add `MaterialLayer` & `MaterialLayerBlend` assets with compile-time stack lowering | `5e9f4ef7` | `M52MaterialLayersTests` |
| **R18** | Wave 4 | Ordered `MaterialInstance` `LayerStack`, scoped overrides & Layer Parameters UI | `b7f76da6` | `M52InstanceLayerStackTests` |
| **R19** | Wave 4 | Replace hard-coded shader stats with DXIL/SPIR-V reflection & pipeline layout diagnostics | `a98ab188` | `M52ShaderDiagnosticsTests` |
| **R20** | Wave 4 | Authoring-to-runtime coverage for MID, MPC, solo preview, undo & bindless reclamation | `943b0445` | `M52AuthoringRuntimeTests` / `_GPU` |
| **R21** | Wave 5 | Integrate material residency with M50 streaming, HLOD proxy invalidation & M49 clipmaps | `ee36e4ec` | `M52StreamingResidencyTests` / `_GPU` |
| **R22** | Wave 5 | Verify pre-M51/Sandbox compatibility, reversible reimport & publish compatibility matrix | `a0f78128` | [`M52_COMPATIBILITY_MATRIX.md`](M52_COMPATIBILITY_MATRIX.md) |
| **R23** | Wave 5 | Cooker `MaterialLayer`/`MaterialLayerBlend` tracking (`M013`), `StrictPackageMode` GPU & Shipping CLI | `ce89785e` | `M52ExportAndShippingTests` / `_GPU` |
| **R24** | Wave 5 | Publish M52 closure report, upgrade guide & milestone index updates | *(closure docs commit)* | [`M52_CLOSURE_REPORT.md`](M52_CLOSURE_REPORT.md) |

---

## 2. Verified Wave 5 Results (`R21`–`R23`)

All Wave 5 checks below were executed cleanly in both **Debug** and **Release** on Windows (RTX 3070), with sequential (`-j 1`) GPU execution and `python scripts/check_architecture.py --root .`:

- **`R21` Streaming Residency, HLOD & Clipmap Parity (`ee36e4ec`)**:
  - CPU (`Debug` & `Release`, `4/4`): `M52StreamingResidencyTests`, `KiteM49TerrainClipmapRenderingTests`, `KiteM50WorldPartitionStreamingTests`, and `KiteM50OpenWorldScaleScorecardTests` passed (`0.60 s` / `0.21 s` for `M52StreamingResidencyTests`).
  - GPU (`Debug` `108.09 s`, `Release` `56.55 s`, `4/4`, D3D12 + Vulkan, validation ON): `M52StreamingResidencyTests_GPU`, `KiteM49TerrainClipmapRenderingTests_GPU`, `KiteM50OpenWorldScaleScorecardTests_GPU_D3D12`, `KiteM50OpenWorldScaleScorecardTests_GPU_Vulkan` passed with `0` `[NRI Error]`; deferred texture retirements & bindless slots drained cleanly (`pending=0, stale=0`), and clipmap seam PSNR at `0 m`, `256 m`, and `16000 m` measured `100 dB`.
- **`R22` Legacy Compatibility & Reversible Reimport (`a0f78128`)**:
  - `M52LegacyCompatibilityTests` passed in Debug and Release (`1.09 s`), confirming pre-M51 flat materials keep `UseHeightMap = false` / `ReliefMode = None` / `Specular = 0.5`, disposable `Samples/Sandbox` copies round-trip preserving `# KiteFileIdentity` UUIDs while leaving source SHA-256 digests unchanged, `MaterialImporter` dry-run/repeat/rollback works cleanly with `AssetLinter`, and pre-R17 `MaterialInstance` assets without `LayerStack` resolve cleanly.
- **`R23` Cooker Dependencies, `StrictPackageMode` GPU & Shipping CLI (`ce89785e`)**:
  - `CookGraphBuilder` & `AssetLinter` now track `CookTargetKind::MaterialLayer` / `CookTargetKind::MaterialLayerBlend` (`M013`), scope `Snapshot.AssetDirectory` around `MaterialGraphHLSL` / `MaterialInstanceResolver` / `ShaderPrewarmer`, and accept named `RTParticipation` enum tokens (`Default`/`ForceInclude`/`ExcludeFromRT`) emitted by `SceneSerializer`.
  - CPU (`Debug` & `Release`): `M52ExportAndShippingTests` (`12.16 s` Release) and `KiteCookerLintTests` (`11.18 s` Release) passed; cooked `Data.kitepak` (`1130` entries, `42689 KB`) included height, layer, blend, mask, MPC, and terrain assets, and negative checks failed as expected (`M013` for missing layer, `M010` for missing height texture).
  - GPU (`Debug` `131.60 s`, `Release` `19.10 s`, D3D12 + Vulkan, validation ON, `0` `[NRI Error]`): `M52ExportAndShippingTests_GPU` detached from source disk and mounted `Data.kitepak` under `FileSystem::SetStrictPackageMode(true)`, rendering all 4 surface types non-black and driving `MPC_WorldTint.GlobalTint` with `0` runtime DXC recompiles.
  - Shipping CLI (`verify_runtime_export.py`, `Release` `KiteEditor.exe`): all 5 cases (`empty`, `vehicle`, `spline`, `terrain`, `project` — packaged preflight, imports, D3D12, Vulkan, and missing-package checks) passed (`build/m52/r23-export/results.json`).
- **Architecture Check**: `python scripts/check_architecture.py --root .` -> `KITE_ARCH_CHECK PASS` (`Files scanned: 1393; CMake files: 37`).

---

## 3. Promotion Checklist ([`PLAN.md §3`](../milestones/MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/PLAN.md))

| Gate | Status | Notes |
|---|---|---|
| Wave 1 automated correctness & height/PBR parity (`R05`–`R08`) | **PASS** | See [`M52_WAVE1.md`](M52_WAVE1.md) (`0b37a556`) |
| Wave 2 calibration & isolated shadow/ground checks (`R09`–`R12`) | **HOLD** | Automated metrics recorded in [`M52_WAVE2.md`](M52_WAVE2.md); manual artist visual sign-off still open |
| Wave 3 frame budgets, preview I/O & preset costs (`R13`–`R16`) | **PASS** | See [`M52_WAVE3.md`](M52_WAVE3.md) & [`M52_WAVE3_EVIDENCE.json`](M52_WAVE3_EVIDENCE.json) |
| Wave 4 authoring, layers, reflection stats & runtime (`R17`–`R20`) | **PASS** | `MaterialLayer`/`LayerStack`, DXIL/SPIR-V reflection, MID/MPC, `0` leaked bindless slots |
| Wave 5 residency, compatibility, Shipping export & docs (`R21`–`R24`) | **PASS** | D3D12/Vulkan StrictPackageMode GPU + 5/5 `verify_runtime_export.py` + `KITE_ARCH_CHECK PASS` |
| **Promotion Decision** | **HOLD** | Implementation is `24/24` complete; release promotion awaits manual Wave 2 artist visual sign-off |

### Explicitly `NOT RUN` Items

- **Interactive Desktop Editor GUI walk-through** (manual Material Studio, Material Instance Layer Parameters, preview viewport interaction, and Play/Stop inspection by a human artist/operator).
- **M51 closure binary (`97ea4d23`) side-by-side capture** against live mainline previews.
- **AMD / Intel GPU hardware validation** (all GPU verification ran on a single NVIDIA RTX 3070 Windows system).
- **Matched UE5 scene side-by-side timing/visual comparison** (engine-internal fidelity & preset budgets were measured; external UE5 frame/appearance parity requires a matched external UE5 fixture).
- **M50 Open-World Release Blockers**: tracked independently under [`M50_OPEN_WORLD_SCORECARD.md`](M50_OPEN_WORLD_SCORECARD.md) (`HOLD`).

---

## 4. Upgrade Guide & Known Limitations

1. **Legacy & Sandbox Materials Stay Non-Destructive**: Pre-M51 flat `Material` assets without `heightMap` or `reliefMode` remain flat (`UseHeightMap = false`, `ReliefMode = None`, `Specular = 0.5`). No automated step mutates `Samples/Sandbox` or existing user projects in place (see [`M52_COMPATIBILITY_MATRIX.md`](M52_COMPATIBILITY_MATRIX.md)).
2. **Height / Relief Opt-In & Unit Calibration**: Relief and displacement are opt-in via `heightMap` / `ORM` alpha (when `packORMHeightInAlpha: true`) or graph `DisplacementMagnitude`. `AssetLinter` enforces `[0, 2.0] m` hard bounds (`M007`) and warns above `0.5 m` (`M011`) to catch `cm -> m` scale mistakes.
3. **Reversible Reimport Workflow**: Always rehearse `KiteCooker import-material ... --dry-run` first and preserve pre-import hashes/backups; direct overwrite without backups bypasses wrapper rollback protection.
4. **Material Layers & `MaterialParameterCollection` Authoring**: Use `MaterialLayer` / `MaterialLayerBlend` assets inside `MaterialInstance.LayerStack` (keyed by stable `LayerID`, scoped per layer so duplicate layers keep independent overrides). `AssetLinter` validates referenced layers/blends/masks (`M013`) and MPC bounds (`M012`). Always pass explicit `CookProfile = Shipping` and keep `FileSystem::SetAssetDirectory` aligned when invoking cooker/lint tools outside `CookGraphBuilder`/`AssetLinter`.
5. **Runtime Packaging (`StrictPackageMode`)**: All height textures, layer/blend assets, masks, and `MaterialParameterCollection` dependencies reachable from `StartScene` / `IncludedScenes` are tracked by `CookGraphBuilder` and bundled into `Data.kitepak`. Avoid dynamic runtime path fabrication that bypasses static reachability without adding assets to an always-included cook root.
6. **Hardware Ray Tracing & `RTParticipation`**: `SceneSerializer` emits named `RTParticipation` values (`Default`, `ForceInclude`, `ExcludeFromRT`); `AssetLinter_RayTracing` (`R002`) supports both named and legacy numeric (`0`/`1`/`2`) tokens.
