#pragma once

#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/Log.hpp>

#include <algorithm>
#include <cstring>


namespace Kite::Detail {

        inline uint32_t FloatAsUIntBits(float value) {
            uint32_t bits = 0u;
            std::memcpy(&bits, &value, sizeof(bits));
            return bits;
        }

} // namespace Kite::Detail
