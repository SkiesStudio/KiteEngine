add_library(KiteScriptTooling STATIC
    src/ScriptCompiler.cpp
)
add_library(Kite::ScriptTooling ALIAS KiteScriptTooling)

target_include_directories(KiteScriptTooling PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(KiteScriptTooling PUBLIC
    Kite::Engine
)

if (MSVC)
    target_compile_options(KiteScriptTooling PRIVATE /FS)
endif()
