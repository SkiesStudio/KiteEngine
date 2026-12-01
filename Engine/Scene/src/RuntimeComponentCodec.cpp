#include <Kite/ComponentCodec.hpp>
#include "SceneCodecUserContext.hpp"

namespace Kite {

    void RegisterRuntimeComponentCodecs() {
        static bool registered = false;
        if (registered) return;
        registered = true;
        RegisterSceneComponentCodecs();
    }

}
