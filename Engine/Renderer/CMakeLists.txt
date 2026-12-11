add_library(KiteRenderer OBJECT
    src/MaterialSurfaceShader.cpp
    src/PerspectiveCamera.cpp
    src/PerspectiveCameraController.cpp
    src/CascadedShadowMap.cpp
    src/LocalShadowMap.cpp
    src/EnvironmentBake.cpp
    src/ImageTextureCache.cpp
    src/Material.cpp
    src/Material_Persistence.cpp
    src/ShaderPropertyReflection.cpp
    src/ShaderPropertyPersistence.cpp
    src/MaterialBindingPlan.cpp
    src/CustomShaderInterface.cpp
    src/ShaderDragDropDecoder.cpp
    src/RHIECSStreamer.cpp
    src/MaterialCache.cpp
    src/RenderCapabilities.cpp
    src/RenderContracts.cpp
    src/RenderContracts_Reflections.cpp
    src/RenderContracts_PlanarReflection.cpp
    src/RenderContracts_FroxelAndGI.cpp
    src/CanvasRenderer.cpp
    src/CanvasRenderPacket.cpp
    src/RenderGraph.cpp
    src/RenderGraphCompile.cpp
    src/RenderGraphExecute.cpp
    src/RenderTransientGraph.cpp
    src/RenderTransientFrame.cpp
    src/RenderTransientFrameExecution.cpp
    src/RenderPass.cpp
    src/LightingService.cpp
    src/IESProfile.cpp
    src/ColorGradingLUT.cpp
    src/ReflectionService.cpp
    src/GIService.cpp
    src/ResolvedSurface.cpp
    src/ShaderSurface.cpp
    src/TemporalService.cpp
    src/PostProcessService.cpp
    src/RenderDiagnostics.cpp
    src/RenderBackendPolicy.cpp
    src/GeometryVisibilityPolicy.cpp
    src/GeometryVisibilityPolicy_Audit.cpp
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
)

kite_target_pch(KiteRenderer CORE)

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KiteRenderer PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
