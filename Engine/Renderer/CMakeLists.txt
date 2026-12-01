foreach(stage VERTEX FRAGMENT)
    if(stage STREQUAL "VERTEX")
        set(ext vert)
    else()
        set(ext frag)
    endif()
    set(source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/Checkerboard.${ext}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(READ "${source}" KITE_SCENE_${stage})
    # MSVC caps one string token; concatenate canonical source one line per token.
    string(REPLACE "\n" "\n)KITESCENE\"\nR\"KITESCENE(" KITE_SCENE_${stage} "${KITE_SCENE_${stage}}")
endforeach()
configure_file(src/SceneShaderSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/SceneShaderSource.hpp" @ONLY)

foreach(stage HLSL VERTEX FRAGMENT)
    if(stage STREQUAL "HLSL")
        set(ext hlsl)
    elseif(stage STREQUAL "VERTEX")
        set(ext vert)
    else()
        set(ext frag)
    endif()
    set(source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/Canvas2D.${ext}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(READ "${source}" KITE_CANVAS_${stage})
endforeach()
configure_file(src/CanvasShaderSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/CanvasShaderSource.hpp" @ONLY)

set(material_occlusion_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/Occlusion.hlsli")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${material_occlusion_source}")
file(READ "${material_occlusion_source}" KITE_MATERIAL_OCCLUSION)
set(material_reflection_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ReflectionProbeCommon.hlsli")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${material_reflection_source}")
file(READ "${material_reflection_source}" KITE_MATERIAL_REFLECTION)
set(material_froxel_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/FroxelFogCommon.hlsli")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${material_froxel_source}")
file(READ "${material_froxel_source}" KITE_MATERIAL_FROXEL)
set(material_ddgi_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/DDGICommon.hlsli")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${material_ddgi_source}")
file(READ "${material_ddgi_source}" KITE_MATERIAL_DDGI)
set(material_local_shadow_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/LocalShadows.hlsli")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${material_local_shadow_source}")
file(READ "${material_local_shadow_source}" KITE_MATERIAL_LOCAL_SHADOW)
set(material_surface_lighting_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SurfaceLightingCommon.hlsli")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${material_surface_lighting_source}")
file(READ "${material_surface_lighting_source}" KITE_MATERIAL_SURFACE_LIGHTING)
set(material_skinning_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SkinningCommon.hlsli")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${material_skinning_source}")
file(READ "${material_skinning_source}" KITE_MATERIAL_SKINNING_COMMON)
set(material_vfx_vertex_pull_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VFXVertexPullCommon.hlsli")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${material_vfx_vertex_pull_source}")
file(READ "${material_vfx_vertex_pull_source}" KITE_MATERIAL_VFX_VERTEX_PULL)
set(material_clustered_lighting_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ClusteredLightingCommon.hlsli")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${material_clustered_lighting_source}")
file(READ "${material_clustered_lighting_source}" KITE_MATERIAL_CLUSTERED_LIGHTING)
set(material_decal_common_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/DecalCommon.hlsli")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${material_decal_common_source}")
file(READ "${material_decal_common_source}" KITE_MATERIAL_DECAL_COMMON)
foreach(part COMMON TEMPLATE)
    if(part STREQUAL "COMMON")
        set(source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/PBRCommon.hlsli")
    else()
        set(source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/MaterialSurface.hlsl")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(READ "${source}" KITE_MATERIAL_${part})
    string(REPLACE "#include \"SkinningCommon.hlsli\"" "${KITE_MATERIAL_SKINNING_COMMON}" KITE_MATERIAL_${part} "${KITE_MATERIAL_${part}}")
    string(REPLACE "#include \"VFXVertexPullCommon.hlsli\"" "${KITE_MATERIAL_VFX_VERTEX_PULL}" KITE_MATERIAL_${part} "${KITE_MATERIAL_${part}}")
    string(REPLACE "#include \"ClusteredLightingCommon.hlsli\"" "${KITE_MATERIAL_CLUSTERED_LIGHTING}" KITE_MATERIAL_${part} "${KITE_MATERIAL_${part}}")
    string(REPLACE "#include \"SurfaceLightingCommon.hlsli\"" "${KITE_MATERIAL_SURFACE_LIGHTING}" KITE_MATERIAL_${part} "${KITE_MATERIAL_${part}}")
    string(REPLACE "#include \"Occlusion.hlsli\"" "${KITE_MATERIAL_OCCLUSION}" KITE_MATERIAL_${part} "${KITE_MATERIAL_${part}}")
    string(REPLACE "#include \"FroxelFogCommon.hlsli\"" "${KITE_MATERIAL_FROXEL}" KITE_MATERIAL_${part} "${KITE_MATERIAL_${part}}")
    string(REPLACE "#include \"ReflectionProbeCommon.hlsli\"" "${KITE_MATERIAL_REFLECTION}" KITE_MATERIAL_${part} "${KITE_MATERIAL_${part}}")
    string(REPLACE "#include \"DDGICommon.hlsli\"" "${KITE_MATERIAL_DDGI}" KITE_MATERIAL_${part} "${KITE_MATERIAL_${part}}")
    string(REPLACE "#include \"LocalShadows.hlsli\"" "${KITE_MATERIAL_LOCAL_SHADOW}" KITE_MATERIAL_${part} "${KITE_MATERIAL_${part}}")
    string(REPLACE "#include \"DecalCommon.hlsli\"" "${KITE_MATERIAL_DECAL_COMMON}" KITE_MATERIAL_${part} "${KITE_MATERIAL_${part}}")
    string(REPLACE "\n" "\n)KITEMATERIAL\"\nR\"KITEMATERIAL(" KITE_MATERIAL_${part} "${KITE_MATERIAL_${part}}")
endforeach()
configure_file(src/MaterialSurfaceSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/MaterialSurfaceSource.hpp" @ONLY)

add_library(KiteRenderer STATIC
    src/RenderCommand.cpp
    src/Shader.cpp
    src/BuiltinSceneShader.cpp
    src/MaterialSurfaceShader.cpp
    src/Buffer.cpp
    src/VertexArray.cpp
    src/PerspectiveCamera.cpp
    src/PerspectiveCameraController.cpp
    src/PrimitiveMesh.cpp
    src/Framebuffer.cpp
    src/ShadowMap.cpp
    src/CascadedShadowMap.cpp
    src/LocalShadowMap.cpp
    src/EnvironmentBake.cpp
    src/Texture2D.cpp
    src/ImageTextureCache.cpp
    src/Skybox.cpp
    src/Material.cpp
    src/ShaderPropertyReflection.cpp
    src/ShaderPropertyPersistence.cpp
    src/Cubemap.cpp
    src/SkinningPipeline.cpp
    src/MaterialBindingPlan.cpp
    src/CustomShaderInterface.cpp
    src/ShaderDragDropDecoder.cpp
    src/RHIECSStreamer.cpp
    src/MaterialCache.cpp
    src/RenderCapabilities.cpp
    src/RenderContracts.cpp
    src/CanvasRenderer.cpp
    src/CanvasRenderPacket.cpp
    src/RenderGraph.cpp
    src/RenderTransientGraph.cpp
    src/RenderTransientFrame.cpp
    src/RenderPass.cpp
    src/LightingService.cpp
    src/ReflectionService.cpp
    src/GIService.cpp
    src/ResolvedSurface.cpp
    src/ShaderSurface.cpp
    src/TemporalService.cpp
    src/PostProcessService.cpp
    src/RenderDiagnostics.cpp
    src/RenderBackendPolicy.cpp
    src/GeometryVisibilityPolicy.cpp
    src/RenderQualityPreset.cpp
    src/LODSelection.cpp
    src/ViewContext.cpp
    src/RuntimeRenderTargetRegistry.cpp
)
add_library(Kite::Renderer ALIAS KiteRenderer)

target_include_directories(KiteRenderer PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/stb>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/entt/src>
)

target_link_libraries(KiteRenderer
    PUBLIC
        Kite::Core
        Kite::Platform
        Kite::RHI
    PRIVATE
        glad
)

target_include_directories(KiteRenderer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
if(KITE_ENABLE_GL_COMPATIBILITY)
    target_link_libraries(KiteRenderer PRIVATE KiteBCnDecode)
    target_compile_definitions(KiteRenderer PRIVATE KITE_ENABLE_GL_COMPATIBILITY=1)
else()
    target_compile_definitions(KiteRenderer PRIVATE KITE_ENABLE_GL_COMPATIBILITY=0)
endif()
kite_target_pch(KiteRenderer CORE)
