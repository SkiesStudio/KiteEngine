#pragma once
#include <Kite/Export.hpp>

namespace Kite {

    /**
     * @brief Registers all L0-L4 core engine singletons in EngineSubsystemRegistry
     *        in deterministic dependency order (safe to call idempotently).
     */
    KITE_API void RegisterCoreEngineSubsystems();

} // namespace Kite
