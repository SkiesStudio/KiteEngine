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
set(native_lod_dither_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/LODDitherCommon.hlsli")
set(native_clustered_lighting_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ClusteredLightingCommon.hlsli")
set(gpu_instance_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/GPUInstanceCommon.hlsli")
file(READ "${gpu_instance_common}" AXLE_GPU_INSTANCE_COMMON)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${native_occlusion}" "${native_froxel_fog}" "${native_reflection_common}" "${native_ddgi_common}" "${native_surface_lighting}" "${native_skinning_common}" "${native_lod_dither_common}" "${native_clustered_lighting_common}" "${gpu_instance_common}")
file(READ "${native_occlusion}" AXLE_NATIVE_OCCLUSION)
file(READ "${native_froxel_fog}" AXLE_NATIVE_FROXEL)
file(READ "${native_reflection_common}" AXLE_NATIVE_REFLECTION)
file(READ "${native_ddgi_common}" AXLE_NATIVE_DDGI)
file(READ "${native_surface_lighting}" AXLE_NATIVE_SURFACE_LIGHTING)
file(READ "${native_skinning_common}" AXLE_NATIVE_SKINNING_COMMON)
file(READ "${native_lod_dither_common}" AXLE_NATIVE_LOD_DITHER_COMMON)
file(READ "${native_clustered_lighting_common}" AXLE_NATIVE_CLUSTERED_LIGHTING_COMMON)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${native_forward_source}" "${native_forward_common}" "${native_local_shadow}" "${native_procedural_checker}")
file(READ "${native_forward_source}" AXLE_NATIVE_FORWARD)
file(READ "${native_local_shadow}" AXLE_NATIVE_LOCAL_SHADOW)
file(READ "${native_forward_common}" AXLE_NATIVE_FORWARD_COMMON)
file(READ "${native_procedural_checker}" AXLE_NATIVE_PROCEDURAL_CHECKER)

string(REPLACE "#include \"LODDitherCommon.hlsli\"" "${AXLE_NATIVE_LOD_DITHER_COMMON}" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
string(REPLACE "#include \"ClusteredLightingCommon.hlsli\"" "${AXLE_NATIVE_CLUSTERED_LIGHTING_COMMON}" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${AXLE_GPU_INSTANCE_COMMON}" AXLE_NATIVE_FORWARD "${AXLE_NATIVE_FORWARD}")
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
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${cascade_depth_source}" "${vfx_pull_common}" "${gpu_instance_common}")
file(READ "${cascade_depth_source}" AXLE_CASCADE_DEPTH)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${AXLE_GPU_INSTANCE_COMMON}" AXLE_CASCADE_DEPTH "${AXLE_CASCADE_DEPTH}")
string(REPLACE "#include \"SkinningCommon.hlsli\"" "${AXLE_NATIVE_SKINNING_COMMON}" AXLE_CASCADE_DEPTH "${AXLE_CASCADE_DEPTH}")
string(REPLACE "#include \"VFXVertexPullCommon.hlsli\"" "${AXLE_NATIVE_VFX_PULL_COMMON}" AXLE_CASCADE_DEPTH "${AXLE_CASCADE_DEPTH}")
string(REPLACE "\n" "\n)AXLEDEPTH\"\nR\"AXLEDEPTH(" AXLE_CASCADE_DEPTH "${AXLE_CASCADE_DEPTH}")
configure_file(src/CascadeDepthSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/CascadeDepthSource.hpp" @ONLY)

set(gpu_cull_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/GPUFrustumLODCull.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${gpu_cull_source}" "${gpu_instance_common}")
file(READ "${gpu_cull_source}" AXLE_GPU_FRUSTUM_LOD_CULL)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${AXLE_GPU_INSTANCE_COMMON}" AXLE_GPU_FRUSTUM_LOD_CULL "${AXLE_GPU_FRUSTUM_LOD_CULL}")
string(REPLACE "\n" "\n)AXLECULL\"\nR\"AXLECULL(" AXLE_GPU_FRUSTUM_LOD_CULL "${AXLE_GPU_FRUSTUM_LOD_CULL}")
configure_file(src/GPUFrustumLODCullSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/GPUFrustumLODCullSource.hpp" @ONLY)

set(cluster_dag_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ClusterDAGCommon.hlsli")
file(READ "${cluster_dag_common}" AXLE_CLUSTER_DAG_COMMON)

set(gpu_cluster_cull_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/GPUClusterCull.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${gpu_cluster_cull_source}" "${gpu_instance_common}" "${cluster_dag_common}")
file(READ "${gpu_cluster_cull_source}" AXLE_GPU_CLUSTER_CULL)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${AXLE_GPU_INSTANCE_COMMON}" AXLE_GPU_CLUSTER_CULL "${AXLE_GPU_CLUSTER_CULL}")
string(REPLACE "#include \"ClusterDAGCommon.hlsli\"" "${AXLE_CLUSTER_DAG_COMMON}" AXLE_GPU_CLUSTER_CULL "${AXLE_GPU_CLUSTER_CULL}")
string(REPLACE "\n" "\n)AXLECLUSTERCULL\"\nR\"AXLECLUSTERCULL(" AXLE_GPU_CLUSTER_CULL "${AXLE_GPU_CLUSTER_CULL}")
configure_file(src/GPUClusterCullSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/GPUClusterCullSource.hpp" @ONLY)

set(cluster_light_cull_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ClusterLightCull.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${cluster_light_cull_source}")
file(READ "${cluster_light_cull_source}" AXLE_CLUSTER_LIGHT_CULL_SOURCE)
string(REPLACE "\n" "\n)AXLE_CL_HLSL\"\nR\"AXLE_CL_HLSL(" AXLE_CLUSTER_LIGHT_CULL_SOURCE "${AXLE_CLUSTER_LIGHT_CULL_SOURCE}")
configure_file(src/ClusterLightCullSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/ClusterLightCullSource.hpp" @ONLY)

set(gpu_indirect_draw_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/GPUArenaIndirectDraw.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${gpu_indirect_draw_source}" "${gpu_instance_common}")
file(READ "${gpu_indirect_draw_source}" AXLE_GPU_ARENA_INDIRECT_DRAW)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${AXLE_GPU_INSTANCE_COMMON}" AXLE_GPU_ARENA_INDIRECT_DRAW "${AXLE_GPU_ARENA_INDIRECT_DRAW}")
string(REPLACE "\n" "\n)AXLEINDIRECTDRAW\"\nR\"AXLEINDIRECTDRAW(" AXLE_GPU_ARENA_INDIRECT_DRAW "${AXLE_GPU_ARENA_INDIRECT_DRAW}")
configure_file(src/GPUArenaIndirectDrawSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/GPUArenaIndirectDrawSource.hpp" @ONLY)

set(cluster_dag_select_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ClusterDAGCutSelect.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${cluster_dag_select_source}" "${cluster_dag_common}" "${gpu_instance_common}")
file(READ "${cluster_dag_select_source}" AXLE_CLUSTER_DAG_CUT_SELECT)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${AXLE_GPU_INSTANCE_COMMON}" AXLE_CLUSTER_DAG_CUT_SELECT "${AXLE_CLUSTER_DAG_CUT_SELECT}")
string(REPLACE "#include \"ClusterDAGCommon.hlsli\"" "${AXLE_CLUSTER_DAG_COMMON}" AXLE_CLUSTER_DAG_CUT_SELECT "${AXLE_CLUSTER_DAG_CUT_SELECT}")
string(REPLACE "\n" "\n)AXLE_CDAG_SEL\"\nR\"AXLE_CDAG_SEL(" AXLE_CLUSTER_DAG_CUT_SELECT "${AXLE_CLUSTER_DAG_CUT_SELECT}")
configure_file(src/ClusterDAGCutSelectSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/ClusterDAGCutSelectSource.hpp" @ONLY)

set(vis_buffer_raster_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VisBufferRaster.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${vis_buffer_raster_source}" "${gpu_instance_common}")
file(READ "${vis_buffer_raster_source}" AXLE_VIS_BUFFER_RASTER_SOURCE)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${AXLE_GPU_INSTANCE_COMMON}" AXLE_VIS_BUFFER_RASTER_SOURCE "${AXLE_VIS_BUFFER_RASTER_SOURCE}")
string(REPLACE "\n" "\n)AXLE_VIS_RAS\"\nR\"AXLE_VIS_RAS(" AXLE_VIS_BUFFER_RASTER_SOURCE "${AXLE_VIS_BUFFER_RASTER_SOURCE}")
configure_file(src/VisBufferRasterSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/VisBufferRasterSource.hpp" @ONLY)

set(vis_buffer_mesh_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VisBufferMeshShader.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${vis_buffer_mesh_source}" "${cluster_dag_common}" "${gpu_instance_common}")
file(READ "${vis_buffer_mesh_source}" AXLE_VIS_BUFFER_MESH_SHADER_SOURCE)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${AXLE_GPU_INSTANCE_COMMON}" AXLE_VIS_BUFFER_MESH_SHADER_SOURCE "${AXLE_VIS_BUFFER_MESH_SHADER_SOURCE}")
string(REPLACE "#include \"ClusterDAGCommon.hlsli\"" "${AXLE_CLUSTER_DAG_COMMON}" AXLE_VIS_BUFFER_MESH_SHADER_SOURCE "${AXLE_VIS_BUFFER_MESH_SHADER_SOURCE}")
string(REPLACE "\n" "\n)AXLE_VIS_MESH\"\nR\"AXLE_VIS_MESH(" AXLE_VIS_BUFFER_MESH_SHADER_SOURCE "${AXLE_VIS_BUFFER_MESH_SHADER_SOURCE}")
configure_file(src/VisBufferMeshShaderSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/VisBufferMeshShaderSource.hpp" @ONLY)

set(vis_buffer_binning_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VisBufferBinningCommon.hlsli")
set(vis_buffer_binning_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VisBufferBinning.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${vis_buffer_binning_source}" "${vis_buffer_binning_common}")
file(READ "${vis_buffer_binning_common}" AXLE_VIS_BUFFER_BINNING_COMMON)
file(READ "${vis_buffer_binning_source}" AXLE_VIS_BUFFER_BINNING_SOURCE)
string(REPLACE "#include \"VisBufferBinningCommon.hlsli\"" "${AXLE_VIS_BUFFER_BINNING_COMMON}" AXLE_VIS_BUFFER_BINNING_SOURCE "${AXLE_VIS_BUFFER_BINNING_SOURCE}")
string(REPLACE "\n" "\n)AXLE_VIS_BIN\"\nR\"AXLE_VIS_BIN(" AXLE_VIS_BUFFER_BINNING_SOURCE "${AXLE_VIS_BUFFER_BINNING_SOURCE}")
configure_file(src/VisBufferBinningSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/VisBufferBinningSource.hpp" @ONLY)

set(vis_buffer_resolve_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VisBufferResolve.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${vis_buffer_resolve_source}"
    "${vis_buffer_binning_common}"
    "${gpu_instance_common}"
    "${native_occlusion}"
    "${native_froxel_fog}"
    "${native_clustered_lighting_common}"
    "${native_local_shadow}"
    "${native_reflection_common}"
    "${native_ddgi_common}"
    "${native_forward_common}"
    "${native_procedural_checker}"
    "${native_surface_lighting}")
file(READ "${vis_buffer_resolve_source}" AXLE_VIS_BUFFER_RESOLVE_SOURCE)
string(REPLACE "#include \"VisBufferBinningCommon.hlsli\"" "${AXLE_VIS_BUFFER_BINNING_COMMON}" AXLE_VIS_BUFFER_RESOLVE_SOURCE "${AXLE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${AXLE_GPU_INSTANCE_COMMON}" AXLE_VIS_BUFFER_RESOLVE_SOURCE "${AXLE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"Occlusion.hlsli\"" "${AXLE_NATIVE_OCCLUSION}" AXLE_VIS_BUFFER_RESOLVE_SOURCE "${AXLE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"FroxelFogCommon.hlsli\"" "${AXLE_NATIVE_FROXEL}" AXLE_VIS_BUFFER_RESOLVE_SOURCE "${AXLE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"ClusteredLightingCommon.hlsli\"" "${AXLE_NATIVE_CLUSTERED_LIGHTING_COMMON}" AXLE_VIS_BUFFER_RESOLVE_SOURCE "${AXLE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"LocalShadows.hlsli\"" "${AXLE_NATIVE_LOCAL_SHADOW}" AXLE_VIS_BUFFER_RESOLVE_SOURCE "${AXLE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"ReflectionProbeCommon.hlsli\"" "${AXLE_NATIVE_REFLECTION}" AXLE_VIS_BUFFER_RESOLVE_SOURCE "${AXLE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"DDGICommon.hlsli\"" "${AXLE_NATIVE_DDGI}" AXLE_VIS_BUFFER_RESOLVE_SOURCE "${AXLE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"PBRCommon.hlsli\"" "${AXLE_NATIVE_FORWARD_COMMON}" AXLE_VIS_BUFFER_RESOLVE_SOURCE "${AXLE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"ProceduralChecker.hlsli\"" "${AXLE_NATIVE_PROCEDURAL_CHECKER}" AXLE_VIS_BUFFER_RESOLVE_SOURCE "${AXLE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"SurfaceLightingCommon.hlsli\"" "${AXLE_NATIVE_SURFACE_LIGHTING}" AXLE_VIS_BUFFER_RESOLVE_SOURCE "${AXLE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "\n" "\n)AXLE_VIS_RES\"\nR\"AXLE_VIS_RES(" AXLE_VIS_BUFFER_RESOLVE_SOURCE "${AXLE_VIS_BUFFER_RESOLVE_SOURCE}")
configure_file(src/VisBufferResolveSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/VisBufferResolveSource.hpp" @ONLY)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${vfx_uber_source}" "${vfx_pull_common}")
file(READ "${vfx_uber_source}" AXLE_NATIVE_VFX)
string(REPLACE "#include \"VFXVertexPullCommon.hlsli\"" "${AXLE_NATIVE_VFX_PULL_COMMON}" AXLE_NATIVE_VFX "${AXLE_NATIVE_VFX}")
string(REPLACE "#include \"FroxelFogCommon.hlsli\"" "${AXLE_NATIVE_FROXEL}" AXLE_NATIVE_VFX "${AXLE_NATIVE_VFX}")
string(REPLACE "#include \"DDGICommon.hlsli\"" "${AXLE_NATIVE_DDGI}" AXLE_NATIVE_VFX "${AXLE_NATIVE_VFX}")
string(REPLACE "\n" "\n)AXLEVFX\"\nR\"AXLEVFX(" AXLE_NATIVE_VFX "${AXLE_NATIVE_VFX}")
configure_file(src/NativeVFXShaderSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeVFXShaderSource.hpp" @ONLY)

add_library(AxleSceneRendering STATIC
    src/SceneRenderBridge.cpp
    src/SceneViewDispatcher.cpp
    src/SceneExtraction.cpp
    src/RenderService.cpp
    src/RenderRollout.cpp
    src/RenderSnapshotQueue.cpp
    src/RenderWorker.cpp
    src/RenderWorkerCapture.cpp
    src/SceneMeshResourceResolver.cpp
    src/GLSkeletalMeshAdapter.cpp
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
    src/UnifiedGeometryArena.cpp
    src/GPUInstanceStream.cpp
    src/GPUIndirectCuller.cpp
    src/GPUClusterCuller.cpp
    src/GPUClusterDAGSelector.cpp
    src/ClusterLightCuller.cpp
    src/VisibilityBufferPass.cpp
    src/Passes/VisibilityBufferScenePass.cpp
    src/VFXMaterialBinding.cpp
    src/VFXRenderPlanner.cpp
    src/VFXCompileQueue.cpp
    src/GLVFXCompatibilityAdapter.cpp
    src/ParticleRenderer.cpp
    src/CustomMaterialProgram.cpp
    src/MaterialGraphResources.cpp
    src/MaterialGraphRuntime.cpp
    src/MaterialGraphCompileQueue.cpp
)
add_library(Axle::SceneRendering ALIAS AxleSceneRendering)

target_include_directories(AxleSceneRendering
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/generated"
)

target_link_libraries(AxleSceneRendering
    PUBLIC
        Axle::Scene
        Axle::MaterialGraphCompiler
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
    target_compile_options(AxleSceneRendering PRIVATE /FS /bigobj)
endif()

axle_target_pch(AxleSceneRendering SCENE)
