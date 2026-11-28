#include <Axle/ComponentCodec.hpp>
#include "SceneCodecUserContext.hpp"

namespace Axle {

    void RegisterRuntimeComponentCodecs() {
        static bool registered = false;
        if (registered) return;
        registered = true;
        RegisterSceneComponentCodecs();
    }

}
