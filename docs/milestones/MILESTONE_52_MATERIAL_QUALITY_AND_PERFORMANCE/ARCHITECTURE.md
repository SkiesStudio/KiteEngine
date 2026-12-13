# M52 · Material quality, performance and authoring architecture

**Phase 81 · Wave 2 in verification** · [Implementation plan](PLAN.md) · [First measurements](../../reviews/M52_WAVE0.md) · [Review and UE5 comparisons](../../reviews/M51_MATERIAL_GAP_REVIEW.md) · [M51 contracts](../MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/ARCHITECTURE.md)

R04 freezes the engineering targets in §4 and §5 at their original values. The [first evidence set](../../reviews/M52_WAVE0_EVIDENCE.json) identifies fixtures, configuration, trace hashes and exclusions. Any subsequent threshold change needs a new revision and a comparison against the original target. Missing comparisons remain open.

## 1. Ownership and boundaries

| Owner | Responsibility | Constraint |
|---|---|---|
| Engine/Asset and Engine/Cooker | Source identity, typed map descriptors, material and optional layer assets, cook dependencies, validation | Retain old readers and stable UUIDs. No project writes during inspection. |
| Engine/Scene and SceneRendering | Resolve overrides, snapshot changed data, select a supported path per view, report its cost | No UI state in extraction, no shader compilation on dynamic scalar changes. Preserve M50's HLOD identity and conservative bounds. |
| Engine/Renderer, RHI and shaders | Compile variants, bind resources, evaluate surface and geometry, timestamp passes | Keep the 128 B base record, 32 B relief record, 256 B constants, 256 B instance and 64-DWORD limit. Any change to these requires separate architecture review. |
| Editor and Editor/UI | Isolated preview world, camera and rig presets, graph and instance editing, capture manifest | Reuse engine shading. A preview override never changes an asset or the active scene. |
| Terrain plugin | Adapt linked layers into the same resolved inputs for mesh terrain and clipmaps | No engine dependency on plugin internals. Use the existing SDK boundary. |
| Tests and release tooling | Synthetic fixtures, backend checks, image comparisons, trace collection, shipping verification | Keep licensed external packs optional outside the private visual evaluation. Never replace a missing sample with a fabricated pass. |

```mermaid
flowchart LR
  I[Source maps and metadata] --> C[Cooker provenance and validation]
  C --> A[Material, graph or instance]
  L[Optional layer assets] --> A
  A --> S[Resolved surface inputs]
  T[Terrain adapter] --> S
  S --> Q[View and quality policy]
  Q --> F[Forward and POM]
  Q --> V[Visibility and displacement]
  Q --> W[Shadow geometry]
  F --> D[Color, depth and telemetry]
  V --> D
  W --> D
  D --> E[Scene and preview comparison]
  D --> P[Frame and residency report]
```

The resolved surface is a logical agreement on input values. Reuse existing material, graph and extraction records. Avoid adding another persistent material representation or a per-frame scene scan.

## 2. Reproducible measurement

**R01–R04.** Use the same deterministic project and camera path with both the editor and an isolated render fixture. Inventory candidate revisions separately.

| Revision | Comparison | Exclusions |
|---|---|---|
| `c2704ab1` | Pre-M51, legacy content only | No estimate for features or CLI switches unavailable on that revision |
| `97ea4d23` | Original M51 closure | Does not include the later on-demand preview change |
| `c0b50b75` | Mainline after preview fix | Compare against closure at identical content hashes to separate the sample asset change |
| `6605f4c1` → `a3efa81d` | M50 before and after ten cherry-picks | The earlier M50 base already includes M51 through `58f99013` |
| M52 candidate | Compare against its exact integration parent and the pinned mainline | Never substitute the current branch tip for a recorded revision |

1. Record revision, asset hash, camera matrices, viewport and render scale, GPU, driver, AC power mode, RHI, compiler flags, validation, quality, screen refresh, VSync, cap, cache state and resolution. Freeze the sequence of simulation steps.
2. Separate a minimal editor scene from the existing 1280×720 relief, terrain and ray-query workload. Include the actual user scene locally when authorized. Use disposable copies. Preserve user-authored camera and asset paths.
3. Run Debug and Release independently. Use D3D12 and Vulkan in series. Compare idle versus orbit, closed versus static versus actively edited preview, one fixed scene versus moving across cells. Toggle one feature at a time before testing combinations. No concurrent build or asset import during a timed trial.
4. Record cold startup and first-use compilation separately. For steady state, warm at least 120 frames and wait for pending shader work to drain. Collect three runs of at least 1,000 frames per release comparison. Use short smoke checks during development. Report each run, median of run medians, worst p95/p99 and valid sample counts. Never remove stutters from the steady-state population.
5. Time input, UI, extraction, shader compilation, descriptor updates, CPU submission, present and fence waits. Timestamp GPU passes for depth, material resolve, tessellation, VSM, AO, lighting, post and each preview. Report overlaps explicitly. GPU and CPU work can overlap. Avoid adding them to infer wall time.
6. Record validation-on correctness and validation-off timing separately. A missing timestamp, unsupported backend or throttled trial cannot pass the corresponding timing gate. Retain raw samples with rejection reasons.

**Attribution rule.** Reproduce a delta on matched revisions, show the corresponding CPU scope or GPU pass and confirm with a reversible A/B toggle. Bisect only a reproducible interval. If totals are stable but the UI stutters, inspect input-to-present latency, waits and preview work before changing surface math.

## 3. Data, geometry and authoring contracts

### Source to surface · R05–R08

See [Wave 1 evidence and scope](../../reviews/M52_WAVE1.md). Use [the isolated reference workflow](../../guides/MATERIAL_IMPORT_GUIDE.md#rehearse-a-reference-refresh) for standalone materials. Import decisions and retained authored settings are separate artifacts. Runtime graph signatures append fidelity pins to preserve existing signature indices. Explicit zero is a valid override. A graph that writes conservative pixel depth skips the unshifted prepass and uses forward rasterization even in a Visibility scene. Compute shading cannot change the winning primitive after visibility selection. The shared [height decoder](../../../Engine/Resources/Shaders/MaterialHeightCommon.hlsli) returns the authored center for absent packed displacement.

| Field | Required behavior | Test |
|---|---|---|
| Origin | Record source hash, relative path, metadata key, chosen channel, original and cooked dimensions, precision, conversions, generator and importer versions. | Same source and flags produce the same content and decisions. Reimport reports changed inputs and preserves explicit user overrides. |
| Color and data | Decode base color from its declared transfer once. Normal, ORM and H are linear. Preserve height precision where supported and record quantization. Keep normal convention and tangent handedness consistent. | Gray ramp, mirrored UV, +Y/−Y normal pair, mip chain, known roughness ramp and zero-metal dielectric. |
| Height | Explicit override, pack H, declared packed ORM.a, opt-in synthesis, then none. Standalone H reads R. Packed height uses 0–250, 255 means absent. Reserve 251–254 for validation. Never infer relief from legacy opaque alpha. | Opposing R/A ramps with constant complementary channels. Compare first and last sampled texels, decoded depth, silhouette, shadow and missing-height fallback. |
| Physical dimensions | For known Megascans cm metadata use meters = cm × 0.01. Keep both dimensions in meters. Per-axis preview tile count comes from mesh distance divided by tile size. Keep authored UV transforms independent. | For pcciV0 use 3.093897 cm, 0.85 m square, bias 0.506807. Tolerance ±0.00001 for 0.030939 m, 0.036399 UV scale, 0.506807 center. Also test rectangular tiles and unknown units. |
| Missing units | Prefer explicit units and known schema. Warn on ambiguity. No unconditional magnitude heuristic for unknown exporters. | A one-meter explicit scale stays one meter. A legacy document without height keys stays flat. |

Exercise flat assets, graph masters and derived instances with identical map bindings and scalar defaults. Check each control at minimum, default and maximum. Include two independent instances on one mesh. Test expected differences with a signed direction or an analytic signal, in addition to platform parity. A pair of equally flat renders cannot pass relief validation.

### Geometry and fallback · R06, R11, R14–R15, R21

- Compute the conservative world-space margin from nonnegative WPO plus the maximum applicable mesh or resolved material displacement. Preserve proxy identity when caching or invalidating VSM pages. Validate animated bounds, negative scale and camera cuts.
- Geometry displacement drives visible depth and close-range shadow geometry. Pixel parallax shifts sampling and can push depth conservatively on supported routes. It cannot provide the same silhouette. Compare like techniques across backends. For POM versus Tess check their different intended signals.
- Use projected error, material eligibility and hardware support for route selection. Log requested route, actual route, fallback reason, visible pixels, micro-triangles and shadow pages. Use hysteresis and a continuous fade. Avoid applying the full displacement twice during handoff.
- Validate a sphere, a subdivided plane, authored static geometry, mesh terrain, clipmaps and a streamed proxy. Missing optional features must yield a documented fallback with correct resource ownership. Test camera reversal and loaded-to-proxy-to-loaded transitions.

### Artist workflow · R17–R20

- Extend existing MaterialAttributes and functions with optional ordered layer and blend references. A layer carries a stable ID independent of position. Scope overrides by layer ID and parameter ID, with deterministic defaults and parent resolution. Repeated references to one asset must allow independent edits.
- Lower the stack through the existing compiler. Detect cycles and fail before generating permutations outside the recorded platform budget. Reuse a variant for value-only changes. Include layer versions, masks, switches and backend in the static key. Pin dependencies during a live preview and release them when the view closes.
- Graph, instance and source changes invalidate only affected previews. Persist edits only through normal save. Preserve undo, solo previews, Play/Stop reset and slot reclamation. Gate on actual UI actions and saved-file diffs.
- Present bytecode size, reflected resources, pipeline layout, measured timings and estimates with separate labels. A missing compiler counter is unavailable. Keep tool-specific estimates out of mandatory measurements.

## 4. Appearance and interaction

**R03, R09–R12 and R18–R20.** Maintain three independent references. See the [Wave 2 measurements](../../reviews/M52_WAVE2.md). A screenshot from UE is a qualitative preview reference until matched inputs and camera metadata are available.

1. **Art direction.** Use the supplied Fab Grass image to discuss blade density, soil distribution, brightness, cavity depth and silhouette. Unknown studio settings preclude pixel-level certification against the screenshot.
2. **UE5 comparison.** Pin engine version, render path, mesh and tangent basis, camera, UV, map hashes, world units, light geometry, environment, exposure, working space, display transform and output size. Record deviations and raw buffers where possible. Mark the comparison unavailable if the setup cannot be reproduced.
3. **Kite regression set.** Publish approved lossless images with masks and depth. Keep per-route baselines for intentional differences. Review reference changes independently of code changes. Never promote the candidate image automatically.

| Gate | Frozen measurement | Failure condition |
|---|---|---|
| Source channels | Check known unlit inputs at texel centers before tonemapping. | Error above one 8-bit code value for uncompressed 8-bit source or above declared source quantization. |
| Calibration | Uniform linear 18% gray and white reference cards under the locked unlit path. Check a gray ball and chrome sphere with the same HDRI and exposure in all views. | Linear gray differs by more than 0.005, or display transfer applied twice. Missing reference metadata blocks comparison. |
| UV and depth | Measured plane and sphere equator. Constant flat field, ramp and step. Verify near-surface depth and displaced edges at 1024 px. | Scale error over 2% away from poles, wrong displacement sign, missing response, or over one pixel p95 silhouette error against the approved same-route fixture. |
| Cross-backend | Same scene, route, feature flags, resolution and foreground mask. Report RGB PSNR, SSIM, max error and depth separately. | PSNR below 45 dB or SSIM below 0.99 in deterministic opaque fixtures. An empty mask, fallback or missing capture fails. Keep legacy test thresholds visible until replaced. |
| Appearance | Compare grass, rock, wet soil, metal and foliage at frontal, oblique and grazing angles. Use fixed coverage and compare foreground p10/p50/p90 display luma and highlight clipping with the approved Kite reference. | Absolute percentile delta over 0.03 on a 0–1 scale, clipping growth over 1 percentage point, or failed visual review. Do not apply this threshold to unmatched storefront photos. |
| Temporal | Fixed speed orbit, grazing sweep, distance ramp, stationary frames and reverse traversal. Inspect seams, shadows, specular stability and transitions. | Cracks, black speckles, unrequested route churn, or visible LOD pop. Include review clips and per-frame difference plots. |
| Interaction | Orbit, switch meshes, preview a node, edit an instance, reset, drag a layer, undo, save, reopen and run Play/Stop. | Missing action, stale preview, lost override, leaked selection or change to an unrelated asset. Headless startup alone cannot close this gate. |

Ship the measured fixture deltas and reviewer decision separately. Quality acceptance requires both visual review and the relevant numerical checks.

## 5. Performance and release decisions

**R13–R16 and R21–R24.** The following initial budgets apply to a matched machine and workload. Keep a quality comparison beside every time saving.

| Profile | Frozen acceptance |
|---|---|
| Light editor, Release | For the agreed 180 FPS scene on the reference RTX 3070, uncap presentation, target median frame time ≤5.56 ms and p95 ≤6.94 ms. Require matched settings and report the capped run separately. |
| Debug editor | Compare to the matched pre-change Debug baseline with the same validation and debugger state. Bound median and p95 regression to 10% each. Identify the dominant wait or pass if 23 ms at rest reproduces. Do not infer Debug targets from Release. |
| Static preview | After warm-up and invalidation drain, zero new offscreen draws and shader compiles for an unchanged static preview over 300 frames. Compare hidden, visible and animated states separately. Static preview overhead ≤0.25 ms p95 over closed view. |
| Heavy relief workload | On both backends, wall-frame and GPU p95 at most 5% above an identically configured fresh baseline, p99 at most 10% above. Record p95 per pass and a quality curve. Historical 720p numbers are context only. |
| Lifetime | Over 1,000 post-warm frames with create, edit, release and traversal cycles, no unbounded memory growth, capacity exhaustion, stale handles, validation errors or new PSOs after the fixed permutation set is warm. Explain and bound any surviving allocation by owner. |
| Streaming | Compare identical cell traces on the integrated base and candidate. Require no missing dependencies, stale heights, degraded culling bounds or lost proxy shadows. Preserve independent [M50 limits](../../reviews/M50_OPEN_WORLD_SCORECARD.md). |

**Release evidence.** Register new M52 tests with `m52` plus `cpu` or `gpu`. Run [M51 baseline checks](../MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/PLAN.md#4-verification-commands-for-the-existing-baseline) and affected M50 tests in the integration worktree. Retain Debug and Release logs, input manifest, frame CSV, shader variants, screenshot pairs, difference masks, route counters, memory samples, UI review and packaged runtime output. Record untested vendors and manual checks as `NOT RUN`. Keep private reference data outside version control.

**Rollback.** Introduce changes behind explicit project, asset or view settings with a documented legacy path. Preserve original files during reimport, stage writes and validate before replacing them. Restore the paired project snapshot and content manifest on failure. Invalidate derived shader and texture keys for affected resources only. Verify old scenes after rollback. A shared ABI break, lost override, incorrect geometry, unexplained budget failure or missing mandatory evidence blocks release.
