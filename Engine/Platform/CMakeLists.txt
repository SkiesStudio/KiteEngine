find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(KITE_DEFAULT_FONT_PATH "${CMAKE_SOURCE_DIR}/Engine/Resources/Fonts/Roboto-Medium.ttf")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${KITE_DEFAULT_FONT_PATH}")
execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_font.py"
            "${KITE_DEFAULT_FONT_PATH}" "${CMAKE_CURRENT_BINARY_DIR}/generated/EmbeddedRobotoFont.hpp"
    RESULT_VARIABLE _kite_embed_font_rc
)
if(NOT _kite_embed_font_rc EQUAL 0)
    message(FATAL_ERROR "Failed to generate EmbeddedRobotoFont.hpp")
endif()

add_library(KitePlatform OBJECT
    src/Application.cpp
    src/LayerStack.cpp
    src/Window.cpp
    src/Input.cpp
    src/InputActionMap.cpp
    src/FontRasterizer.cpp
    src/PlatformUtils.cpp
)
add_library(Kite::Platform ALIAS KitePlatform)

target_include_directories(KitePlatform PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    ${CMAKE_SOURCE_DIR}/ThirdParty/glfw/include
)
target_include_directories(KitePlatform PRIVATE
    ${CMAKE_SOURCE_DIR}/ThirdParty/stb
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
)

target_link_libraries(KitePlatform
    PUBLIC 
        Kite::Core
    PRIVATE 
        glfw
)

if (WIN32)
    target_link_libraries(KitePlatform PRIVATE comdlg32 gdi32)
endif()

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KitePlatform PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
