add_library(KiteCookerLib STATIC
    src/AssetLinter.cpp
    src/CookGraphBuilder.cpp
    src/DerivedCacheStore.cpp
    src/GeometryCooker.cpp
    src/PhysicsShapeCooker.cpp
    src/ProjectCooker.cpp
    src/ShaderPrewarmer.cpp
    src/TextureCooker.cpp
)
add_library(Kite::Cooker ALIAS KiteCookerLib)

target_include_directories(KiteCookerLib PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(KiteCookerLib
    PUBLIC
        Kite::Core
        Kite::Asset
        Kite::Physics
        Kite::Project
    PRIVATE
        Kite::SceneData
        Kite::Animation
        Kite::VFX
        Kite::Plugin
        Kite::RHI
        Kite::Renderer
        Kite::MaterialGraphCompiler
        KiteBCnEncode
)

if(MSVC)
    target_compile_options(KiteCookerLib PRIVATE /FS)
endif()

kite_target_pch(KiteCookerLib CORE)
