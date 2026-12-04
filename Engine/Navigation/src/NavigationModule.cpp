#include <Kite/Navigation/NavigationModule.hpp>

#include <DetourNavMesh.h>
#include <Recast.h>

namespace Kite::Navigation {

    static_assert(sizeof(dtPolyRef) == 8, "Kite::Navigation requires 64-bit dtPolyRef (DT_POLYREF64=1)");
    static_assert(sizeof(dtTileRef) == 8, "Kite::Navigation requires 64-bit dtTileRef (DT_POLYREF64=1)");

    const char* GetNavigationRecastVersionTag() noexcept {
        return "recastnavigation-v1.6.0-polyref64";
    }

    uint32_t GetNavigationPolyRefBits() noexcept {
        return static_cast<uint32_t>(sizeof(dtPolyRef) * 8u);
    }

} // namespace Kite::Navigation
