#pragma once

#include <string>

namespace Kite {

    class PhysicsScene;

    struct SceneCodecUserContext {
        PhysicsScene* Physics = nullptr;
        bool LegacyRigidBodyProducedShape = false;
        std::string* WriteError = nullptr;
    };

    void RegisterSceneComponentCodecs();

} // namespace Kite
