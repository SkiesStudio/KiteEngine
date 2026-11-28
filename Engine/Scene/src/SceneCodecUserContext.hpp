#pragma once

#include <string>

namespace Axle {

    struct BuiltinMeshResources;
    class PhysicsScene;

    struct SceneCodecUserContext {
        const BuiltinMeshResources* BuiltinMeshes = nullptr;
        PhysicsScene* Physics = nullptr;
        bool LegacyRigidBodyProducedShape = false;
        std::string* WriteError = nullptr;
    };

    void RegisterSceneComponentCodecs();

} // namespace Axle
