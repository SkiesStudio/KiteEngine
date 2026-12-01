#include <KiteTerrain/TerrainPlugin.hpp>
#include <Kite/Log.hpp>

namespace Kite::Terrain {

    void TerrainPlugin::Init() {
        if (s_Initialized) {
            return;
        }

        s_Initialized = true;
        KITE_INFO("[Plugin: KiteTerrain v{0}] Initialized successfully. (Off-Road Terrain & Sculpting System Plugin)", GetVersion());
    }

    void TerrainPlugin::Shutdown() {
        if (!s_Initialized) {
            return;
        }

        s_Initialized = false;
        KITE_INFO("[Plugin: KiteTerrain] Shutdown complete.");
    }

}
