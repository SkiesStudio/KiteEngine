# M50 release review

**12 December 2026 · HOLD · candidate `2c5c2934`**

The first 30 planned changes have implementation records. Eight of the sixteen checkpoints are marked complete in the [plan](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/PLAN.md). Steps 31 and 32 remain open. The candidate failed all six traversal timing tests. The full regression sequence and the reviewed Editor walkthrough remain incomplete. No 10/10 score is awarded.

The [user guide](../guides/OPEN_WORLD_GUIDE.md) describes the supported Tier 0 workflow. Use a project copy. Keep the previous world package and matching save generation available.

## What ran

| Scope | Result | Record |
|---|---|---|
| M50 Debug and Release on `2c5c2934` | PASS | Per configuration, seven CPU cases and four serial GPU cases passed. Suites B and D ran on D3D12 and Vulkan. See the [test inventory, commands and hashes](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/integration.json). |
| M43 and architecture on `2c5c2934` | PASS | The Debug world partition and grid regression passed. The architecture checker scanned 1,373 files and 37 CMake files. |
| Editor automation on `2c5c2934` | PASS | Release verified a two-cell preview, cancellation, cache use, undo and headless parity. [World trace](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/editor.csv) matched step 30 byte for byte. |
| Strict VFS on `7b1100ff` and `2c5c2934` | PASS | All 12 [step 30 outcomes](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/packaged-player.json) and all 12 [candidate outcomes](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/integration.json) matched expectations. Two backends switched from two detailed members to one proxy and back. The player saved after 400 visits and restored in another process for 400 more. |
| Traversal on `2c5c2934` | FAIL | [Six new trials](M50_OPEN_WORLD_SCORECARD.md) exceeded both frame limits and the streaming p99 limit. The earlier six on `c6523b29` failed the same three limits. |
| M26 on `2c5c2934` | FAIL | Both Debug CTest processes returned success. `KiteM26ContractAndPolicyTests` logged a D3D12 queue submission failure with `0x887A0005` and device loss after warmup frame 0. This violates the zero-error rule. |
| Full integration matrix on `2c5c2934` | NOT RUN | The complete CPU and GPU label sets and six export cases have no successful same-revision run. The parallel M51 checkout has not been merged or verified here. |
| Interactive Editor walkthrough | NOT RUN | A reviewed capture of the [specified authoring sequence](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/PLAN.md#editor-walkthrough) is missing. |

The new export prewarmed 839 shaders with zero cache misses. Both packages were 36,609,655 bytes. The package hashes differ. The only changed entry out of 998 was `Project.kiteproj`. Its frozen source changed only in the `RuntimeSnapshot` field. All 31 world entries matched, including offsets and hashes. Both 43,137-byte journals had the same SHA-256. The damaged atlas, corrupt cell and missing package all produced the expected nonzero exits.

### Why the previous full run does not qualify

The first Debug build failed to link the existing M49 CPU scorecard. Commit `54f309b4` added its missing source to the test target. The next Debug build and all 89 CPU cases passed. The GPU run completed five of 88 cases before interruption during the sixth. Four returned success, including the same D3D12 device loss. The Vulkan M26 raster comparison failed at 1.268224 ms for SW_Buf64 versus 1.209472 ms for HW. Its isolated retry passed. A subsequent M50-only run passed all four GPU cases. Release M50 passed all eleven cases before the hierarchy change.

The hierarchy change required fresh verification. Results from separate revisions cannot be combined into a release pass. The updated [release function](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/PLAN.md#commands-to-support-during-implementation) now rejects logged graphics failures on exit 0 and preserves all six completed timing samples when a budget fails. Replaying clean and failing logs verified those decisions. The GPU fault recurred on the candidate. Its cause remains undetermined.

## Canonical requirements

The table covers the [twelve requirements](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/PLAN.md#3-requirement-traceability). PASS refers to the named checks. NOT RUN indicates at least one required scenario lacks evidence on the candidate. Historical runs and smaller fixtures are identified where useful.

| Requirement | Result | Evidence or missing check |
|---|---|---|
| C50-01 · Metadata and codecs | PASS | A and C covered legacy defaults, world settings and document round trips. |
| C50-02 · Grid parity and scratch | PASS | A covered per-view reference fixtures and dense, sparse and large 100K layouts. D recorded zero grid scratch fallbacks in the six new trials. |
| C50-03 · Conservative thresholds | PASS | A and B covered LWC, off-axis and threshold fixtures and counters. |
| C50-04 · GPU instance stream | PASS | B exercised full and delta uploads, indirect culling, capacity and backend parity cases. |
| C50-05 · Selection and recovery | NOT RUN | B passed its selection and recovery cases. Full district shadow and probe reference masks are outstanding. |
| C50-06 · Counters and transitions | NOT RUN | B and D covered delayed counters and rejected snapshots. Coverage across all production consumers remains unverified. |
| C50-07 · Bounded activation | FAIL | The new child-first hierarchy test passed. Every measured run exceeded the 2 ms pump p99 ceiling. |
| C50-08 · Live systems and persistence | NOT RUN | C covered sources, layers and journal operations. Actual plugin unload, vehicle crossing and reviewed Play isolation remain open. |
| C50-09 · Ownership and packaging | NOT RUN | The grid and package fixtures cover deterministic ownership. Production dependency closure and required plugin providers remain open. |
| C50-10 · Static HLOD | NOT RUN | Tier 0 fixtures passed. Mixed-district appearance, geometry error and invalidation coverage are incomplete. |
| C50-11 · Coverage and editing | NOT RUN | D and the Editor probe passed. Complete detail readiness, independent far-field loading and human review remain open. |
| C50-12 · Integrated release | FAIL | Timings and GPU reliability failed. The complete release sequence remains open. |

## Release gates

These are the [ten acceptance gates](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/PLAN.md#release-decision). Missing evidence earns no point. Individual fixture passes do not certify an entire gate.

| Gate | Result | What still prevents acceptance |
|---|---|---|
| 01 · Compatibility | NOT RUN | Repeated matched opt-out captures, including the 2% CPU and GPU cost check. |
| 02 · Visibility | NOT RUN | Independent full-scene ID comparisons for shadow, probe and auxiliary views. |
| 03 · GPU geometry | NOT RUN | Reproduce the [Wave 1 visibility evidence](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave1/visibility.zip) on the candidate with production frame and shadow traces. |
| 04 · Streaming | FAIL | Pump p99 was 2.53–2.88 ms against 2 ms. The route also lacks per-destination safety deadlines. |
| 05 · Simulation | NOT RUN | Complete collision, navigation, audio, script and plugin receipts under multi-source eviction and failure. |
| 06 · Persistence | NOT RUN | World revision migration and independent production state inventories beyond the fixed grid. |
| 07 · Cooking and export | NOT RUN | Full export matrix and production dependency/invalidation audit on one revision. |
| 08 · Visual continuity | NOT RUN | Mixed district, cross-API PSNR, projected error and per-frame ownership under delayed uploads. |
| 09 · Authoring | NOT RUN | Human review of edits, Save As, undo, cancellation, diagnostics and Play exit. |
| 10 · Performance and reliability | FAIL | Frame p95 was 28.49–31.54 ms against 16.67 ms. Frame p99 was 31.71–36.13 ms against 25 ms. Device loss, the full memory ledger and integrated regressions remain open. |

## Evidence and next verification

1. Reproduce and diagnose the D3D12 device loss independently. Check the render result and RHI log before accepting the M26 warmup sequence. The breadcrumb identified an active fog pass. It does not establish the cause.
2. Profile high-speed extraction and revisit uploads alongside the stream pump and fixed simulation tick. Compare ready cell counts and rendered contributors. Retain every slow frame. The [new archive](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/traversal-local.zip) and [baseline archive](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/traversal.zip) contain frame CSVs, cell hash lists, manifests and trial summaries. The [new run manifest](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/traversal-local.json) records the tested binaries and comparison.
3. Fill the missing production and authoring cases, then run the complete release sequence on one frozen candidate. Archive the reviewed capture, image comparisons, memory ledger and before/after source lengths. The [implementation log](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/IMPLEMENTATION_LOG.md) and [step receipts](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/evidence/wave3/verification.json) identify the earlier verified scopes. Tier 1, dither and second-vendor hardware remain optional and untested.
