add_library(AxleCookerLib STATIC
    src/AssetLinter.cpp
    src/CookGraphBuilder.cpp
    src/DerivedCacheStore.cpp
    src/GeometryCooker.cpp
    src/ProjectCooker.cpp
    src/ShaderPrewarmer.cpp
    src/TextureCooker.cpp
)
add_library(Axle::Cooker ALIAS AxleCookerLib)

target_include_directories(AxleCookerLib PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(AxleCookerLib
    PUBLIC
        Axle::Core
        Axle::Asset
        Axle::Project
    PRIVATE
        Axle::SceneData
        Axle::Animation
        Axle::VFX
        Axle::Plugin
        Axle::RHI
        Axle::Renderer
        Axle::MaterialGraphCompiler
        AxleBCnEncode
)

if(MSVC)
    target_compile_options(AxleCookerLib PRIVATE /FS)
endif()

axle_target_pch(AxleCookerLib CORE)
