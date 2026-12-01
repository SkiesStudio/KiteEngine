add_library(KiteMaterialGraphCompiler STATIC
    src/MaterialGraphProgram.cpp
    src/MaterialGraphLayout.cpp
)
add_library(Kite::MaterialGraphCompiler ALIAS KiteMaterialGraphCompiler)

target_include_directories(KiteMaterialGraphCompiler PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(KiteMaterialGraphCompiler
    PUBLIC
        Kite::Core
        Kite::Asset
        Kite::Renderer
        Kite::RHI
)

if (MSVC)
    target_compile_options(KiteMaterialGraphCompiler PRIVATE /FS /bigobj)
endif()

kite_target_pch(KiteMaterialGraphCompiler CORE)
