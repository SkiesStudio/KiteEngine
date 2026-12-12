# Open-world authoring and verification

M50 is in development. Use a project copy for authoring trials. See the [plan](../milestones/MILESTONE_50_OPEN_WORLD_CULLING_STREAMING_AND_STATIC_HLOD/PLAN.md) for the remaining release requirements.

## Start with a small world

1. Open the authored scene and choose **View → World Partition**. Enable partitioning and save the scene. The document owns the world UUID. Preserve that identity across revisions of the same world.
2. Start with the 256 m grid. Pick a load radius of at least half a cell and a larger unload radius. The gap prevents repeated eviction at the boundary. Use an active gameplay camera or an enabled streaming source. Set `FollowMainCamera` to false for an independent anchor.
3. Select a mesh and open **Selected mesh**. Layer 0 streams by default, 1 remains loaded, 2 groups small props and 3 identifies landmarks. Custom layers start at 4. Define them in the world document before assigning them. Keep a hierarchy on one layer. Use zero for an unrestricted distance or projected-size limit.
4. Click **Build World Partition & HLOD**. Repeated builds use the derived cache. **Rebuild all** bypasses reuse. Authoring changes made during a build invalidate its result. Cancel prevents publication and lets current work finish. The previous preview stays available.
5. In the map, select a cell and use **Load Selected Region** to pin it. **Load All** pins enabled cells. Uncheck **Pinned** on cells that can be evicted. **Unload Unpinned** turns off source demand. **Preview Streaming** follows the XYZ position in this panel. Release pins before disabling their layer. These controls operate on a separate preview scene.
6. Switch between residency, streaming rings and HLOD products. Blue in the product view means a cell declares a baked proxy. It does not imply a submitted draw. For memory and job status open **View → Profiler & Diagnostics → World Partition**. The preview panel reports CPU reservations and elapsed time for the latest pump.

The map previews the last successful build. Save the complete authoring scene and rebuild after editing. Keep an independent backup when changing identity or moving a district to a different project. Preview files under the project intermediate directory are disposable. A published `world.index` references immutable objects by SHA-256.

## Choose proxy candidates

Start with independent static cube meshes, solid color (`PatternMode: 3`), opaque alpha and `HLODParticipation: Include`. Keep each candidate on a reset-on-unload layer. Use **Exclude** for animated, deforming, scripted or mutable actors. The current Tier 0 baker handles a limited subset of opaque surfaces. Complex materials and hierarchy members retain their detail representation. Do not depend on a higher tier or a fade transition.

The cooker writes a world manifest, one WPAR payload per cell and optional static SHLD products under `worlds/<worldUUID>/`. Terrain HLOD has a separate reader. A valid static proxy needs all three atlas pages. The renderer can replace the set only when the loaded members still match, the view masks agree and GPU uploads are ready. A dropped snapshot cannot advance the switch. The current proxy shares the lifetime of its loaded cell.

## Drive a second source and request a destination

Use the [WorldStream API](../../Engine/Scene/include/Kite/WorldStream.hpp) on the scene owner thread after mounting a partitioned world. The following example assumes tile (2, 2) on layer 0 exists in the manifest. Pick an ID distinct from other source IDs. Store the returned tickets with the caller. Update a source by submitting the same ID again.

```cpp
auto* stream = Kite::WorldStream::Get(scene);
if (!stream || !stream->IsOpen()) return;
auto support = stream->SetSource(Kite::WorldSource{9001, playerPosition});
if (!support) return;
auto destination = stream->RequestDestination({{2, 2}, 0}, 300);
if (!destination) {
    stream->Release(support);
    return;
}
```

Keep the current source active. Poll `stream->Poll(destination)` on subsequent fixed ticks. The host advances streaming in the fixed controls phase. Avoid an extra pump or a blocking loop. A 300-tick timeout equals five simulation seconds at 60 Hz. A ready ticket covers the requested cell and the installed readiness callbacks. Verify destination collision and other gameplay requirements before moving. On success, update source 9001 to the new position and call `stream->Release(destination)`. On failure or cancellation, keep the old position and release the destination. Release the support ticket when the source is no longer needed. For a complete example see the [streaming tests](../../Tests/src/Test_M50WorldPartitionStreaming.cpp).

## Save and migrate

Assign persistent layers to objects that must survive eviction. At an owner-thread mutation boundary call `stream->Save(slotPath, error)` and check its result. Allow in-progress activations to finish first. Use one writer per slot. An interrupted save, generation conflict or write failure requires keeping the last verified generation. On restart mount the matching world and call `stream->Restore(slotPath, error)` before the first streaming request.

Existing scenes can keep partitioning disabled. To migrate, back up the source and save slots, enable partitioning on a copy, rebuild the manifest and cells together, then check source and loaded UUIDs in a fresh process. Keep the old package with its save slots. The current KWS1 loader rejects a different world, schema or manifest revision. An incompatible save needs an explicit conversion or a new slot. Copying a previous cell file into a new package can break its hashes.

## Tune budgets

Profile the busiest boundary and a cold teleport independently. Check the planner's peak reservation, active reads, ready cells and the pump's p99 time. Include time spent activating or retiring groups. A hierarchy must fit in a single mutation batch. At 128 spawns per tick, 3,906 records take at least 31 ticks even without I/O. Split oversized groups, reduce overlapping demand or adjust lead distance, then rerun the same route. Track actual RAM and VRAM separately from planner reservations. The [scorecard](../reviews/M50_OPEN_WORLD_SCORECARD.md) records current limits and results.

## Verify a build

Run the repository watchdog from a configured checkout. Use a new output directory so separate runs remain comparable.

```powershell
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- build/Editor/Release/KiteEditor.exe --verify-world-partition --output build/check-world/editor
python scripts/run_with_watchdog.py --inactivity-timeout 120 --msvc-env -- python scripts/verify_runtime_export.py build/Editor/Release/KiteEditor.exe --configuration Release --cases world_partition --output build/check-world/player
```

The Editor probe writes a trace in `world.csv`. Compare the source UUID and snapshot UUID on the pinned layer, then check the generation after reloading. The export case runs the detached player against its own fixture. For a real project, verify the exported package again using that project's source, pins, layers and save data.

| Diagnostic | First action |
|---|---|
| H001 | Repair the world header, references, ownership or memory budget and recook the scene. |
| H002 | Recook the affected cell together with geometry and all three matching textures. |
| H003 | Inspect oversized groups, promoted roots and excluded materials. Split the group, adjust limits or document why it remains resident. |
| H004 | Check the engine shader directory, production variants, descriptor layout and both prewarmed backend inventories. |
