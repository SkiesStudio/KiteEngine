# Graphics consumers of Physics; the simulation target has no dependency on this adapter.
add_library(KitePhysicsDebug OBJECT
    src/RHIPhysicsDebugRenderer.cpp
)
add_library(Kite::PhysicsDebug ALIAS KitePhysicsDebug)
target_include_directories(KitePhysicsDebug PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(KitePhysicsDebug PUBLIC
    Kite::Physics
    Kite::Renderer
    Kite::RHI
)

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KitePhysicsDebug PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
