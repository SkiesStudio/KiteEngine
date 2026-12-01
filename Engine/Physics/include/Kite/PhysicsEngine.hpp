#pragma once
#include <Kite/Types.hpp>

namespace Kite {

    class PhysicsEngine {
    public:
        static void Init();
        static void Shutdown();

        static bool IsInitialized() { return s_Initialized; }

    private:
        inline static bool s_Initialized = false;
    };

}
