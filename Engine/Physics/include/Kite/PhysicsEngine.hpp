#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>

namespace Kite {

    class PhysicsEngine {
    public:
        KITE_API static void Init();
        KITE_API static void Shutdown();

        KITE_API static bool IsInitialized();

    private:
        static bool s_Initialized;
    };

}
