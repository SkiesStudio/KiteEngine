#pragma once
#include <Kite/PluginSDK.hpp>
#include <cstdint>

namespace KiteTerrainEditor {

struct TerrainLayerPanel {
    static bool PushSnapshotUndo(const Kite::SDK::RuntimeServices* runtime,
                                 const Kite::SDK::EditorViewportToolService* viewportTools,
                                 std::uint64_t owner,
                                 Kite::SDK::EntityRef entity,
                                 const char* label,
                                 void* beforeSnap,
                                 void* afterSnap);

    static std::uint32_t FlushPendingErosionUndo(const Kite::SDK::RuntimeServices* runtime,
                                                 const Kite::SDK::EditorViewportToolService* viewportTools,
                                                 std::uint64_t owner,
                                                 Kite::SDK::EntityRef entity,
                                                 void* terrainComp);

    static void Draw(const Kite::SDK::EditorServices* editor,
                     const Kite::SDK::RuntimeServices* runtime,
                     const Kite::SDK::EditorViewportToolService* viewportTools,
                     std::uint64_t owner,
                     Kite::SDK::EntityRef entity,
                     void* terrainComp);

    static void DrawInPanel(const Kite::SDK::EditorPanelService* panels,
                            const Kite::SDK::RuntimeServices* runtime,
                            const Kite::SDK::EditorViewportToolService* viewportTools,
                            std::uint64_t owner,
                            Kite::SDK::EntityRef entity,
                            void* terrainComp);
};

} // namespace KiteTerrainEditor
