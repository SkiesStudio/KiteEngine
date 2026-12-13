# M52 · Material quality, performance and authoring

**Phase 81** · [Roadmap](../../../ROADMAP.md) · [Architecture](ARCHITECTURE.md) · [M51 feature ledger](../MILESTONE_51_MATERIAL_SYSTEM_3_0_UNIFIED_SURFACE_AND_TERRAIN/PLAN.md#L133) · [Baseline review](../../reviews/M51_MATERIAL_GAP_REVIEW.md) · [M50/M51 integration results](../../reviews/M50_M51_INTEGRATION_CHECK.md)

**Implementation checkpoints R01–R24 completed (`24/24`); Wave 5 verified; Wave 2 visual review & promotion on hold**. See the [Closure Report](../../reviews/M52_CLOSURE_REPORT.md), [Compatibility Matrix](../../reviews/M52_COMPATIBILITY_MATRIX.md), [Wave 0 report](../../reviews/M52_WAVE0.md), [Wave 1 report](../../reviews/M52_WAVE1.md), [Wave 2 visual report](../../reviews/M52_WAVE2.md), [Wave 3 performance report](../../reviews/M52_WAVE3.md), and [Wave 3 evidence](../../reviews/M52_WAVE3_EVIDENCE.json) for coverage and unresolved checks. The mainline review starts at `c0b50b75`. The integration candidate `a3efa81d` includes M50 at `6605f4c1` and ten M51 cherry-picks. M50 remains on hold under its [own scorecard](../../reviews/M50_OPEN_WORLD_SCORECARD.md). The [Part II closure](../../reviews/M51_CLOSURE_REPORT.md) describes feature delivery at `97ea4d23`. [Architecture §2–5](ARCHITECTURE.md#2-reproducible-measurement) defines the pass criteria. Commit counts track implementation only.

**First deliverable.** Match the scale and depth of the Quixel Grass reference under controlled conditions with predictable cost. A good result on the sphere must carry over to a plane, a scene object, and terrain. The supplied storefront image is an art reference. A claim about matching UE requires a separately reproducible UE capture with the same content and documented setup.

| Review observation at baseline | Decision and next evidence |
|---|---|
| Sandbox [Grass_Patchy](../../../Samples/Sandbox/Content/materials/Grass_Patchy.kiteasset#L55) uses 2K maps and generated height. Reconstructing from its B/N/ORM reproduced the H file byte for byte. Importing the complete pcciV0 pack selected its explicit H and read 0.85 m, 0.030939 m and 0.506807. | Capture source hashes and import decisions before touching assets. Establish a separate approved reference. R05–R08. |
| With identical Fab 2K maps and Studio lighting, UV 4×2 gave finer grass on the sphere than 1×1. At 512 px, switching 2K to 4K at 1×1 changed little. Median encoded luma in the central 85% radius was about 0.58 in Kite versus 0.28 in the supplied image. | Treat brightness as a symptom. Camera, UV orientation, display transfer and lighting differ. Do not hard-code UV 4×2 or a global exposure correction. R09–R12. |
| The [master](../../../Engine/Asset/src/BuiltinMasterMaterials.cpp#L345) selects alpha from a standalone height map. The tested 2K H file has constant alpha and varying red. [Flat tessellation](../../../Engine/Resources/Shaders/VisBufferTessellateDice.hlsl#L283) reads red. The [instance fixture](../../../Tests/src/Test_MasterMaterialsAndFabImport.cpp#L680) selects POM. | Verify channel selection on actual geometry before changing the compiler. This finding alone cannot explain the flat Sandbox image. R06–R07. |
| The pre-existing screenshot shows about 43 FPS in Debug at rest. A light Release run reached about 180 FPS. The historical heavy 720p soak has different content and the [scorecard](../../../Tests/src/Test_M51MaterialScorecard.cpp#L700) collects whole-frame times. | No causal attribution yet. Compare like configurations, identify the expensive pass or CPU wait, then decide which optimizations to keep. R01–R04 and R13–R16. |

## 1. Implementation order

Each row is one reviewable commit with its own test or evidence. The planning commit is excluded. An unproven optimization becomes a measurement report and regression test, with a documented decision to leave behavior unchanged. Finish the preceding wave before promoting the next. Independent experiments may share a frozen input manifest. Never commit licensed source packs, private screenshots, absolute workstation paths, or generated output directories.

| Wave | Priority | Checkpoints | Required outcome | Earlier requirements |
|---|---|---|---|---|
| 0 · Measurement | P0 | R01–R04 | Reproducible visual and timing baselines | C51-12, 19–21, 28, 30 |
| 1 · Import and shading | P0 | R05–R08 | Correct surface inputs across render paths | C51-01–05, 13–18, 22–24 |
| 2 · Appearance | P0 | R09–R12 | Approved Studio, Scene and Terrain outputs | C51-06–10, 16–21, 24 |
| 3 · Frame cost | P0 | R13–R16 | Measured frame budgets and quality fallback | C51-04–08, 12, 16–21, 26–30 |
| 4 · Authoring | P1 | R17–R20 | Reusable layers and trustworthy diagnostics | C51-22–29 |
| 5 · Integration | P1 | R21–R24 | Streaming, shipping, adoption and final evidence | C51-07–12, 25–30 |

## 2. Commits and acceptance

### Wave 0 · Capture the baseline before changing behavior

R01 `ceb90601`, R02 `4a6e9043`, R03 `bf8b840b` and R04 (the [evidence report](../../reviews/M52_WAVE0.md) commit) establish the first baseline. R05–R08 passed [Wave 1 verification](../../reviews/M52_WAVE1.md). R09–R12 are in [Wave 2 verification](../../reviews/M52_WAVE2.md) (visual review open). R13–R16 passed [Wave 3 verification](../../reviews/M52_WAVE3.md). R17–R20 delivered authoring layers, shader reflection diagnostics, and MID/MPC runtime parity. R21–R24 completed streaming residency integration, compatibility verification ([matrix](../../reviews/M52_COMPATIBILITY_MATRIX.md)), Shipping export verification, and the [Closure Report](../../reviews/M52_CLOSURE_REPORT.md) (promotion remains on hold pending manual Wave 2 visual sign-off).

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| R01 | Freeze the pre-M51, closure, current and candidate revisions, project copy, scene hashes, camera tracks, display and device settings. | Replay the idle camera and a deterministic movement path twice. Identical input manifests, no writes to the source project. Label unsupported feature combinations. |
| R02 | Extend the scorecard and Editor diagnostics with CPU scopes, queue waits, GPU timestamps per pass, PSO events and peak resident memory. | Export machine-readable timings with valid sample counts and calibrated units. Reject missing GPU samples, skipped backends and mislabeled validation modes. |
| R03 | Extend preview verification to flat, graph and instance assets with matching Scene and Terrain views. Export actual route, material ID, depth, normals, masks and micro-triangle counts. | Force one fallback and one missing map. Both must fail their expected-route check. Verify real tessellation with geometry counters and a depth change. |
| R04 | Run the matrix in §2 of the architecture, isolate regressions and publish the first evidence set. | Report CPU versus GPU versus presentation costs by configuration. Identify the first reproducible regression interval, or record no reproduction and bounds. Reproduce or isolate the Cooker exit failure on cold and warm caches. Capture a stack before assigning cause. Hold promotion on abnormal teardown. Freeze budgets before tuning. |

### Wave 1 · Repair data and shader invariants

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| R05 | Record map origin, source size, scale units, physical dimensions, normal convention, resizing and synthesis in import output. | Explicit H beats synthesis. Verify the pcciV0 numbers in §3, mixed units, missing metadata, glTF extras and a pack without H. Reject a failed lint even when import exits zero. |
| R06 | Unify standalone R, packed ORM alpha and missing-height handling in master graphs, POM, geometry, VSM and terrain. | For R ramp / A constant and inverse fixtures, verify displaced depth, silhouette and light-space depth on both backends. Legacy RGB ORM gives no relief. |
| R07 | Verify every advertised master control and inheritance path, including Specular, MicroShadow, Specular AA, Normal Y, PDO and two-sided foliage. | Parameter sweeps change the intended channel on flat and graph instances. Inactive features have no effect. Verify leaf backlighting and a grazing-angle sequence. Publish same-renderer and cross-backend comparisons separately. |
| R08 | Add a reversible reference-import workflow and correct import guidance. Preserve identities and authored overrides. | Compare a dry run and actual import, repeat import twice, keep the same UUID, preserve overrides and restore the original bytes. No implicit rewrite of existing Sandbox assets. |

### Wave 2 · Establish a shared visual target

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| R09 | Add physical-scale preview mapping with independent U/V controls, explicit mesh dimensions and per-asset opt-in. | Verify a 0.85 m tile on a measured plane and an equatorial arc. Check seam, poles and scale while orbiting. Changing preview scale does not dirty the authored material. |
| R10 | Calibrate the light rig, HDR environment, exposure and display transfer with reference cards. | Capture base color, direct, indirect, specular and final color separately. Pass numeric checks in §4. Keep bright metal and dark soil detail visible. |
| R11 | Reconcile displacement, macro and detail normals, cavity, height self-shadow and cast shadow depth. | Compare near, oblique and grazing views. Capture VSM on/off, validate no duplicate AO attenuation, cracks or inverted normals, and check transitions on moving cameras. |
| R12 | Publish a reviewed gallery and automate regression comparisons across Studio, Asset, Instance, Scene and both Terrain paths where supported. | All mandatory captures meet §4. Store camera and input manifests. Log visual review outcomes. A missing reference remains open. |

### Wave 3 · Recover measured performance

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| R13 | Address the measured Editor CPU or wait cost. Inspect hidden views, preview invalidation, material extraction, descriptor updates and validation overhead separately. | Trace CPU work before and after. No redundant static preview rendering, no stale frame after edits or device recreation. Keep Debug validation enabled in its normal configuration. |
| R14 | Bound POM and shadow cost by projected size, with fast paths for materials without relief or visible self-shadow. | Compare at fixed quality and equivalent relief depth. Report sample counts, pass p95, missing-height fast path and grazing-angle stability. |
| R15 | Budget geometry, shadow pages and screen-space effects. Exercise Tess → POM → normal fallback with hysteresis. | Bound micro-triangle spikes and VSM invalidations during orbit and traversal. Validate displacement bounds and HLOD proxy transitions. No holes or silent capability downgrade. |
| R16 | Compare the four baselines with identical settings and publish quality preset costs. | Pass §5 separately for idle, moving, previews and heavy scenes. Include Debug diagnosis. Stop promotion on unexplained regressions. |

**Decision after R16.** A repair-only release candidate may proceed directly to the applicable integration checks R21–R24 if R17–R20 are explicitly deferred. Publish the reduced scope. Do not credit deferred features or waive the release gates. The default sequence below includes the upgrades.

### Wave 4 · Authoring and diagnosis

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| R17 | Introduce optional layer and blend assets over the existing MaterialAttributes bus and compile-time graph lowering. | Reject cycles and missing dependencies. Verify height/weight blends, RNM, independent parameters and a single-layer fast path against a hand-authored graph. |
| R18 | Expose an ordered instance layer stack, masks, groups, resets and per-layer overrides. | Create soil/grass/wetness, reorder, duplicate, undo, save, reload and verify independent repeated-layer overrides and unchanged parent. Exercise the actual UI. |
| R19 | Replace assumed root costs and sampler counts with compiler reflection and actual pipeline layout where available. Surface active variants, fallbacks and measured pass costs separately. | Cross-check two variants per backend against artifacts. Mark unavailable metrics and estimates. No hard-coded cost presented as measured. |
| R20 | Complete authoring-to-runtime coverage for parameter updates, solo previews, recompiles and editor undo. | Two instances share a parent. Change one via MID, drive both via MPC, then stop and reload. No scalar/vector DXC recompiles, stale preview or leaked heap slots. |

### Wave 5 · Open-world integration and release

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| R21 | Integrate material residency with M50 streaming, HLOD and M49 clipmaps. Keep mainline-only coverage independent. | Traverse cell boundaries in both directions under memory pressure. Record request lifetimes, evictions, proxy handoff, depth bounds and terrain seams. Label unavailable M50 runs explicitly. |
| R22 | Exercise legacy scenes, import recovery and authored migration on disposable copies. | Compare before/after snapshots and identifiers, load previous assets, verify the recovery procedure, and publish the compatibility matrix. |
| R23 | Add a reachable export fixture and run scoped CPU, GPU, prewarm, architecture, editor and Shipping checks. | Existing five export cases pass. Verify dependencies and actual runtime pixels for a height-enabled instance, terrain, layer if included, and MPC on both backends. Include a missing-dependency negative case. |
| R24 | Publish the signed-off visual set, timing report, limitations, upgrade guide and decision in the milestone index. | Link each R ID to a commit and artifact. Record each unmet condition as blocked, deferred or not run. Require the release checklist below. |

## 3. Promotion checklist

- [ ] **Evidence** — Each result identifies source revision, build configuration, hardware, backend, sample count, capture IDs, observed metric, threshold and outcome. Keep historical results separate.
- [ ] **Appearance** — Artist review of approved internal references, objective checks and interaction coverage meet [§4](ARCHITECTURE.md#4-appearance-and-interaction). Distinguish cross-backend agreement from external reference matching.
- [ ] **Cost** — [§5](ARCHITECTURE.md#5-performance-and-release-decisions) passes with identical quality and no hidden frame limiter. Every new preset includes residual risk and a lower-cost fallback.
- [ ] **Compatibility** — No forced asset rewrite. Preserve legacy layouts and plugin ownership. Test cooking and recovery. No leaks, validation errors or unresolved reference failures on supported routes.
- [ ] **Decision** — Report separately on material quality, platform coverage and M50 release status. A pass here cannot clear independent M50 blockers. Do not advertise full UE feature parity or untested hardware.

Full multi-slab BSDF compilation, unrelated renderer replacements and a new terrain format remain out of scope. Consider them separately only if approved examples cannot be represented after the surface workflow passes.
