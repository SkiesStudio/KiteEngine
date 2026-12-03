#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>

namespace Kite {

    class PhysicsEngine {
    public:
        KITE_API static void Init();
        KITE_API static void Shutdown();

        static bool IsInitialized() { return s_Initialized; }

    private:
        inline static bool s_Initialized = false;
    };

}
