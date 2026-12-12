#pragma once
#include <cstdint>

namespace Kite {
    // Shared by authored mesh instances and CPU render snapshots.
    enum class HLODParticipationMode : uint8_t { Include, Exclude, ProxyOnly };
}
