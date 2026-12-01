# ==============================================================================
# KiteUI2D Static Library (Decoupled In-Game UI Subsystem)
# ==============================================================================
add_library(KiteUI2D STATIC
    src/UI2D/UITypes.cpp
    src/UI2D/UICanvasMapping.cpp
    src/UI2D/RectTransform.cpp
    src/UI2D/UILayoutEngine.cpp
    src/UI2D/Canvas2D.cpp
    src/UI2D/UIFont.cpp
    src/UI2D/UINode.cpp
    src/UI2D/UIDocumentDef.cpp
    src/UI2D/UIInstance.cpp
    src/UI2D/UICanvasSession.cpp
    src/UI2D/UIDocument.cpp
    src/UI2D/UIParser.cpp
)
add_library(Kite::UI2D ALIAS KiteUI2D)
target_include_directories(KiteUI2D PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/glm>
)

target_link_libraries(KiteUI2D
    PUBLIC
        Kite::Core
        Kite::Platform
        Kite::Renderer
        Kite::RHI
)
kite_target_pch(KiteUI2D CORE)

# ==============================================================================
# KiteUI Static Library (Editor Tooling UI via Dear ImGui)
# ==============================================================================
if(NOT KITE_BUILD_EDITOR)
    return()
endif()
add_library(KiteUI STATIC
    src/ImGuiLayer.cpp
    src/EditorTheme.cpp
    src/EditorWidgets.cpp
    src/DebugPanel.cpp
    src/ConsolePanel.cpp
    src/SceneHierarchyPanel.cpp
    src/EntityInspector.cpp
    src/AssetInspector.cpp
    src/ContentBrowserPanel.cpp
    src/AssetThumbnailManager.cpp
    src/AssetPreviewPanel.cpp
    src/PrefabStudioPanel.cpp
    src/VFXEditorPanel.cpp
    src/CurveEditorWidget.cpp
    src/NodeCanvasWidget.cpp
    src/MaterialGraphStudioPanel.cpp
    src/AnimationStudioPanel.cpp
    src/RHIViewportDescriptor.cpp
    src/RectTransformGizmo.cpp
    src/UIPalettePanel.cpp
    src/UICanvasDesignerPanel.cpp
    src/HLSLStudioPanel.cpp
    src/CustomShaderPicker.cpp
    src/MaterialInspectorControls.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui_draw.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui_tables.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui_widgets.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui_demo.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_glfw.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_opengl3.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/ImGuizmo/src/ImGuizmo.cpp
)
add_library(Kite::UI ALIAS KiteUI)

target_include_directories(KiteUI PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/imgui>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/ImGuizmo/src>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/glm>
)

target_link_libraries(KiteUI
    PUBLIC
        Kite::UI2D
        Kite::Core
        Kite::Platform
        Kite::Renderer
        Kite::Asset
        Kite::Animation
        Kite::Physics
        Kite::Scene
        Kite::SceneRendering
        Kite::Audio
        Kite::VFX
        Kite::RHI
    PRIVATE
        glfw
        glad
)

if (MSVC)
    target_compile_options(KiteUI PRIVATE /bigobj /FS)
endif()

if (WIN32)
    target_sources(KiteUI PRIVATE
        ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_dx12.cpp
    )
    target_link_libraries(KiteUI PRIVATE
        d3d12
        dxgi
        d3dcompiler
    )
    target_compile_definitions(KiteUI PUBLIC KITE_HAS_D3D12=1)
endif()

find_package(Vulkan QUIET)
if (Vulkan_FOUND)
    target_sources(KiteUI PRIVATE
        ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_vulkan.cpp
    )
    target_link_libraries(KiteUI PRIVATE Vulkan::Vulkan)
    target_include_directories(KiteUI PUBLIC ${Vulkan_INCLUDE_DIRS})
    target_compile_definitions(KiteUI PUBLIC KITE_HAS_VULKAN=1)
elseif (FETCHCONTENT_SOURCE_DIR_VULKAN_HEADERS OR vulkan_headers_SOURCE_DIR OR EXISTS "${CMAKE_BINARY_DIR}/_deps/vulkan_headers-src/include")
    if (FETCHCONTENT_SOURCE_DIR_VULKAN_HEADERS)
        set(VK_HEADERS_DIR "${FETCHCONTENT_SOURCE_DIR_VULKAN_HEADERS}/include")
    elseif (vulkan_headers_SOURCE_DIR)
        set(VK_HEADERS_DIR "${vulkan_headers_SOURCE_DIR}/include")
    else()
        set(VK_HEADERS_DIR "${CMAKE_BINARY_DIR}/_deps/vulkan_headers-src/include")
    endif()
    target_include_directories(KiteUI PUBLIC ${VK_HEADERS_DIR})
    target_sources(KiteUI PRIVATE
        ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_vulkan.cpp
    )
    target_compile_definitions(KiteUI PUBLIC 
        KITE_HAS_VULKAN=1 
        IMGUI_IMPL_VULKAN_NO_PROTOTYPES=1
        VK_NO_PROTOTYPES=1
    )
    if (WIN32)
        target_compile_definitions(KiteUI PUBLIC VK_USE_PLATFORM_WIN32_KHR=1)
    endif()
endif()

set_source_files_properties(
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui_draw.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui_tables.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui_widgets.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui_demo.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_glfw.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_opengl3.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_dx12.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_vulkan.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/ImGuizmo/src/ImGuizmo.cpp
    PROPERTIES SKIP_PRECOMPILE_HEADERS ON
)
kite_target_pch(KiteUI SCENE)
