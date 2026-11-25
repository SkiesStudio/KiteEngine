add_library(AxleScriptTooling STATIC
    src/ScriptCompiler.cpp
)
add_library(Axle::ScriptTooling ALIAS AxleScriptTooling)

target_include_directories(AxleScriptTooling PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(AxleScriptTooling PUBLIC
    Axle::Core
)

if (MSVC)
    target_compile_options(AxleScriptTooling PRIVATE /FS)
endif()
