# ==============================================================================
# KiteEditorUI Static Library (Editor Tooling UI via Dear ImGui - Level 5)
# ==============================================================================
if(NOT KITE_BUILD_EDITOR)
    return()
endif()
add_library(KiteEditorUI STATIC
    src/ImGuiLayer.cpp
    src/ImGuiDrawDataSnapshot.cpp
    src/EditorTheme.cpp
    src/EditorIconAtlas.cpp
    src/EditorWidgets.cpp
    src/EditorAssetSpawnHelper.cpp
    src/PerformanceOverlayWidget.cpp
    src/ProfilerPanel.cpp
    src/NavMeshBakerPanel.cpp
    src/ConsolePanel.cpp
    src/SceneHierarchyPanel.cpp
    src/InspectorWindow.cpp
    src/EntityInspector.cpp
    src/ReflectedPropertyDrawer.cpp
    src/CustomComponentInspectors_Rendering.cpp
    src/CustomComponentInspectors_Atmosphere.cpp
    src/CustomComponentInspectors_PhysicsAudio.cpp
    src/CustomComponentInspectors_Gameplay.cpp
    src/AssetInspector.cpp
    src/ContentBrowserPanel.cpp
    src/ContentBrowserCards.cpp
    src/ContentBrowserActions.cpp
    src/AssetThumbnailManager.cpp
    src/MaterialPreviewEnvironment.cpp
    src/AssetPreviewPanel.cpp
    src/AssetPreviewPanel_Render.cpp
    src/PrefabStudioPanel.cpp
    src/VFXEditorPanel.cpp
    src/VFXEditorPanel_Viewport.cpp
    src/VFXEditorPanel_Inspector.cpp
    src/VFXEditorPanel_NodeGraph.cpp
    src/CurveEditorWidget.cpp
    src/NodeCanvasWidget.cpp
    src/MaterialGraphStudioPanel.cpp
    src/MaterialGraphStudioPanel_GraphInspector.cpp
    src/MaterialGraphStudioPanel_Viewport.cpp
    src/MaterialInstanceEditorPanel.cpp
    src/AnimationStudioPanel.cpp
    src/AnimationStudioState.cpp
    src/AnimationStudioPreview.cpp
    src/AnimationRigView.cpp
    src/AnimationClipEditing.cpp
    src/AnimationClipTimeline.cpp
    src/AnimationControllerModel.cpp
    src/AnimationControllerGraphView.cpp
    src/AnimationRetargetView.cpp
    src/AnimationStudioM38Tools.cpp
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
    ${CMAKE_SOURCE_DIR}/ThirdParty/ImGuizmo/src/ImGuizmo.cpp
)
add_library(Kite::EditorUI ALIAS KiteEditorUI)

target_include_directories(KiteEditorUI PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/imgui>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/ImGuizmo/src>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/glm>
)
target_include_directories(KiteEditorUI PRIVATE
    ${CMAKE_SOURCE_DIR}/ThirdParty/nanosvg
)

target_link_libraries(KiteEditorUI
    PUBLIC
        Kite::Engine
    PRIVATE
        glfw
)

if (MSVC)
    target_compile_options(KiteEditorUI PRIVATE /bigobj /FS)
endif()

if (WIN32)
    target_sources(KiteEditorUI PRIVATE
        ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_dx12.cpp
    )
    target_link_libraries(KiteEditorUI PRIVATE
        d3d12
        dxgi
        d3dcompiler
    )
    target_compile_definitions(KiteEditorUI PUBLIC KITE_HAS_D3D12=1)
endif()

find_package(Vulkan QUIET)
if (Vulkan_FOUND)
    target_sources(KiteEditorUI PRIVATE
        ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_vulkan.cpp
    )
    target_link_libraries(KiteEditorUI PRIVATE Vulkan::Vulkan)
    target_include_directories(KiteEditorUI PUBLIC ${Vulkan_INCLUDE_DIRS})
    target_compile_definitions(KiteEditorUI PUBLIC KITE_HAS_VULKAN=1)
elseif (FETCHCONTENT_SOURCE_DIR_VULKAN_HEADERS OR vulkan_headers_SOURCE_DIR OR EXISTS "${CMAKE_BINARY_DIR}/_deps/vulkan_headers-src/include")
    if (FETCHCONTENT_SOURCE_DIR_VULKAN_HEADERS)
        set(VK_HEADERS_DIR "${FETCHCONTENT_SOURCE_DIR_VULKAN_HEADERS}/include")
    elseif (vulkan_headers_SOURCE_DIR)
        set(VK_HEADERS_DIR "${vulkan_headers_SOURCE_DIR}/include")
    else()
        set(VK_HEADERS_DIR "${CMAKE_BINARY_DIR}/_deps/vulkan_headers-src/include")
    endif()
    target_include_directories(KiteEditorUI PUBLIC ${VK_HEADERS_DIR})
    target_sources(KiteEditorUI PRIVATE
        ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_vulkan.cpp
    )
    target_compile_definitions(KiteEditorUI PUBLIC 
        KITE_HAS_VULKAN=1 
        IMGUI_IMPL_VULKAN_NO_PROTOTYPES=1
        VK_NO_PROTOTYPES=1
    )
    if (WIN32)
        target_compile_definitions(KiteEditorUI PUBLIC VK_USE_PLATFORM_WIN32_KHR=1)
    endif()
endif()

set_source_files_properties(
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui_draw.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui_tables.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui_widgets.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/imgui_demo.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_glfw.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_dx12.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/imgui/backends/imgui_impl_vulkan.cpp
    ${CMAKE_SOURCE_DIR}/ThirdParty/ImGuizmo/src/ImGuizmo.cpp
    PROPERTIES SKIP_PRECOMPILE_HEADERS ON
)
kite_target_pch(KiteEditorUI SCENE)
