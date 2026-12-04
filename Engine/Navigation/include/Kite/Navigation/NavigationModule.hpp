#pragma once
#include <Kite/Export.hpp>

#include <cstdint>

namespace Kite::Navigation {

    KITE_API const char* GetNavigationRecastVersionTag() noexcept;
    KITE_API uint32_t GetNavigationPolyRefBits() noexcept;

} // namespace Kite::Navigation
