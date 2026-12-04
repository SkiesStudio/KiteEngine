#pragma once
#include <KiteTerrainEditor/TerrainBrushes.hpp>

namespace KiteTerrainEditor {

struct TerrainAutoSplat {
    // Evaluates local/world height and central-difference slope degrees per splat texel,
    // scores each active layer against [HeightMin, HeightMax] & [SlopeMinDeg, SlopeMaxDeg],
    // normalizes weights to exact sum-to-255, records deduplicated undo deltas, and commits
    // splat + material updates via kite_terrain_commit_bounds.
    static bool GenerateFromHeightAndSlope(void* terrainComp, TerrainStrokeDelta& outDelta);
};

} // namespace KiteTerrainEditor
