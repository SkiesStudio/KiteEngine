# M15 U10 requirement index

This index reconciles the atomic requirement IDs in [the M15 plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md) with the U10-E source routes and review. The plan remains the authoritative wording and historical evidence. Current acceptance and finding dispositions are in [the independent review](M15_U10_CODEX_REVIEW.md).

A final leaf remains **NOT RUN** until the applicable checks are reconciled against the corrected source. Historical package checkboxes provide provenance. Parent requirements derive their outcome from their children. U7 DDGI retains its experimental opt-in status.

## Source and verification routes

| Scope | Feature | Implementation and consumers | Evidence route |
| --- | --- | --- | --- |
| U0 | Fixture contracts and comparison | `Tests/Fixtures/M15`, `scripts/compare_images.py`, `RenderDiagnostics` | U0 baseline evidence in PLAN and the historical parity recalculation |
| U1 | Direct lighting | `LightingService` → `ForwardPBR.hlsl` / `MaterialSurface.hlsl`, native shadow owners | KiteLocalShadowRenderingTests, KiteEnvironmentRenderingTests |
| U2 | Environment and IBL | `SceneExtraction` → `RHIEnvironment` / `EnvironmentBake` → sky and IBL bindings | KiteEnvironmentBakeTests, KiteEnvironmentRenderingTests |
| U3 | RHI, render graph and surface contract | `RHIViewTargets`, `RenderGraph`, `ResolvedSurface`, `ViewContext` → `RHISceneRendererPasses` | KiteRenderUnitTests, native RenderGraph and RHI resource-view checks |
| U4 | GTAO and contact shadows | `GTAOPass` → `GTAO.hlsl` → opaque visibility/lighting resolve | KiteEnvironmentRenderingTests, U4D/U4E Editor replays |
| U5 | Depth hierarchy, captures, SSR, LTC and planar | `HiZGenerationPass`, `ReflectionService`, capture schedulers, `ScreenSpaceReflectionPass`, `PlanarReflectionPass`, LTC shader path | KiteEnvironmentRenderingTests, roughness and red reflection Editor replays |
| U6 | Volumetric fog | `FroxelFogPass` → media injection/integration → opaque and transparent composition | KiteEnvironmentRenderingTests, FroxelSlit Editor replay |
| U7 | Experimental DDGI | `GIService` → `DDGIPass` → `DDGICommon.hlsli`; opt-in grid | KiteEnvironmentRenderingTests, U7_DDGI Editor replay |
| U8 | Exposure, bloom and TAA | `PostProcessPass` and `ViewContext` → exposure, bloom, history resolve and export | KiteEnvironmentRenderingTests, U8_HDRBloomTAA Editor replay |
| U9 | Advanced material models | `Material`, `ResolvedSurface`, `MaterialSurface.hlsl`, `SubsurfaceScatteringPass` → Preview/Runtime | KiteEnvironmentRenderingTests, Preview surfaces, U9_Materials Editor replay |
| U10 | Authoring and rollout | See U10 source routes below | See consolidated U10 review and execution ledger |

## U10 checkpoints

| Checkpoint | Delivered code | Implementation and consumers |
| --- | --- | --- |
| U10-A | `b7fab12c` | Inspector controls → shared view-target and material policy |
| U10-B1 | `e41275c5` | Probe UI and project settings → capture cache and Runtime settings sync |
| U10-B2 | `558fac49` | Asset Preview, scene/assembly codecs, Editor save and Runtime product paths |
| U10-C | `15334c94` | RenderQualityPreset and RenderBackendPolicy → project, view and GPU pass settings |
| U10-D1 | `b10da533` | Product executables, native integration matrix and frozen Editor parity fixtures |
| U10-D2 | `34e216e9` | M15U10BaselineScorecard and lifetime/presentation fixtures |
| U10-E | `cabc717e` | Consolidated review, corrections and corrected-source gates |

## Atomic requirements

| Requirement | Feature | Verification route | Disposition |
| --- | --- | --- | --- |
| `M15-U0-01.1` | Freeze dirty-path policy and source commit. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L224) | NOT RUN (full corrected-source gate) |
| `M15-U0-01.2` | Preserve user-authored scene changes. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L227) | NOT RUN (full corrected-source gate) |
| `M15-U0-02.1` | Create smooth-sphere fixture. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L230) | NOT RUN (full corrected-source gate) |
| `M15-U0-02.2` | Create roughness/metal sweep fixture. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L234) | NOT RUN (full corrected-source gate) |
| `M15-U0-02.3` | Create numbered reflection-box fixture. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L238) | NOT RUN (full corrected-source gate) |
| `M15-U0-02.4` | Create probe-overlap fixture. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L241) | NOT RUN (full corrected-source gate) |
| `M15-U0-02.5` | Create post/temporal/resource-edge fixtures. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L244) | NOT RUN (full corrected-source gate) |
| `M15-U0-03.1` | Freeze HDR/display comparison space. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L247) | NOT RUN (full corrected-source gate) |
| `M15-U0-03.2` | Freeze backend matrix and warmup/sample policy. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L250) | NOT RUN (full corrected-source gate) |
| `M15-U0-03.3` | Freeze diagnostic channels. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L253) | NOT RUN (full corrected-source gate) |
| `M15-U0-04` | Add non-mutating baseline manifest/report validation. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L256) | NOT RUN (full corrected-source gate) |
| `M15-U0-05.1` | Record open historical findings. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L259) | NOT RUN (full corrected-source gate) |
| `M15-U0-05.2` | Withdraw unsupported FIXED/driver claims. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L262) | NOT RUN (full corrected-source gate) |
| `M15-U0-06.1` | Reference smooth normals. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L265) | NOT RUN (full corrected-source gate) |
| `M15-U0-06.2` | Reference Hi-Z reduction. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L269) | NOT RUN (full corrected-source gate) |
| `M15-U0-06.3` | Reference probe direction. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L283) | NOT RUN (full corrected-source gate) |
| `M15-U0-06.4` | Reference roughness-to-mip mapping. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L290) | NOT RUN (full corrected-source gate) |
| `M15-U0-07.1` | Create deterministic image comparison. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L294) | NOT RUN (full corrected-source gate) |
| `M15-U0-07.2` | Create artifact identity validation. | U0, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L297) | NOT RUN (full corrected-source gate) |
| `M15-U1-04.1` | Run roughness/view/light-angle sweep. | U1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L336) | NOT RUN (full corrected-source gate) |
| `M15-U1-04.2` | Run zero/behind-surface finite cases. | U1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L339) | NOT RUN (full corrected-source gate) |
| `M15-U1-05` | Record direct-light fallback behavior for unsupported capability tiers. | U1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L342) | NOT RUN (full corrected-source gate) |
| `M15-U2-S2.1` | Freeze environment input contract. | U2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L350) | Derived from children |
| `M15-U2-S2.2` | Publish, cache and recover environment generations. | U2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L362) | Derived from children |
| `M15-U2-S2.3` | Verify environment consumers and failure behavior. | U2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L378) | Derived from children |
| `M15-U2-04` | Keep local dynamic six-face capture and probe blending in U5; this Unit owns the shared environment input contract. | U2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L394) | NOT RUN (full corrected-source gate) |
| `M15-U2-05.1` | Run D3D12 environment readback. | U2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L398) | NOT RUN (full corrected-source gate) |
| `M15-U2-05.2` | Run Vulkan environment readback. | U2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L401) | NOT RUN (full corrected-source gate) |
| `M15-U2-05.3` | Run OpenGL-subset environment readback. | U2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L404) | NOT RUN (full corrected-source gate) |
| `M15-U3-01.1` | Validate timestamp probe description. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L412) | NOT RUN (full corrected-source gate) |
| `M15-U3-01.2` | Require successful timestamp readback. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L415) | NOT RUN (full corrected-source gate) |
| `M15-U3-02` | Read renderer timestamps on all public view submission paths. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L418) | NOT RUN (full corrected-source gate) |
| `M15-U3-03.1` | Check descriptor update helpers. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L421) | NOT RUN (full corrected-source gate) |
| `M15-U3-03.2` | Check storage update helpers. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L424) | NOT RUN (full corrected-source gate) |
| `M15-U3-03.3` | Check constant update helpers. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L427) | NOT RUN (full corrected-source gate) |
| `M15-U3-04` | Never modify a descriptor set after binding in the same submission. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L430) | NOT RUN (full corrected-source gate) |
| `M15-U3-05.1` | Declare Hi-Z reads/writes. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L433) | NOT RUN (full corrected-source gate) |
| `M15-U3-05.2` | Declare normal/probe reads. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L436) | NOT RUN (full corrected-source gate) |
| `M15-U3-05.3` | Declare history/exposure reads. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L439) | NOT RUN (full corrected-source gate) |
| `M15-U3-06` | Add per-view target generation, completion and reset ownership. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L443) | NOT RUN (full corrected-source gate) |
| `M15-U3-07.1` | Test resize. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L446) | NOT RUN (full corrected-source gate) |
| `M15-U3-07.2` | Test feature toggle. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L449) | NOT RUN (full corrected-source gate) |
| `M15-U3-07.3` | Test allocation failure/retry. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L452) | NOT RUN (full corrected-source gate) |
| `M15-U3-07.4` | Test device epoch. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L455) | NOT RUN (full corrected-source gate) |
| `M15-U3-07.5` | Test shutdown/reinit. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L458) | NOT RUN (full corrected-source gate) |
| `M15-U3-08` | Add asynchronous per-pass query/readback ring and invalid-measurement state. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L461) | NOT RUN (full corrected-source gate) |
| `M15-U3-09.1` | Create pass headers under Passes. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L464) | NOT RUN (full corrected-source gate) |
| `M15-U3-09.2` | Create pass implementations under Passes. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L467) | NOT RUN (full corrected-source gate) |
| `M15-U3-10.1` | Extract GTAOPass. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L470) | NOT RUN (full corrected-source gate) |
| `M15-U3-10.2` | Extract HiZGenerationPass. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L473) | NOT RUN (full corrected-source gate) |
| `M15-U3-10.3` | Extract ScreenSpaceReflectionPass. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L476) | NOT RUN (full corrected-source gate) |
| `M15-U3-10.4` | Extract FroxelFogPass. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L480) | NOT RUN (full corrected-source gate) |
| `M15-U3-10.5` | Extract PostProcessPass. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L484) | NOT RUN (full corrected-source gate) |
| `M15-U3-11.1` | Forward orchestration through RenderPassScheduler. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L487) | NOT RUN (full corrected-source gate) |
| `M15-U3-11.2` | Forward view state through ViewContext. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L490) | NOT RUN (full corrected-source gate) |
| `M15-U3-12` | Remove derivative-flat-normal override from generic ForwardPBR modes. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L505) | NOT RUN (full corrected-source gate) |
| `M15-U3-13` | Produce opaque world-space `ScreenNormal` and declare it in the graph. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L508) | NOT RUN (full corrected-source gate) |
| `M15-U3-14` | Match normal producer with normal/detail-normal decoding and strength. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L511) | NOT RUN (full corrected-source gate) |
| `M15-U3-15.1` | Verify inverse-transpose under nonuniform scale. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L514) | NOT RUN (full corrected-source gate) |
| `M15-U3-15.2` | Verify mirrored-transform handedness. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L517) | NOT RUN (full corrected-source gate) |
| `M15-U3-15.3` | Verify normal-map transform. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L520) | NOT RUN (full corrected-source gate) |
| `M15-U3-16` | Define alpha-cutout/depth/normal coverage and background validity. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L523) | NOT RUN (full corrected-source gate) |
| `M15-U3-17.1` | Unify base color. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L526) | NOT RUN (full corrected-source gate) |
| `M15-U3-17.2` | Unify metallic/roughness. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L529) | NOT RUN (full corrected-source gate) |
| `M15-U3-17.3` | Unify AO/emission. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L532) | NOT RUN (full corrected-source gate) |
| `M15-U3-17.4` | Unify normal/tangent. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L535) | NOT RUN (full corrected-source gate) |
| `M15-U3-17.5` | Unify clearcoat/anisotropy. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L538) | NOT RUN (full corrected-source gate) |
| `M15-U3-17.6` | Unify reflection inputs. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L541) | NOT RUN (full corrected-source gate) |
| `M15-U3-18` | Verify sRGB/linear texture and packed ORM conventions. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L544) | NOT RUN (full corrected-source gate) |
| `M15-U3-19.1` | Round-trip asset to component. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L547) | NOT RUN (full corrected-source gate) |
| `M15-U3-19.2` | Round-trip component to extraction. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L550) | NOT RUN (full corrected-source gate) |
| `M15-U3-19.3` | Round-trip extraction to GPU. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L553) | NOT RUN (full corrected-source gate) |
| `M15-U3-19.4` | Round-trip save/reopen. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L556) | NOT RUN (full corrected-source gate) |
| `M15-U3-20` | Add smooth-sphere normal-field and anti-faceting metric. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L559) | NOT RUN (full corrected-source gate) |
| `M15-U3-21.1` | Unify built-in resolver. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L568) | NOT RUN (full corrected-source gate) |
| `M15-U3-21.2` | Unify Material Graph resolver. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L571) | NOT RUN (full corrected-source gate) |
| `M15-U3-21.3` | Unify Preview resolver. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L575) | NOT RUN (full corrected-source gate) |
| `M15-U3-21.4` | Unify Runtime resolver. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L579) | NOT RUN (full corrected-source gate) |
| `M15-U3-22` | Record explicit unsupported feature masks and fallback diagnostics for graph/custom paths. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L582) | NOT RUN (full corrected-source gate) |
| `M15-U3-23.1` | Compare lights. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L585) | NOT RUN (full corrected-source gate) |
| `M15-U3-23.2` | Compare shadows. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L588) | NOT RUN (full corrected-source gate) |
| `M15-U3-23.3` | Compare IBL. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L592) | NOT RUN (full corrected-source gate) |
| `M15-U3-23.4` | Compare output policy. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L595) | NOT RUN (full corrected-source gate) |
| `M15-U3-24.1` | Declare motion resources. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L601) | NOT RUN (full corrected-source gate) |
| `M15-U3-24.2` | Declare depth resources. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L604) | NOT RUN (full corrected-source gate) |
| `M15-U3-24.3` | Declare history resources. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L607) | NOT RUN (full corrected-source gate) |
| `M15-U3-24.4` | Declare exposure resources. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L610) | NOT RUN (full corrected-source gate) |
| `M15-U3-25.1` | Reset on target generation. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L614) | NOT RUN (full corrected-source gate) |
| `M15-U3-25.2` | Reset on camera cut. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L617) | NOT RUN (full corrected-source gate) |
| `M15-U3-25.3` | Reset on feature toggle. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L620) | NOT RUN (full corrected-source gate) |
| `M15-U3-25.4` | Reset on device epoch. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L623) | NOT RUN (full corrected-source gate) |
| `M15-U3-26.1` | Record timing validity. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L626) | NOT RUN (full corrected-source gate) |
| `M15-U3-26.2` | Record fallback reasons. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L629) | NOT RUN (full corrected-source gate) |
| `M15-U3-26.3` | Record resource generations. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L632) | NOT RUN (full corrected-source gate) |
| `M15-U3-26.4` | Report Unknown invalid measurements. | U3, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L635) | NOT RUN (full corrected-source gate) |
| `M15-U4-01` | Use valid `ScreenNormal` input. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L643) | NOT RUN (full corrected-source gate) |
| `M15-U4-02.1` | Remove whole-scene AO multiplication. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L646) | NOT RUN (full corrected-source gate) |
| `M15-U4-02.2` | Use bounded AO/contact weights. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L649) | NOT RUN (full corrected-source gate) |
| `M15-U4-03.1` | Move AO before lighting. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L652) | NOT RUN (full corrected-source gate) |
| `M15-U4-03.2` | Expose true indirect target if needed. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L656) | NOT RUN (full corrected-source gate) |
| `M15-U4-04.1` | Apply contact to directional contribution. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L659) | NOT RUN (full corrected-source gate) |
| `M15-U4-04.2` | Avoid CSM/local double attenuation. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L662) | NOT RUN (full corrected-source gate) |
| `M15-U4-05.1` | Validate half-resolution sampling. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L665) | NOT RUN (full corrected-source gate) |
| `M15-U4-05.2` | Validate bilateral reconstruction. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L668) | NOT RUN (full corrected-source gate) |
| `M15-U4-05.3` | Validate depth edges. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L671) | NOT RUN (full corrected-source gate) |
| `M15-U4-05.4` | Validate odd resolutions. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L674) | NOT RUN (full corrected-source gate) |
| `M15-U4-06.1` | Test no-sun. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L677) | NOT RUN (full corrected-source gate) |
| `M15-U4-06.2` | Test no-AO. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L680) | NOT RUN (full corrected-source gate) |
| `M15-U4-06.3` | Test no-contact. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L683) | NOT RUN (full corrected-source gate) |
| `M15-U4-06.4` | Test emissive. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L686) | NOT RUN (full corrected-source gate) |
| `M15-U4-06.5` | Test mirror/unoccluded sphere. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L689) | NOT RUN (full corrected-source gate) |
| `M15-U4-07.1` | Test normal-map behavior. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L693) | NOT RUN (full corrected-source gate) |
| `M15-U4-07.2` | Test animated/deformed mesh. | U4, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L696) | NOT RUN (full corrected-source gate) |
| `M15-U5-01` | Use immutable per-level descriptor generations. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L709) | NOT RUN (full corrected-source gate) |
| `M15-U5-02.1` | Check every descriptor update. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L712) | NOT RUN (full corrected-source gate) |
| `M15-U5-02.2` | Check every descriptor bind failure. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L715) | NOT RUN (full corrected-source gate) |
| `M15-U5-03` | Declare all eight levels as SSR reads. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L718) | NOT RUN (full corrected-source gate) |
| `M15-U5-04.1` | Validate target dimensions. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L721) | NOT RUN (full corrected-source gate) |
| `M15-U5-04.2` | Validate non-identical level readback. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L724) | NOT RUN (full corrected-source gate) |
| `M15-U5-05.1` | Validate min reduction reference. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L727) | NOT RUN (full corrected-source gate) |
| `M15-U5-05.2` | Validate 1x1. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L730) | NOT RUN (full corrected-source gate) |
| `M15-U5-05.3` | Validate 3x5. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L733) | NOT RUN (full corrected-source gate) |
| `M15-U5-05.4` | Validate 1919x1079. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L736) | NOT RUN (full corrected-source gate) |
| `M15-U5-06.1` | Freeze depth convention. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L739) | NOT RUN (full corrected-source gate) |
| `M15-U5-06.2` | Define edge policy. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L742) | NOT RUN (full corrected-source gate) |
| `M15-U5-06.3` | Define useful level count. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L745) | NOT RUN (full corrected-source gate) |
| `M15-U5-07.1` | Add per-level visualization. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L748) | NOT RUN (full corrected-source gate) |
| `M15-U5-07.2` | Validate barriers. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L753) | NOT RUN (full corrected-source gate) |
| `M15-U5-08.1` | Allocate capture color targets. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L763) | NOT RUN (full corrected-source gate) |
| `M15-U5-08.2` | Allocate capture depth targets. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L768) | NOT RUN (full corrected-source gate) |
| `M15-U5-09.1` | Render six 90-degree views. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L772) | NOT RUN (full corrected-source gate) |
| `M15-U5-09.2` | Validate directions/up vectors. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L775) | NOT RUN (full corrected-source gate) |
| `M15-U5-10.1` | Disable recursive SSR/probe sampling. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L778) | NOT RUN (full corrected-source gate) |
| `M15-U5-10.2` | Disable TAA history. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L782) | NOT RUN (full corrected-source gate) |
| `M15-U5-10.3` | Disable Editor/UI. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L786) | NOT RUN (full corrected-source gate) |
| `M15-U5-10.4` | Disable capture feedback. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L790) | NOT RUN (full corrected-source gate) |
| `M15-U5-11.1` | Render opaque/cutout scene. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L794) | NOT RUN (full corrected-source gate) |
| `M15-U5-11.2` | Render selected shadows. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L797) | NOT RUN (full corrected-source gate) |
| `M15-U5-12.1` | Copy faces with correct layer offsets. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L801) | NOT RUN (full corrected-source gate) |
| `M15-U5-12.2` | Validate copy transitions. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L804) | NOT RUN (full corrected-source gate) |
| `M15-U5-13.1` | Retain capture resources through completion. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L807) | NOT RUN (full corrected-source gate) |
| `M15-U5-13.2` | Publish capture generation transactionally. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L811) | NOT RUN (full corrected-source gate) |
| `M15-U5-14` | Prove the red reference object appears in the captured cubemap. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L815) | NOT RUN (full corrected-source gate) |
| `M15-U5-15` | Retain last-good generation when a face/copy fails. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L819) | NOT RUN (full corrected-source gate) |
| `M15-U5-16.1` | Allocate mip-capable cubemap. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L825) | NOT RUN (full corrected-source gate) |
| `M15-U5-16.2` | Allocate destination UAV/SRV views. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L828) | NOT RUN (full corrected-source gate) |
| `M15-U5-17.1` | Implement roughness prefilter. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L831) | NOT RUN (full corrected-source gate) |
| `M15-U5-17.2` | Preserve face orientation. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L835) | NOT RUN (full corrected-source gate) |
| `M15-U5-17.3` | Handle seams. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L838) | NOT RUN (full corrected-source gate) |
| `M15-U5-18.1` | Use sharp mirror mip. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L841) | NOT RUN (full corrected-source gate) |
| `M15-U5-18.2` | Use blurred rough-material mips. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L844) | NOT RUN (full corrected-source gate) |
| `M15-U5-19.1` | Validate controlled environment. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L848) | NOT RUN (full corrected-source gate) |
| `M15-U5-19.2` | Validate roughness sweep. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L851) | NOT RUN (full corrected-source gate) |
| `M15-U5-20` | Do not route cubemap data through equirectangular assumptions. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L855) | NOT RUN (full corrected-source gate) |
| `M15-U5-21.1` | Track probe transform. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L875) | NOT RUN (full corrected-source gate) |
| `M15-U5-21.2` | Track scene revision. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L878) | NOT RUN (full corrected-source gate) |
| `M15-U5-21.3` | Track geometry/material. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L881) | NOT RUN (full corrected-source gate) |
| `M15-U5-21.4` | Track light/shadow. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L885) | NOT RUN (full corrected-source gate) |
| `M15-U5-21.5` | Track asset generation. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L889) | NOT RUN (full corrected-source gate) |
| `M15-U5-22` | Support manual and automatic capture. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L892) | NOT RUN (full corrected-source gate) |
| `M15-U5-23.1` | Bound faces/probes per frame. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L895) | NOT RUN (full corrected-source gate) |
| `M15-U5-23.2` | Expose pending diagnostics. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L898) | NOT RUN (full corrected-source gate) |
| `M15-U5-23.3` | Expose stale diagnostics. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L901) | NOT RUN (full corrected-source gate) |
| `M15-U5-23.4` | Expose failed diagnostics. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L904) | NOT RUN (full corrected-source gate) |
| `M15-U5-24` | Retain last-good generation on rebuild failure. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L907) | NOT RUN (full corrected-source gate) |
| `M15-U5-25` | Add capture cache key, memory budget and eviction. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L910) | NOT RUN (full corrected-source gate) |
| `M15-U5-26.1` | Test repeated capture. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L913) | NOT RUN (full corrected-source gate) |
| `M15-U5-26.2` | Test resize. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L917) | NOT RUN (full corrected-source gate) |
| `M15-U5-26.3` | Test device reset. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L920) | NOT RUN (full corrected-source gate) |
| `M15-U5-26.4` | Test scene replacement. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L923) | NOT RUN (full corrected-source gate) |
| `M15-U5-27.1` | Compute box influence. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L940) | NOT RUN (full corrected-source gate) |
| `M15-U5-27.2` | Compute sphere influence. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L943) | NOT RUN (full corrected-source gate) |
| `M15-U5-28` | Blend multiple valid probes without hard seams. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L947) | NOT RUN (full corrected-source gate) |
| `M15-U5-29` | Apply parallax correction per probe before blending. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L951) | NOT RUN (full corrected-source gate) |
| `M15-U5-30.1` | Blend probe with SSR confidence. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L955) | NOT RUN (full corrected-source gate) |
| `M15-U5-30.2` | Blend probe with sky fallback. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L959) | NOT RUN (full corrected-source gate) |
| `M15-U5-30.3` | Enforce one energy policy. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L962) | NOT RUN (full corrected-source gate) |
| `M15-U5-31.1` | Test overlap. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L965) | NOT RUN (full corrected-source gate) |
| `M15-U5-31.2` | Test boundary movement. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L968) | NOT RUN (full corrected-source gate) |
| `M15-U5-31.3` | Test missing probe. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L971) | NOT RUN (full corrected-source gate) |
| `M15-U5-31.4` | Test stale probe. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L974) | NOT RUN (full corrected-source gate) |
| `M15-U5-31.5` | Test SSR miss. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L977) | NOT RUN (full corrected-source gate) |
| `M15-U5-32.1` | Freeze ray/depth projection. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L989) | NOT RUN (full corrected-source gate) |
| `M15-U5-32.2` | Build initial ray and starting mip. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L992) | NOT RUN (full corrected-source gate) |
| `M15-U5-32.3` | Advance current Hi-Z cell. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L995) | NOT RUN (full corrected-source gate) |
| `M15-U5-32.4` | Descend/refine possible hit. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L998) | NOT RUN (full corrected-source gate) |
| `M15-U5-32.5` | Handle bounds/max steps/termination. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1001) | NOT RUN (full corrected-source gate) |
| `M15-U5-32.6` | Produce hit distance/miss/confidence. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1004) | NOT RUN (full corrected-source gate) |
| `M15-U5-32.7` | Run CPU/native traversal readback. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1007) | NOT RUN (full corrected-source gate) |
| `M15-U5-33.1` | Add thickness. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1010) | NOT RUN (full corrected-source gate) |
| `M15-U5-33.2` | Add hit refinement. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1013) | NOT RUN (full corrected-source gate) |
| `M15-U5-33.3` | Add edge/disocclusion rejection. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1016) | NOT RUN (full corrected-source gate) |
| `M15-U5-34.1` | Filter by roughness cone. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1019) | NOT RUN (full corrected-source gate) |
| `M15-U5-34.2` | Filter over HDR color footprint. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1023) | NOT RUN (full corrected-source gate) |
| `M15-U5-35.1` | Pass roughness. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1026) | NOT RUN (full corrected-source gate) |
| `M15-U5-35.2` | Pass metallic/base color. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1030) | NOT RUN (full corrected-source gate) |
| `M15-U5-35.3` | Pass reflection flags. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1033) | NOT RUN (full corrected-source gate) |
| `M15-U5-35.4` | Validate declared resolve bindings. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1037) | NOT RUN (full corrected-source gate) |
| `M15-U5-36.1` | Compute dielectric Fresnel/F0. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1040) | NOT RUN (full corrected-source gate) |
| `M15-U5-36.2` | Compute conductor Fresnel/F0. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1043) | NOT RUN (full corrected-source gate) |
| `M15-U5-37.1` | Replace/blend indirect specular. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1046) | NOT RUN (full corrected-source gate) |
| `M15-U5-37.2` | Prevent duplicate IBL reflection. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1049) | NOT RUN (full corrected-source gate) |
| `M15-U5-38.1` | Blend SSR confidence. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1053) | NOT RUN (full corrected-source gate) |
| `M15-U5-38.2` | Blend local probe influence. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1057) | NOT RUN (full corrected-source gate) |
| `M15-U5-38.3` | Blend sky fallback. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1060) | NOT RUN (full corrected-source gate) |
| `M15-U5-39.1` | Test hit. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1063) | NOT RUN (full corrected-source gate) |
| `M15-U5-39.2` | Test miss. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1066) | NOT RUN (full corrected-source gate) |
| `M15-U5-39.3` | Test moving object. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1069) | NOT RUN (full corrected-source gate) |
| `M15-U5-39.4` | Test roughness sweep. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1072) | NOT RUN (full corrected-source gate) |
| `M15-U5-39.5` | Test gold/chrome/dielectric. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1076) | NOT RUN (full corrected-source gate) |
| `M15-U5-39.6` | Test camera motion. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1079) | NOT RUN (full corrected-source gate) |
| `M15-U5-40` | Add validated LTC transform/amplitude tables or reproducible generation. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1090) | NOT RUN (full corrected-source gate) |
| `M15-U5-41.1` | Implement rectangle emitter. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1093) | NOT RUN (full corrected-source gate) |
| `M15-U5-41.2` | Implement disk emitter. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1096) | NOT RUN (full corrected-source gate) |
| `M15-U5-41.3` | Validate units/orientation. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1099) | NOT RUN (full corrected-source gate) |
| `M15-U5-41.4` | Validate sidedness/range. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1102) | NOT RUN (full corrected-source gate) |
| `M15-U5-42.1` | Integrate diffuse area response. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1105) | NOT RUN (full corrected-source gate) |
| `M15-U5-42.2` | Integrate specular area response. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1108) | NOT RUN (full corrected-source gate) |
| `M15-U5-43` | Define area-light shadow policy separately. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1111) | NOT RUN (full corrected-source gate) |
| `M15-U5-44.1` | Complete component path. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1115) | NOT RUN (full corrected-source gate) |
| `M15-U5-44.2` | Complete extraction path. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1118) | NOT RUN (full corrected-source gate) |
| `M15-U5-44.3` | Complete serialization/runtime path. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1121) | NOT RUN (full corrected-source gate) |
| `M15-U5-44.4` | Complete Inspector path. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1124) | NOT RUN (full corrected-source gate) |
| `M15-U5-45.1` | Compare roughness/view angles. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1128) | NOT RUN (full corrected-source gate) |
| `M15-U5-45.2` | Compare emitter angles. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1132) | NOT RUN (full corrected-source gate) |
| `M15-U5-45.3` | Compare numerical reference. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1135) | NOT RUN (full corrected-source gate) |
| `M15-U5-46.1` | Freeze planar surface contract. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1148) | NOT RUN (full corrected-source gate) |
| `M15-U5-46.2` | Create independent mirrored capture ViewContext. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1151) | NOT RUN (full corrected-source gate) |
| `M15-U5-46.3` | Allocate planar color/depth targets and graph edges. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1154) | NOT RUN (full corrected-source gate) |
| `M15-U5-46.4` | Register a dedicated PlanarReflectionPass. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1157) | NOT RUN (full corrected-source gate) |
| `M15-U5-46.5` | Resolve planar energy and fallback. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1160) | NOT RUN (full corrected-source gate) |
| `M15-U5-46.6` | Validate oblique clipping, edges and self-intersection. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1164) | NOT RUN (full corrected-source gate) |
| `M15-U5-46.7` | Validate invalidation and failure retention. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1167) | NOT RUN (full corrected-source gate) |
| `M15-U5-46.8` | Complete Editor and native evidence. | U5, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1170) | NOT RUN (full corrected-source gate) |
| `M15-U6-01.1` | Allocate froxel resources. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1182) | NOT RUN (full corrected-source gate) |
| `M15-U6-01.2` | Scale froxel quality tiers. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1185) | NOT RUN (full corrected-source gate) |
| `M15-U6-02.1` | Inject density/media. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1188) | NOT RUN (full corrected-source gate) |
| `M15-U6-02.2` | Inject light/shadow visibility. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1191) | NOT RUN (full corrected-source gate) |
| `M15-U6-03.1` | Integrate scattering/extinction. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1195) | NOT RUN (full corrected-source gate) |
| `M15-U6-03.2` | Validate physical units. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1198) | NOT RUN (full corrected-source gate) |
| `M15-U6-04.1` | Add temporal reprojection. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1201) | NOT RUN (full corrected-source gate) |
| `M15-U6-04.2` | Add temporal rejection. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1204) | NOT RUN (full corrected-source gate) |
| `M15-U6-04.3` | Add invalidation. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1207) | NOT RUN (full corrected-source gate) |
| `M15-U6-05.1` | Define transparent/depth interaction. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1210) | NOT RUN (full corrected-source gate) |
| `M15-U6-05.2` | Define no-light behavior. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1213) | NOT RUN (full corrected-source gate) |
| `M15-U6-05.3` | Define zero-density behavior. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1216) | NOT RUN (full corrected-source gate) |
| `M15-U6-06` | Remove invented sun fallback and emit diagnostics. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1219) | NOT RUN (full corrected-source gate) |
| `M15-U6-07.1` | Test wall occlusion. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1222) | NOT RUN (full corrected-source gate) |
| `M15-U6-07.2` | Test shafts. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1225) | NOT RUN (full corrected-source gate) |
| `M15-U6-07.3` | Test camera motion. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1228) | NOT RUN (full corrected-source gate) |
| `M15-U6-07.4` | Test resize. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1231) | NOT RUN (full corrected-source gate) |
| `M15-U6-07.5` | Measure memory. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1234) | NOT RUN (full corrected-source gate) |
| `M15-U6-07.6` | Measure cost. | U6, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1237) | NOT RUN (full corrected-source gate) |
| `M15-U7-01.1` | Choose radiance acquisition. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1247) | NOT RUN (full corrected-source gate) |
| `M15-U7-01.2` | Document acquisition cost/policy. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1250) | NOT RUN (full corrected-source gate) |
| `M15-U7-02` | Implement probe indexing/origin/spacing and bounded allocation. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1253) | NOT RUN (full corrected-source gate) |
| `M15-U7-03.1` | Pack irradiance atlas. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1256) | NOT RUN (full corrected-source gate) |
| `M15-U7-03.2` | Pack distance atlas. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1259) | NOT RUN (full corrected-source gate) |
| `M15-U7-03.3` | Pack variance moments. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1262) | NOT RUN (full corrected-source gate) |
| `M15-U7-04.1` | Implement visibility moments. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1265) | NOT RUN (full corrected-source gate) |
| `M15-U7-04.2` | Implement Chebyshev weighting. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1268) | NOT RUN (full corrected-source gate) |
| `M15-U7-04.3` | Validate bias. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1271) | NOT RUN (full corrected-source gate) |
| `M15-U7-05.1` | Add temporal accumulation. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1274) | NOT RUN (full corrected-source gate) |
| `M15-U7-05.2` | Add staggered updates. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1277) | NOT RUN (full corrected-source gate) |
| `M15-U7-06` | Feed irradiance into diffuse ForwardPBR lighting. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1280) | NOT RUN (full corrected-source gate) |
| `M15-U7-07.1` | Add scene/probe invalidation. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1284) | NOT RUN (full corrected-source gate) |
| `M15-U7-07.2` | Add no-valid-probe fallback. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1287) | NOT RUN (full corrected-source gate) |
| `M15-U7-07.3` | Add memory/update budgets. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1290) | NOT RUN (full corrected-source gate) |
| `M15-U7-08.1` | Test indirect bounce. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1293) | NOT RUN (full corrected-source gate) |
| `M15-U7-08.2` | Test wall leakage. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1296) | NOT RUN (full corrected-source gate) |
| `M15-U7-08.3` | Test grid settings. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1299) | NOT RUN (full corrected-source gate) |
| `M15-U7-08.4` | Test disabled fallback. | U7, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1302) | NOT RUN (full corrected-source gate) |
| `M15-U8-01.1` | Build log-luminance histogram. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1314) | NOT RUN (full corrected-source gate) |
| `M15-U8-01.2` | Reduce histogram globally. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1317) | NOT RUN (full corrected-source gate) |
| `M15-U8-02.1` | Adapt previous exposure. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1320) | NOT RUN (full corrected-source gate) |
| `M15-U8-02.2` | Use real delta time. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1324) | NOT RUN (full corrected-source gate) |
| `M15-U8-02.3` | Keep exposure per-view. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1327) | NOT RUN (full corrected-source gate) |
| `M15-U8-03.1` | Feed exposure to tonemapping. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1331) | NOT RUN (full corrected-source gate) |
| `M15-U8-03.2` | Define first-frame behavior. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1335) | NOT RUN (full corrected-source gate) |
| `M15-U8-03.3` | Define black-frame behavior. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1338) | NOT RUN (full corrected-source gate) |
| `M15-U8-03.4` | Define camera-cut behavior. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1341) | NOT RUN (full corrected-source gate) |
| `M15-U8-04` | Exclude UI/bloom from metering by policy. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1344) | NOT RUN (full corrected-source gate) |
| `M15-U8-05.1` | Test mixed tiles. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1348) | NOT RUN (full corrected-source gate) |
| `M15-U8-05.2` | Test 30 Hz. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1351) | NOT RUN (full corrected-source gate) |
| `M15-U8-05.3` | Test 60 Hz. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1354) | NOT RUN (full corrected-source gate) |
| `M15-U8-05.4` | Test 120 Hz. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1357) | NOT RUN (full corrected-source gate) |
| `M15-U8-06` | Threshold HDR source once. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1363) | NOT RUN (full corrected-source gate) |
| `M15-U8-07.1` | Build six levels. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1366) | NOT RUN (full corrected-source gate) |
| `M15-U8-07.2` | Validate level dimensions. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1369) | NOT RUN (full corrected-source gate) |
| `M15-U8-08.1` | Reconstruct additively. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1372) | NOT RUN (full corrected-source gate) |
| `M15-U8-08.2` | Preserve finer contributions. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1375) | NOT RUN (full corrected-source gate) |
| `M15-U8-09` | Apply intensity/tint once. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1378) | NOT RUN (full corrected-source gate) |
| `M15-U8-10.1` | Test impulse halo. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1381) | NOT RUN (full corrected-source gate) |
| `M15-U8-10.2` | Test gain. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1384) | NOT RUN (full corrected-source gate) |
| `M15-U8-10.3` | Test odd/small resolution. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1387) | NOT RUN (full corrected-source gate) |
| `M15-U8-10.4` | Test HDR/SDR. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1390) | NOT RUN (full corrected-source gate) |
| `M15-U8-11.1` | Generate camera motion vectors. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1396) | NOT RUN (full corrected-source gate) |
| `M15-U8-11.2` | Generate object motion vectors. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1399) | NOT RUN (full corrected-source gate) |
| `M15-U8-11.3` | Apply consistent jitter. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1402) | NOT RUN (full corrected-source gate) |
| `M15-U8-12.1` | Reject disoccluded history. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1405) | NOT RUN (full corrected-source gate) |
| `M15-U8-12.2` | Reject invalid history. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1408) | NOT RUN (full corrected-source gate) |
| `M15-U8-13.1` | Reset on resize. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1411) | NOT RUN (full corrected-source gate) |
| `M15-U8-13.2` | Reset on view switch. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1414) | NOT RUN (full corrected-source gate) |
| `M15-U8-13.3` | Reset on camera cut. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1417) | NOT RUN (full corrected-source gate) |
| `M15-U8-13.4` | Reset on settings/format. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1420) | NOT RUN (full corrected-source gate) |
| `M15-U8-13.5` | Reset on scene generation. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1423) | NOT RUN (full corrected-source gate) |
| `M15-U8-14.1` | Define transparent policy. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1426) | NOT RUN (full corrected-source gate) |
| `M15-U8-14.2` | Define reactive policy. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1429) | NOT RUN (full corrected-source gate) |
| `M15-U8-14.3` | Define unjittered UI policy. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1432) | NOT RUN (full corrected-source gate) |
| `M15-U8-15.1` | Test static shimmer. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1435) | NOT RUN (full corrected-source gate) |
| `M15-U8-15.2` | Test moving object. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1438) | NOT RUN (full corrected-source gate) |
| `M15-U8-15.3` | Test disocclusion. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1441) | NOT RUN (full corrected-source gate) |
| `M15-U8-15.4` | Test resize. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1444) | NOT RUN (full corrected-source gate) |
| `M15-U8-15.5` | Test ghosting. | U8, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1447) | NOT RUN (full corrected-source gate) |
| `M15-U9-01` | Charlie sheen direct/IBL response with energy checks. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1457) | NOT RUN (full corrected-source gate) |
| `M15-U9-02` | Beer–Lambert absorption with documented thickness/path policy. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1460) | NOT RUN (full corrected-source gate) |
| `M15-U9-03` | Cauchy/wavelength dispersion within documented scope. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1463) | NOT RUN (full corrected-source gate) |
| `M15-U9-04.1` | Implement separable diffusion. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1466) | NOT RUN (full corrected-source gate) |
| `M15-U9-04.2` | Reject by depth. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1469) | NOT RUN (full corrected-source gate) |
| `M15-U9-04.3` | Reject by normal/material boundary. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1472) | NOT RUN (full corrected-source gate) |
| `M15-U9-05` | Preserve specular while diffusing intended diffuse data. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1476) | NOT RUN (full corrected-source gate) |
| `M15-U9-06.1` | Complete native asset path. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1479) | NOT RUN (full corrected-source gate) |
| `M15-U9-06.2` | Complete component path. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1482) | NOT RUN (full corrected-source gate) |
| `M15-U9-06.3` | Complete GPU path. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1485) | NOT RUN (full corrected-source gate) |
| `M15-U9-06.4` | Complete Inspector path. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1488) | NOT RUN (full corrected-source gate) |
| `M15-U9-06.5` | Complete Preview path. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1492) | NOT RUN (full corrected-source gate) |
| `M15-U9-06.6` | Complete Runtime path. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1496) | NOT RUN (full corrected-source gate) |
| `M15-U9-07.1` | Extend graph outputs/lowering. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1499) | NOT RUN (full corrected-source gate) |
| `M15-U9-07.2` | Declare unsupported fields explicitly. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1502) | NOT RUN (full corrected-source gate) |
| `M15-U9-08.1` | Test sheen. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1505) | NOT RUN (full corrected-source gate) |
| `M15-U9-08.2` | Test absorption. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1508) | NOT RUN (full corrected-source gate) |
| `M15-U9-08.3` | Test SSS. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1511) | NOT RUN (full corrected-source gate) |
| `M15-U9-08.4` | Test built-in/graph parity. | U9, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1514) | NOT RUN (full corrected-source gate) |
| `M15-U10-01.1` | Add material controls. | U10-A, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1522) | NOT RUN (full corrected-source gate) |
| `M15-U10-01.2` | Add clamps/tooltips. | U10-A, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1526) | NOT RUN (full corrected-source gate) |
| `M15-U10-01.3` | Add defaults. | U10-A, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1529) | NOT RUN (full corrected-source gate) |
| `M15-U10-01.4` | Add capability diagnostics. | U10-A, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1532) | PASS. CTest policy and native/OpenGL RenderService diagnostics |
| `M15-U10-02.1` | Add probe placement/shape. | U10-B1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1535) | NOT RUN (full corrected-source gate) |
| `M15-U10-02.2` | Add capture/scheduling UI. | U10-B1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1538) | NOT RUN (full corrected-source gate) |
| `M15-U10-02.3` | Add stale/failed diagnostics. | U10-B1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1542) | PASS. native RenderService Idle, Ready, Preview isolation, Stale, Retry |
| `M15-U10-03.1` | Match environment controls. | U10-B1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1545) | PASS. both project switches verified by Editor pixels; project and Runtime checks |
| `M15-U10-03.2` | Match exposure/AA controls. | U10-B1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1548) | NOT RUN (full corrected-source gate) |
| `M15-U10-03.3` | Match reflection controls. | U10-B1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1552) | NOT RUN (full corrected-source gate) |
| `M15-U10-03.4` | Match Preview/Runtime policy. | U10-B2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1556) | PASS. Preview policy and native surfaces, reopened project captures; supported omissions diagnosed |
| `M15-U10-03.5` | Unify shared `RHIViewTargetDesc` builder. | U10-A, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1560) | PASS. ViewTargetContract unit and native view-target tests |
| `M15-U10-04` | Complete scene/assembly/runtime codec round trips. | U10-B2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1563) | PASS. RenderUnitTests scene/assembly codecs, MaterialUnitTests and Runtime cooked |
| `M15-U10-05.1` | Add Low preset. | U10-C, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1566) | NOT RUN (full corrected-source gate) |
| `M15-U10-05.2` | Add Medium preset. | U10-C, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1569) | NOT RUN (full corrected-source gate) |
| `M15-U10-05.3` | Add High preset. | U10-C, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1572) | NOT RUN (full corrected-source gate) |
| `M15-U10-05.4` | Add Ultra preset. | U10-C, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1575) | NOT RUN (full corrected-source gate) |
| `M15-U10-05.5` | Record budgets. | U10-C, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1578) | NOT RUN (full corrected-source gate) |
| `M15-U10-06.1` | Diagnose OpenGL fallback. | U10-C, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1581) | PASS. OpenGL RenderService, Preview policy and Runtime parity |
| `M15-U10-06.2` | Diagnose unsupported capability fallback. | U10-C, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1584) | PASS. native RenderService rejection/rollback and no-HDR/MSAA policy fixture |
| `M15-U10-07.1` | Test Editor create/edit. | U10-B2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1587) | NOT RUN (full corrected-source gate) |
| `M15-U10-07.2` | Test save/reopen. | U10-B2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1591) | PASS. Editor reopen replays on both backends, plus scene/assembly codecs |
| `M15-U10-07.3` | Test Runtime parity. | U10-B2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1594) | PASS. Runtime parity on native backends and OpenGL, and native cooked |
| `M15-U10-08.1` | Rebuild Editor. | U10-D1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1604) | NOT RUN (full corrected-source gate) |
| `M15-U10-08.2` | Rebuild Runtime. | U10-D1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1608) | NOT RUN (full corrected-source gate) |
| `M15-U10-08.3` | Rebuild tests. | U10-D1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1611) | NOT RUN (full corrected-source gate) |
| `M15-U10-09.1` | Run D3D12 fixtures. | U10-D1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1614) | NOT RUN (full corrected-source gate) |
| `M15-U10-09.2` | Run Vulkan fixtures. | U10-D1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1617) | NOT RUN (full corrected-source gate) |
| `M15-U10-10.1` | Run OpenGL fixtures. | U10-D1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1620) | NOT RUN (full corrected-source gate) |
| `M15-U10-10.2` | Run unsupported-capability fixtures. | U10-D1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1623) | PASS. capability policy and native fallback/rejection fixtures |
| `M15-U10-11.1` | Inspect smooth sphere. | U10-D1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1626) | PASS. inspected U4D images and matching 1/255 native pair |
| `M15-U10-11.2` | Inspect roughness sweep. | U10-D1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1630) | FAIL. graduated highlights visible; SSR-off and IBL-off exceed frozen max error |
| `M15-U10-11.3` | Inspect red-object reflection. | U10-D1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1634) | PASS. inspected red captures, Planar/SSR/probe comparisons within 4/255; Low variant tracked in 13.2 |
| `M15-U10-12.1` | Run resize/minimize/restore. | U10-D2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1638) | NOT RUN (full corrected-source gate) |
| `M15-U10-12.2` | Run view switch/device reinit. | U10-D2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1641) | NOT RUN (full corrected-source gate) |
| `M15-U10-12.3` | Run 1000-frame soak. | U10-D2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1644) | NOT RUN (full corrected-source gate) |
| `M15-U10-13.1` | Capture parity artifacts. | U10-D1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1647) | PASS. 21 fresh Editor artifact pairs and Runtime and shader comparisons; parity violations tracked in 13.2 |
| `M15-U10-13.2` | Report thresholds. | U10-D1, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1651) | FAIL. 14/21 strict pairs pass; seven failures reproduce in Release vs Release |
| `M15-U10-14.1` | Measure p50/p95/p99/max timings. | U10-D2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1654) | NOT RUN (full corrected-source gate) |
| `M15-U10-14.2` | Measure memory. | U10-D2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1657) | NOT RUN (full corrected-source gate) |
| `M15-U10-14.3` | Record 1080p/1440p workload. | U10-D2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1660) | NOT RUN (full corrected-source gate) |
| `M15-U10-15.1` | Report named lighting passes. | U10-D2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1663) | NOT RUN (full corrected-source gate) |
| `M15-U10-15.2` | Report named GPU/preset. | U10-D2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1667) | NOT RUN (full corrected-source gate) |
| `M15-U10-15.3` | Separate total frame time. | U10-D2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1670) | NOT RUN (full corrected-source gate) |
| `M15-U10-16.1` | Record GPU/driver/OS. | U10-D2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1673) | NOT RUN (full corrected-source gate) |
| `M15-U10-16.2` | Record backend/commit. | U10-D2, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1676) | NOT RUN (full corrected-source gate) |
| `M15-U10-17.1` | Run independent source review. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1679) | Derived from children |
| `M15-U10-17.1.1` | Freeze final review baseline and evidence scope. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1682) | PASS. reviewed source and evidence boundary recorded |
| `M15-U10-17.1.2` | Audit layer boundaries and pass/service ownership. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1686) | PASS. module, service, recording and product caller trace; U11 structural scope recorded |
| `M15-U10-17.1.3` | Audit GPU resource, graph, view and threading contracts. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1690) | NOT RUN (full corrected-source gate) |
| `M15-U10-17.1.4` | Audit material, radiometric and feature-policy consistency. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1694) | NOT RUN (full corrected-source gate) |
| `M15-U10-17.1.5` | Audit every U0-U10 feature and atomic requirement. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1698) | NOT RUN (full corrected-source gate) |
| `M15-U10-17.1.6` | Audit cross-feature integration and fallback. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1702) | NOT RUN (full corrected-source gate) |
| `M15-U10-17.1.7` | Audit stability, visual and performance evidence. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1706) | FAIL. parity violations and unreconciled performance matrix |
| `M15-U10-17.1.8` | Publish consolidated architecture and feature findings. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1710) | NOT RUN (full corrected-source gate) |
| `M15-U10-17.2` | Run correction recheck. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1713) | Derived from children |
| `M15-U10-17.2.1` | Repair and track acceptance findings. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1716) | NOT RUN (full corrected-source gate) |
| `M15-U10-17.2.2` | Independently recheck significant corrections. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1720) | PASS. separate-context correction rechecks, including U9 carry-forward |
| `M15-U10-17.2.3` | Reverify the corrected final integrated baseline. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1724) | NOT RUN (full corrected-source gate) |
| `M15-U10-17.2.4` | Reconcile findings and final acceptance decision. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1728) | FAIL. mandatory strict parity remains open |
| `M15-U10-18.1` | Attach commit to each completed item. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1731) | NOT RUN (full corrected-source gate) |
| `M15-U10-18.2` | Attach evidence to each completed item. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1734) | NOT RUN (full corrected-source gate) |
| `M15-U10-19.1` | Promote PASS features. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1737) | NOT RUN. promotion held at open mandatory gate |
| `M15-U10-19.2` | Keep failed/deferred features out of defaults. | U10-E, [plan](../milestones/MILESTONE_15_LIGHTING_MATERIALS/PLAN.md#L1740) | NOT RUN (full corrected-source gate) |
