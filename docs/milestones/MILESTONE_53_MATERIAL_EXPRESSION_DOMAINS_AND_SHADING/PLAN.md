# M53 · Material expression, domains and shading fidelity

**Phase 82** · [Roadmap](../../../ROADMAP.md) · [Architecture](ARCHITECTURE.md) · [M52 plan](../MILESTONE_52_MATERIAL_QUALITY_AND_PERFORMANCE/PLAN.md) · [M51 gap review](../../reviews/M51_MATERIAL_GAP_REVIEW.md)

**Proposed · 0/30 commits.** M52 makes the current surface material correct, calibrated and affordable. M53 adds what artists need to build UE5-class materials: texture objects and custom code, material domains beyond surfaces, and the shading models that carry character and environment hero assets. Release requires reviewed hero captures and measured budgets. M53 does not claim full UE5 parity.

**First deliverable.** A human head with SubsurfaceProfile skin, eyes and hair cards, and a wet street with graph decals and a post-process outline, rendered on both backends under the M52 calibrated rig and approved in artist review.

| Gap at `dcbb32a9` | Decision |
|---|---|
| The graph document has no domain, blend-mode extension or usage fields. | Additive schema v2. v1 files stay byte-identical. S02. |
| Pins carry only `Float`–`Float4` and `MaterialAttributes`. Eight textures per graph. | Compile-time texture objects, cube, array and 3D sampling, 16-texture budget. S04–S06. |
| No custom HLSL node. | Sandboxed node with typed pins and macro-based sampling. S07. |
| Six shading models, 3-bit GBuffer ID with two free values. | 5-bit ID in the existing fp16 channel, then Subsurface Profile, Eye, Hair and Single Layer Water. S10–S15. |
| Decals reduce graphs to a fixed record. No post-process, light function, UI or volume domain. | Full graph execution per domain on existing passes. S19–S24. |
| No usage flags, shader complexity view, node search or clipboard. | Usage-driven permutations, view modes, Studio UX. S25–S27. |

## 1. Prerequisites and order

- S01–S03 may start now. They change no runtime behavior.
- S04–S09 start after M52 R17 merges, or with an agreed split of shared compiler files. If R17 needs more than eight textures, move S06 into M52 and record it in both plans.
- Visual acceptance for any checkpoint requires M52 R10 and R12. Timing gates use the M52 R02 instrumentation. S26 requires M52 R19.
- Each row below is one reviewable commit with its own test or evidence. The planning commit is excluded. Finish a wave before promoting the next. Register tests as `KiteM53*Tests` with labels `m53` plus `cpu` or `gpu`. Never commit licensed source packs, private captures, workstation paths or generated output.

| Wave | Priority | Checkpoints | Required outcome |
|---|---|---|---|
| 0 · Contracts | P0 | S01–S03 | Confirmed gaps, schema v2, frozen budgets |
| 1 · Expression | P0 | S04–S09 | Texture objects, sampling, budget, custom code, switches, custom UVs and data |
| 2 · Shading | P0 | S10–S15 | GBuffer meta v2, energy compensation, skin, eye, hair, water |
| 3 · Translucency | P0 | S16–S18 | Blend modes, lighting modes, thin glass |
| 4 · Domains | P0/P1 | S19–S24 | Custom depth, post process, decal, light function, UI, volume |
| 5 · Tooling | P1 | S25–S27 | Usage flags, view modes, Studio UX |
| 6 · Release | P0 | S28–S30 | Hero gallery, budgets, shipping and closure |

## 2. Commits and acceptance

### Wave 0 · Confirm the gaps and freeze the targets

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| S01 | Publish the capability matrix from [architecture §1](ARCHITECTURE.md#1-baseline-and-dependencies) with a runtime probe for each listed gap. Add the hero manifest: source, license class, hashes, intended model and domain. Add `scripts/test_m53.py` contracts. | Probe output for every gap, labeled confirmed or already present. Hero manifest without licensed bytes. `M53Contracts` passes in CTest. |
| S02 | Schema v2: `Domain`, `BlendMode`, `Usage`, translucency, post-process and decal blocks. Domain-specific validation of outputs and inputs. | Every committed `.kiteasset` material loads and saves byte for byte. Unknown domain, illegal node per domain and instance domain change are rejected with stable codes. |
| S03 | Measure the pre-M53 baseline for every row of [architecture §9](ARCHITECTURE.md#9-performance-budgets) and the permutation ledger for built-in masters and Sandbox. Freeze the targets. | Machine-readable report with revision, hardware, backend, sample counts. Ledger totals per material. Any target changed from the architecture value is listed with a reason. |

### Wave 1 · Let artists express it

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| S04 | Texture object types, `TextureObjectParameter`, texture inputs for functions, instance overrides. | A function sampling a texture input gives the same output as the inlined graph. Branching on an object fails validation. An override changes the bound texture without a DXC recompile. |
| S05 | `SampleTextureCube`, `SampleTexture2DArray`, `SampleTexture3D`, `SampleTextureGrad`, per-node `SamplerSource` with shared samplers. | Analytic fixtures per type on forward and VisBuffer routes, both backends. Clamp, wrap and mirror differ as expected at UV edges. Sampler count reported per variant. |
| S06 | Raise the bindless budget to 16 through parameter-heap indices. Fixed-slot routes fit or reject with `M016`. | 16-texture graph renders identically on both routes. Root DWORDs unchanged per reflection. Timing for 8 versus 16 textures at equal coverage. |
| S07 | Custom HLSL node with typed pins, allowlisted includes, `KITE_SAMPLE` macros, `#line` mapping and `M014`. | Car-paint flake node renders on both backends. Each rejected token fails with node and line. A raw `.Sample(` forces forward with a reason. Code change invalidates only dependent variants. |
| S08 | `QualitySwitch`, `ShadingPathSwitch`, `DDX`/`DDY` including the compute neighbor-difference path. | Each preset selects its branch. Derivatives match a pixel-shader reference within 1% on a smooth analytic field. Compute cost reported, no change for graphs without derivatives. |
| S09 | `CustomizedUV0`–`3` and `PerInstanceCustomData` through a parallel `space8` SSBO and `MaterialCustomDataComponent`. | Custom UVs match per-pixel evaluation on linear fields in both routes. 1,000 instances with distinct data. `GPUInstanceData` remains 256 B. Save, reload and Play/Stop preserve values. |

### Wave 2 · Shade what makes it beautiful

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| S10 | GBuffer meta v2 (5-bit model ID in bits 0–2 and 6–7), shared `ShadingModels.hlsli`, character tile queue. | Legacy scenes produce identical GBuffer contents. Simple-PBR tiles stay within the 2% budget. Forward, deferred and ray-query paths include the same BRDF file. |
| S11 | Multiscatter energy compensation from the split-sum DFG lookup. `FromExpression` with a declared static model set. | White-furnace sweep within 0.97–1.0 for DefaultLit and ClearCoat. Toggle per quality preset. A graph switching two models per pixel classifies correctly. |
| S12 | `AssetKind::SubsurfaceProfile`, profile atlas, Burley diffusion in `SubsurfaceScatteringPass`, dual-lobe skin specular, transmission, `M_Skin`, `M017`. | Step-lit slab bleed within 10% of the authored radius. Ear transmission responds to thickness. Pass within budget. Two profiles on one screen stay separate. |
| S13 | Eye model, `M_Eye`, `MF_EyeRefraction`. | Iris parallax and cornea refraction track a moving camera without swimming. Separate iris normal changes diffuse only. Hero eye capture on both backends. |
| S14 | Hair model (Marschner R, TT, TRT with dual-scattering approximation) for cards, `M_Hair`, ray-query simplification documented. | Lobe test against the CPU reference. Hair cards with TAA and VSM show no flicker in an orbit clip. Within budget. |
| S15 | Single Layer Water model and pass after opaque, optics shared with `WaterSurface.hlsl`, `M_SingleLayerWater`. | Depth-dependent absorption matches Beer-Lambert within 2% on a ramp pool. Refraction is stable at grazing angles. No dependency on `Plugins/Water`. |

### Wave 3 · Translucency and glass

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| S16 | `Modulate`, `AlphaComposite`, `AlphaHoldout`, `SortPriority`, two-sided translucency. | Analytic blend fixtures per mode against expected formulas. Sort priority overrides distance. Legacy `Transparent` and `Additive` output unchanged. |
| S17 | `VolumetricNonDirectional` lighting and `RenderAfterDOF`. | Particle field cost against `SurfaceForward` at equal coverage. After-DOF content stays sharp with DOF enabled. |
| S18 | `ThinTranslucent` model and `M_ThinGlass`. | Colored transmittance and top specular in one pass. Bottle hero capture. Within 10% of an equivalent translucent material. |

**Decision after S18.** A shading-only release may skip to S28–S30 if Waves 4–5 are explicitly deferred. Publish the reduced scope and do not credit deferred items.

### Wave 4 · Material domains

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| S19 | Custom depth and stencil target, `RenderCustomDepth` and stencil value on primitive components, Nanite through the indexed LOD path. | 50 tagged primitives within budget. Stencil values read back exactly. Untagged scenes allocate nothing. |
| S20 | Post-process domain with four locations, `SceneTexture`, `PostProcessVolumeComponent` blending, `M018`. | Outline from custom stencil, desaturation before bloom, and a replacing tonemapper. Extent correct under DRS. Unavailable inputs fail validation on the forward route. |
| S21 | Deferred decal domain executing full graphs in `DecalBufferPass`, output masks, sort priority, emissive. Fast path kept. | Animated tire-mark and grime decals. Masks leave unselected channels untouched. 100 decals within budget. Fast-path content unchanged. |
| S22 | Light function domain with a dynamic atlas sampled through the cookie path. | Window-projection on spot and directional lights, animated caustic on a point light. 8 animated functions within budget. VSM unchanged. |
| S23 | UI domain in `CanvasRenderer` with batching by material. | Animated health-bar material in the packaged Runtime HUD. Batch-break count and cost reported. |
| S24 | Volume domain with `LocalFogVolumeComponent` evaluated per froxel. | Noise-driven fog in a box volume with a `Texture3D`. Overlap cap enforced and counted. 4 volumes within budget. |

### Wave 5 · Tooling

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| S25 | Usage flags, usage-driven cooking, runtime fallback, ledger enforcement, `M013` and `M019`. | Assigning to a new primitive kind sets the flag and dirties the asset. Missing usage draws the default material and logs once. Cooked permutation count drops against S03 for Sandbox. |
| S26 | `MaterialDebugViewMode` including shader complexity from M52 R19 reflection and forward quad overdraw. | Every mode on both backends. Complexity source labeled per backend. Unavailable counts show as unavailable. |
| S27 | Studio node search, subgraph copy and paste, find-in-graph, parameter groups and sort priority, pin hover preview, Material Analyzer. | Exercise the actual UI: paste between two graphs, undo, save, reopen. Analyzer finds an injected duplicate parameter and an unused texture. Manual GUI results recorded or labeled `NOT RUN`. |

### Wave 6 · Integration and release

| ID | Commit scope | Evidence required before merge |
|---|---|---|
| S28 | Hero gallery for all ten assets in [architecture §10](ARCHITECTURE.md#10-appearance-acceptance) across Studio, Scene and domain views on both backends, artist review log, optional matched UE5 captures. | Every gate in §10 passes or is recorded as blocked. UE5 comparisons without a reproducible setup are labeled unavailable. |
| S29 | Combined hero scene timing, 1,000-frame lifetime soak with create, edit and destroy cycles for every new domain. | §9 targets met on both backends. No memory growth, stale handles, validation errors or new PSOs after warm-up. |
| S30 | `ShaderPrewarmer::AuditM53MaterialShaders`, lint `M013`–`M020`, reachable export fixtures, legacy scene matrix, plugin materials, closure report. | Existing five export cases plus one per new domain pass. Old scenes render unchanged. Each S ID links to a commit and artifact. |

## 3. Promotion checklist

- [ ] **Evidence** — Each result names revision, configuration, hardware, backend, sample count, capture IDs, metric, threshold and outcome.
- [ ] **Appearance** — Hero review and the objective checks in [architecture §10](ARCHITECTURE.md#10-appearance-acceptance) pass. Cross-backend agreement and UE5 comparison are reported separately.
- [ ] **Cost** — [Architecture §9](ARCHITECTURE.md#9-performance-budgets) passes against the S03 frozen values with identical settings.
- [ ] **Compatibility** — No forced asset rewrite, identical legacy GBuffer data, unchanged plugin sources, clean cooking and runtime export.
- [ ] **Decision** — Material quality, platform coverage and M50/M52 status are reported separately. Untested vendors and manual checks are `NOT RUN`.

**Out of scope.** Substrate multi-slab BSDFs, hair strands and groom simulation, runtime and streaming virtual texturing, curve atlas parameters, a mobile or forward-only shading path, and heterogeneous volumes. Each needs its own proposal once a named asset requires it.
