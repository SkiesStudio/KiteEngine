add_library(AxleMaterialGraphCompiler STATIC
    src/MaterialGraphProgram.cpp
    src/MaterialGraphLayout.cpp
)
add_library(Axle::MaterialGraphCompiler ALIAS AxleMaterialGraphCompiler)

target_include_directories(AxleMaterialGraphCompiler PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(AxleMaterialGraphCompiler
    PUBLIC
        Axle::Core
        Axle::Asset
        Axle::Renderer
        Axle::RHI
)

if (MSVC)
    target_compile_options(AxleMaterialGraphCompiler PRIVATE /FS /bigobj)
endif()

axle_target_pch(AxleMaterialGraphCompiler CORE)
