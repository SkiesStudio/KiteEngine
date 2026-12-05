add_library(KiteSceneRendering OBJECT
    src/SceneViewDispatcher.cpp
    src/SceneExtraction.cpp
    src/SceneExtraction_Materials.cpp
    src/SceneExtraction_Resources.cpp
    src/SceneExtraction_Entities.cpp
    src/RenderService.cpp
    src/RenderFeature.cpp
    src/RenderRollout.cpp
    src/RenderSnapshotQueue.cpp
    src/RenderWorker.cpp
    src/RenderWorkerCapture.cpp
    src/SceneMeshResourceResolver.cpp
    src/MaterialTextureCache.cpp
    src/RHISceneRenderer.cpp
    src/RHISceneRendererAccessors.cpp
    src/RHISceneRendererView.cpp
    src/RHISceneRendererPasses.cpp
    src/RHISceneRendererPasses_RouteAndTargets.cpp
    src/RHISceneRendererPasses_TransientPlan.cpp
    src/RHISceneRendererPasses_SlotsAndSkinning.cpp
    src/RHISceneRendererPasses_PassBindings.cpp
    src/RHISceneRendererPasses_ExecuteAndFinalize.cpp
    src/Passes/EnvironmentCoordinator.cpp
    src/Passes/CaptureCoordinator.cpp
    src/Passes/CaptureCoordinator_Stamps.cpp
    src/Passes/CaptureCoordinator_Prefilter.cpp
    src/Passes/CaptureCoordinator_DynamicProbes.cpp
    src/Passes/CaptureCoordinator_Planar.cpp
    src/Passes/ForwardOpaquePass.cpp
    src/Passes/TransparentAndRefractionPass.cpp
    src/Passes/VFXSimulationPass.cpp
    src/Passes/VFXViewPreparePass.cpp
    src/Passes/VFXTranslucentPass.cpp
    src/Passes/SkyboxAndResolvePass.cpp
    src/Passes/SceneFrameState.cpp
    src/Passes/GTAOPass.cpp
    src/Passes/HiZGenerationPass.cpp
    src/Passes/ScreenSpaceReflectionPass.cpp
    src/Passes/SubsurfaceScatteringPass.cpp
    src/Passes/PlanarReflectionPass.cpp
    src/Passes/FroxelFogPass.cpp
    src/Passes/PostProcessPass.cpp
    src/Passes/ReflectionCapturePass.cpp
    src/Passes/DDGIPass.cpp
    src/Passes/ShadowPass.cpp
    src/Passes/SceneDrawListBuilder.cpp
    src/Passes/GeometrySurfacePass.cpp
    src/RHILocalShadows.cpp
    src/RHIShadowDepthAtlas.cpp
    src/RHICascadedShadows.cpp
    src/VSMClipmapLayout.cpp
    src/VSMPageCache.cpp
    src/VirtualShadowMapManager.cpp
    src/RHIEnvironment.cpp
    src/RHIObjectPicker.cpp
    src/RHIMeshRegistry.cpp
    src/UnifiedGeometryArena.cpp
    src/FixedSlotPagePool.cpp
    src/VirtualGeometryStreamer.cpp
    src/VirtualGeometryStreamer_Streaming.cpp
    src/VirtualGeometryStreamer_QueriesAndTest.cpp
    src/GPUInstanceStream.cpp
    src/GPUIndirectCuller.cpp
    src/PersistentGrassBendMap.cpp
    src/GPUClusterCuller.cpp
    src/GPUClusterDAGSelector.cpp
    src/ClusterLightCuller.cpp
    src/VisibilityBufferPass.cpp
    src/VisBufferSWRasterizer.cpp
    src/NaniteVisualizePass.cpp
    src/Passes/VisibilityBufferScenePass.cpp
    src/Passes/DecalBufferPass.cpp
    src/Passes/VSMRenderPass.cpp
    src/Passes/VSMClusterCull.cpp
    src/Passes/VSMShadowRaster.cpp
    src/ComputeSkinningArena.cpp
    src/VFXMaterialBinding.cpp
    src/VFXRenderPlanner.cpp
    src/VFXCompileQueue.cpp
    src/CustomMaterialProgram.cpp
    src/MaterialGraphResources.cpp
    src/MaterialGraphRuntime.cpp
    src/MaterialGraphCompileQueue.cpp
)
add_library(Kite::SceneRendering ALIAS KiteSceneRendering)

target_include_directories(KiteSceneRendering
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(KiteSceneRendering
    PUBLIC
        Kite::Scene
        Kite::MaterialGraphCompiler
        Kite::SceneData
        Kite::Core
        Kite::RHI
        Kite::Renderer
        Kite::Animation
        Kite::Physics
        Kite::PhysicsDebug
        Kite::Asset
        Kite::Audio
        Kite::VFX
        Kite::UI2D
)

if (MSVC)
    target_compile_options(KiteSceneRendering PRIVATE /FS /bigobj)
endif()

kite_target_pch(KiteSceneRendering SCENE)

if(KITE_BUILD_SHARED_ENGINE)
    target_compile_definitions(KiteSceneRendering PRIVATE KITE_BUILDING_ENGINE_DLL)
endif()
