#pragma once
#include <Kite/PluginSDK.hpp>
#include <cstdint>

namespace KiteTerrainEditor {

struct TerrainLayerPanel {
    static void Draw(const Kite::SDK::EditorServices* editor,
                     const Kite::SDK::EditorViewportToolService* viewportTools,
                     std::uint64_t owner,
                     Kite::SDK::EntityRef entity,
                     void* terrainComp);

    static void DrawInPanel(const Kite::SDK::EditorPanelService* panels,
                            std::uint64_t owner,
                            void* terrainComp);
};

} // namespace KiteTerrainEditor
