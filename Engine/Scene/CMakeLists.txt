set(native_sky_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/AtmosphericSkybox.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${native_sky_source}")
file(READ "${native_sky_source}" AXLE_NATIVE_SKY)
string(REPLACE "\n" "\n)AXLESKY\"\nR\"AXLESKY(" AXLE_NATIVE_SKY "${AXLE_NATIVE_SKY}")
configure_file(src/NativeSkySource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeSkySource.hpp" @ONLY)

set(native_forward_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ForwardPBR.hlsl")
set(native_local_shadow "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/LocalShadows.hlsli")
set(native_forward_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/PBRCommon.hlsli")
set(native_surface_lighting "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SurfaceLightingCommon.hlsli")
set(native_procedural_checker "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ProceduralChecker.hlsli")
set(native_occlusion "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/Occlusion.hlsli")
set(native_froxel_fog "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/FroxelFogCommon.hlsli")
set(native_reflection_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ReflectionProbeCommon.hlsli")
set(native_ddgi_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/DDGICommon.hlsli")
set(native_skinning_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SkinningCommon.hlsli")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${native_occlusion}" "${native_froxel_fog}" "${native_reflection_common}" "${native_ddgi_common}" "${native_surface_lighting}" "${native_skinning_common}")
file(READ "${native_occlusion}" AXLE_NATIVE_OCCLUSION)
file(READ "${native_froxel_fog}" AXLE_NATIVE_FROXEL)
file(READ "${native_reflection_common}" AXLE_NATIVE_REFLECTION)
file(READ "${native_ddgi_common}" AXLE_NATIVE_DDGI)
file(READ "${native_surface_lighting}" AXLE_NATIVE_SURFACE_LIGHTING)
file(READ "${native_skinning_common}" AXLE_NATIVE_SKINNING_COMMON)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${native_forward_source}" "${native_forward_common}" "${native_local_shadow}" "${native_procedural_checker}")
file(READ "${native_forward_source}" AXLE_NATIVE_FORWARD)
file(READ "${native_local_shadow}" AXLE_NATIVE_LOCAL_SHADOW)
file(READ "${native_forward_common}" AXLE_NATIVE_FORWARD_COMMON)
file(READ "${native_procedural_checker}" AXLE_NATIVE_PROCEDURAL_CHECKER)

string(REPLACE "#include \"SkinningCommon.hlsli\"" "${AXLE_NATIVE_SKINNING_COMMON}" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
string(REPLACE "#include \"SurfaceLightingCommon.hlsli\"" "${AXLE_NATIVE_SURFACE_LIGHTING}" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
string(REPLACE "#include \"PBRCommon.hlsli\"" "${AXLE_NATIVE_FORWARD_COMMON}" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
string(REPLACE "#include \"ProceduralChecker.hlsli\"" "${AXLE_NATIVE_PROCEDURAL_CHECKER}" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
string(REPLACE "#include \"LocalShadows.hlsli\"" "${AXLE_NATIVE_LOCAL_SHADOW}" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
string(REPLACE "#include \"Occlusion.hlsli\"" "${AXLE_NATIVE_OCCLUSION}" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
string(REPLACE "#include \"FroxelFogCommon.hlsli\"" "${AXLE_NATIVE_FROXEL}" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
string(REPLACE "#include \"ReflectionProbeCommon.hlsli\"" "${AXLE_NATIVE_REFLECTION}" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
string(REPLACE "#include \"DDGICommon.hlsli\"" "${AXLE_NATIVE_DDGI}" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
string(REPLACE "\n" "\n)AXLEFORWARD\"\nR\"AXLEFORWARD(" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
configure_file(src/NativeForwardSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeForwardSource.hpp" @ONLY)

set(vfx_uber_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VFXParticleUber.hlsl")
set(vfx_pull_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VFXVertexPullCommon.hlsli")
file(READ "${vfx_pull_common}" AXLE_NATIVE_VFX_PULL_COMMON)

set(cascade_depth_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/CascadedShadowDepth.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${cascade_depth_source}" "${vfx_pull_common}")
file(READ "${cascade_depth_source}" AXLE_CASCADE_DEPTH)
string(REPLACE "#include \"SkinningCommon.hlsli\"" "${AXLE_NATIVE_SKINNING_COMMON}" AXLE_CASCADE_DEPTH "${AXLE_CASCADE_DEPTH}")
string(REPLACE "#include \"VFXVertexPullCommon.hlsli\"" "${AXLE_NATIVE_VFX_PULL_COMMON}" AXLE_CASCADE_DEPTH "${AXLE_CASCADE_DEPTH}")
string(REPLACE "\n" "\n)AXLEDEPTH\"\nR\"AXLEDEPTH(" AXLE_CASCADE_DEPTH "${AXLE_CASCADE_DEPTH}")
configure_file(src/CascadeDepthSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/CascadeDepthSource.hpp" @ONLY)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${vfx_uber_source}" "${vfx_pull_common}")
file(READ "${vfx_uber_source}" AXLE_NATIVE_VFX)
string(REPLACE "#include \"VFXVertexPullCommon.hlsli\"" "${AXLE_NATIVE_VFX_PULL_COMMON}" AXLE_NATIVE_VFX "${AXLE_NATIVE_VFX}")
string(REPLACE "#include \"FroxelFogCommon.hlsli\"" "${AXLE_NATIVE_FROXEL}" AXLE_NATIVE_VFX "${AXLE_NATIVE_VFX}")
string(REPLACE "#include \"DDGICommon.hlsli\"" "${AXLE_NATIVE_DDGI}" AXLE_NATIVE_VFX "${AXLE_NATIVE_VFX}")
string(REPLACE "\n" "\n)AXLEVFX\"\nR\"AXLEVFX(" AXLE_NATIVE_VFX "${AXLE_NATIVE_VFX}")
configure_file(src/NativeVFXShaderSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeVFXShaderSource.hpp" @ONLY)

add_library(AxleScene STATIC
    src/Scene.cpp
    src/ScriptableEntity.cpp
    src/RuntimeEntity.cpp
    src/RuntimeComponentCodec.cpp
    src/SceneComponentCodecs.cpp
    src/ScenePhysicsBridge.cpp
    src/SceneAudioBridge.cpp
    src/SceneScriptBridge.cpp
    src/SceneCharacterBridge.cpp
    src/SceneAnimationSystem.cpp
    src/SceneRenderBridge.cpp
    src/SceneUISystem.cpp
    src/CameraDirector.cpp
    src/SceneViewDispatcher.cpp
    src/SceneExtraction.cpp
    src/RenderService.cpp
    src/RenderRollout.cpp
    src/RenderSnapshotQueue.cpp
    src/RenderWorker.cpp
    src/RenderWorkerCapture.cpp
    src/MeshResourceResolver.cpp
    src/SceneMeshResourceResolver.cpp
    src/AnimationSceneBinding.cpp
    src/GLSkeletalMeshAdapter.cpp
    src/SceneSerializer.cpp
    src/PrefabSerializer.cpp
    src/PrefabComposer.cpp
    src/SceneTransactionHistory.cpp
    src/MaterialComponentCodec.cpp
    src/ScriptRegistry.cpp
    src/ScriptHotReloadManager.cpp
    src/SceneRenderer.cpp
    src/MaterialTextureCache.cpp
    src/RHISceneRenderer.cpp
    src/RHISceneRendererPasses.cpp
    src/Passes/EnvironmentCoordinator.cpp
    src/Passes/CaptureCoordinator.cpp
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
    src/RHIEnvironment.cpp
    src/RHIObjectPicker.cpp
    src/RHIMeshRegistry.cpp
    src/CharacterVFX.cpp
    src/SceneVFXSystem.cpp
    src/VFXSceneBinding.cpp
    src/VFXMaterialBinding.cpp
    src/VFXRenderPlanner.cpp
    src/VFXCompileQueue.cpp
    src/GLVFXCompatibilityAdapter.cpp
    src/ParticleRenderer.cpp
    src/CustomMaterialProgram.cpp
    src/MaterialGraphProgram.cpp
    src/MaterialGraphLayout.cpp
    src/MaterialGraphResources.cpp
    src/MaterialGraphRuntime.cpp
    src/MaterialGraphCompileQueue.cpp
    src/SimulationClock.cpp
    src/SimulationInput.cpp
    src/SimulationDriver.cpp
    src/SceneSpatialGrid.cpp
    src/SceneSignificance.cpp
    src/SceneScheduler.cpp
    src/SceneInterpolation.cpp
)
add_library(Axle::Scene ALIAS AxleScene)

target_include_directories(AxleScene PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/ThirdParty/entt/src>
)

target_link_libraries(AxleScene
    PUBLIC
        Axle::SceneData
        Axle::Core
        Axle::RHI
        Axle::Renderer
        Axle::Animation
        Axle::Physics
        Axle::PhysicsDebug
        Axle::Asset
        Axle::Audio
        Axle::VFX
        Axle::UI2D
)

if (MSVC)
    target_compile_options(AxleScene PRIVATE /FS /bigobj)
endif()

axle_target_pch(AxleScene SCENE)

target_include_directories(AxleScene PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
