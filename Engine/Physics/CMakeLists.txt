add_library(KitePhysics OBJECT
    src/PhysicsEngine.cpp
    src/PhysicsMaterial.cpp
    src/KiteJoltMaterial.cpp
    src/PhysicsShapeSerializer.cpp
    src/PhysicsScene.cpp
    src/PhysicsRagdoll.cpp
    src/JobSystemEnkiTS.cpp
    src/CharacterController.cpp
)
add_library(Kite::Physics ALIAS KitePhysics)

target_include_directories(KitePhysics PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(KitePhysics
    PUBLIC
        Kite::Core
        Jolt
)

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KitePhysics PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
