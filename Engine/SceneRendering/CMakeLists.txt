set(native_sky_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/AtmosphericSkybox.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${native_sky_source}")
file(READ "${native_sky_source}" KITE_NATIVE_SKY)
string(REPLACE "\n" "\n)KITESKY\"\nR\"KITESKY(" KITE_NATIVE_SKY "${KITE_NATIVE_SKY}")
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
set(decal_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/DecalCommon.hlsli")
file(READ "${gpu_instance_common}" KITE_GPU_INSTANCE_COMMON)
file(READ "${decal_common}" KITE_DECAL_COMMON)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${native_occlusion}" "${native_froxel_fog}" "${native_reflection_common}" "${native_ddgi_common}" "${native_surface_lighting}" "${native_skinning_common}" "${native_lod_dither_common}" "${native_clustered_lighting_common}" "${gpu_instance_common}" "${decal_common}")
file(READ "${native_occlusion}" KITE_NATIVE_OCCLUSION)
file(READ "${native_froxel_fog}" KITE_NATIVE_FROXEL)
file(READ "${native_reflection_common}" KITE_NATIVE_REFLECTION)
file(READ "${native_ddgi_common}" KITE_NATIVE_DDGI)
file(READ "${native_surface_lighting}" KITE_NATIVE_SURFACE_LIGHTING)
file(READ "${native_skinning_common}" KITE_NATIVE_SKINNING_COMMON)
file(READ "${native_lod_dither_common}" KITE_NATIVE_LOD_DITHER_COMMON)
file(READ "${native_clustered_lighting_common}" KITE_NATIVE_CLUSTERED_LIGHTING_COMMON)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${native_forward_source}" "${native_forward_common}" "${native_local_shadow}" "${native_procedural_checker}")
file(READ "${native_forward_source}" KITE_NATIVE_FORWARD)
file(READ "${native_local_shadow}" KITE_NATIVE_LOCAL_SHADOW)
file(READ "${native_forward_common}" KITE_NATIVE_FORWARD_COMMON)
file(READ "${native_procedural_checker}" KITE_NATIVE_PROCEDURAL_CHECKER)

string(REPLACE "#include \"DecalCommon.hlsli\"" "${KITE_DECAL_COMMON}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "#include \"LODDitherCommon.hlsli\"" "${KITE_NATIVE_LOD_DITHER_COMMON}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "#include \"ClusteredLightingCommon.hlsli\"" "${KITE_NATIVE_CLUSTERED_LIGHTING_COMMON}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${KITE_GPU_INSTANCE_COMMON}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "#include \"SkinningCommon.hlsli\"" "${KITE_NATIVE_SKINNING_COMMON}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "#include \"SurfaceLightingCommon.hlsli\"" "${KITE_NATIVE_SURFACE_LIGHTING}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "#include \"PBRCommon.hlsli\"" "${KITE_NATIVE_FORWARD_COMMON}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "#include \"ProceduralChecker.hlsli\"" "${KITE_NATIVE_PROCEDURAL_CHECKER}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "#include \"LocalShadows.hlsli\"" "${KITE_NATIVE_LOCAL_SHADOW}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "#include \"Occlusion.hlsli\"" "${KITE_NATIVE_OCCLUSION}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "#include \"FroxelFogCommon.hlsli\"" "${KITE_NATIVE_FROXEL}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "#include \"ReflectionProbeCommon.hlsli\"" "${KITE_NATIVE_REFLECTION}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "#include \"DDGICommon.hlsli\"" "${KITE_NATIVE_DDGI}" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
string(REPLACE "\n" "\n)KITEFORWARD\"\nR\"KITEFORWARD(" KITE_NATIVE_FORWARD "${KITE_NATIVE_FORWARD}")
configure_file(src/NativeForwardSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeForwardSource.hpp" @ONLY)

set(vfx_uber_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VFXParticleUber.hlsl")
set(vfx_pull_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VFXVertexPullCommon.hlsli")
file(READ "${vfx_pull_common}" KITE_NATIVE_VFX_PULL_COMMON)

set(cascade_depth_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/CascadedShadowDepth.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${cascade_depth_source}" "${vfx_pull_common}" "${gpu_instance_common}")
file(READ "${cascade_depth_source}" KITE_CASCADE_DEPTH)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${KITE_GPU_INSTANCE_COMMON}" KITE_CASCADE_DEPTH "${KITE_CASCADE_DEPTH}")
string(REPLACE "#include \"SkinningCommon.hlsli\"" "${KITE_NATIVE_SKINNING_COMMON}" KITE_CASCADE_DEPTH "${KITE_CASCADE_DEPTH}")
string(REPLACE "#include \"VFXVertexPullCommon.hlsli\"" "${KITE_NATIVE_VFX_PULL_COMMON}" KITE_CASCADE_DEPTH "${KITE_CASCADE_DEPTH}")
string(REPLACE "\n" "\n)KITEDEPTH\"\nR\"KITEDEPTH(" KITE_CASCADE_DEPTH "${KITE_CASCADE_DEPTH}")
configure_file(src/CascadeDepthSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/CascadeDepthSource.hpp" @ONLY)

set(gpu_cull_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/GPUFrustumLODCull.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${gpu_cull_source}" "${gpu_instance_common}")
file(READ "${gpu_cull_source}" KITE_GPU_FRUSTUM_LOD_CULL)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${KITE_GPU_INSTANCE_COMMON}" KITE_GPU_FRUSTUM_LOD_CULL "${KITE_GPU_FRUSTUM_LOD_CULL}")
string(REPLACE "\n" "\n)KITECULL\"\nR\"KITECULL(" KITE_GPU_FRUSTUM_LOD_CULL "${KITE_GPU_FRUSTUM_LOD_CULL}")
configure_file(src/GPUFrustumLODCullSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/GPUFrustumLODCullSource.hpp" @ONLY)

set(cluster_dag_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ClusterDAGCommon.hlsli")
file(READ "${cluster_dag_common}" KITE_CLUSTER_DAG_COMMON)

set(gpu_cluster_cull_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/GPUClusterCull.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${gpu_cluster_cull_source}" "${gpu_instance_common}" "${cluster_dag_common}")
file(READ "${gpu_cluster_cull_source}" KITE_GPU_CLUSTER_CULL)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${KITE_GPU_INSTANCE_COMMON}" KITE_GPU_CLUSTER_CULL "${KITE_GPU_CLUSTER_CULL}")
string(REPLACE "#include \"ClusterDAGCommon.hlsli\"" "${KITE_CLUSTER_DAG_COMMON}" KITE_GPU_CLUSTER_CULL "${KITE_GPU_CLUSTER_CULL}")
string(REPLACE "\n" "\n)KITECLUSTERCULL\"\nR\"KITECLUSTERCULL(" KITE_GPU_CLUSTER_CULL "${KITE_GPU_CLUSTER_CULL}")
configure_file(src/GPUClusterCullSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/GPUClusterCullSource.hpp" @ONLY)

set(cluster_light_cull_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ClusterLightCull.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${cluster_light_cull_source}")
file(READ "${cluster_light_cull_source}" KITE_CLUSTER_LIGHT_CULL_SOURCE)
string(REPLACE "\n" "\n)KITE_CL_HLSL\"\nR\"KITE_CL_HLSL(" KITE_CLUSTER_LIGHT_CULL_SOURCE "${KITE_CLUSTER_LIGHT_CULL_SOURCE}")
configure_file(src/ClusterLightCullSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/ClusterLightCullSource.hpp" @ONLY)

set(gpu_indirect_draw_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/GPUArenaIndirectDraw.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${gpu_indirect_draw_source}" "${gpu_instance_common}")
file(READ "${gpu_indirect_draw_source}" KITE_GPU_ARENA_INDIRECT_DRAW)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${KITE_GPU_INSTANCE_COMMON}" KITE_GPU_ARENA_INDIRECT_DRAW "${KITE_GPU_ARENA_INDIRECT_DRAW}")
string(REPLACE "\n" "\n)KITEINDIRECTDRAW\"\nR\"KITEINDIRECTDRAW(" KITE_GPU_ARENA_INDIRECT_DRAW "${KITE_GPU_ARENA_INDIRECT_DRAW}")
configure_file(src/GPUArenaIndirectDrawSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/GPUArenaIndirectDrawSource.hpp" @ONLY)

set(cluster_dag_select_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ClusterDAGCutSelect.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${cluster_dag_select_source}" "${cluster_dag_common}" "${gpu_instance_common}")
file(READ "${cluster_dag_select_source}" KITE_CLUSTER_DAG_CUT_SELECT)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${KITE_GPU_INSTANCE_COMMON}" KITE_CLUSTER_DAG_CUT_SELECT "${KITE_CLUSTER_DAG_CUT_SELECT}")
string(REPLACE "#include \"ClusterDAGCommon.hlsli\"" "${KITE_CLUSTER_DAG_COMMON}" KITE_CLUSTER_DAG_CUT_SELECT "${KITE_CLUSTER_DAG_CUT_SELECT}")
string(REPLACE "\n" "\n)KITE_CDAG_SEL\"\nR\"KITE_CDAG_SEL(" KITE_CLUSTER_DAG_CUT_SELECT "${KITE_CLUSTER_DAG_CUT_SELECT}")
configure_file(src/ClusterDAGCutSelectSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/ClusterDAGCutSelectSource.hpp" @ONLY)

set(vis_buffer_raster_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VisBufferRaster.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${vis_buffer_raster_source}" "${gpu_instance_common}")
file(READ "${vis_buffer_raster_source}" KITE_VIS_BUFFER_RASTER_SOURCE)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${KITE_GPU_INSTANCE_COMMON}" KITE_VIS_BUFFER_RASTER_SOURCE "${KITE_VIS_BUFFER_RASTER_SOURCE}")
string(REPLACE "\n" "\n)KITE_VIS_RAS\"\nR\"KITE_VIS_RAS(" KITE_VIS_BUFFER_RASTER_SOURCE "${KITE_VIS_BUFFER_RASTER_SOURCE}")
configure_file(src/VisBufferRasterSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/VisBufferRasterSource.hpp" @ONLY)

set(vis_buffer_mesh_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VisBufferMeshShader.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${vis_buffer_mesh_source}" "${cluster_dag_common}" "${gpu_instance_common}")
file(READ "${vis_buffer_mesh_source}" KITE_VIS_BUFFER_MESH_SHADER_SOURCE)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${KITE_GPU_INSTANCE_COMMON}" KITE_VIS_BUFFER_MESH_SHADER_SOURCE "${KITE_VIS_BUFFER_MESH_SHADER_SOURCE}")
string(REPLACE "#include \"ClusterDAGCommon.hlsli\"" "${KITE_CLUSTER_DAG_COMMON}" KITE_VIS_BUFFER_MESH_SHADER_SOURCE "${KITE_VIS_BUFFER_MESH_SHADER_SOURCE}")
string(REPLACE "\n" "\n)KITE_VIS_MESH\"\nR\"KITE_VIS_MESH(" KITE_VIS_BUFFER_MESH_SHADER_SOURCE "${KITE_VIS_BUFFER_MESH_SHADER_SOURCE}")
configure_file(src/VisBufferMeshShaderSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/VisBufferMeshShaderSource.hpp" @ONLY)

set(vis_buffer_binning_common "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VisBufferBinningCommon.hlsli")
set(vis_buffer_binning_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VisBufferBinning.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${vis_buffer_binning_source}" "${vis_buffer_binning_common}")
file(READ "${vis_buffer_binning_common}" KITE_VIS_BUFFER_BINNING_COMMON)
file(READ "${vis_buffer_binning_source}" KITE_VIS_BUFFER_BINNING_SOURCE)
string(REPLACE "#include \"VisBufferBinningCommon.hlsli\"" "${KITE_VIS_BUFFER_BINNING_COMMON}" KITE_VIS_BUFFER_BINNING_SOURCE "${KITE_VIS_BUFFER_BINNING_SOURCE}")
string(REPLACE "\n" "\n)KITE_VIS_BIN\"\nR\"KITE_VIS_BIN(" KITE_VIS_BUFFER_BINNING_SOURCE "${KITE_VIS_BUFFER_BINNING_SOURCE}")
configure_file(src/VisBufferBinningSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/VisBufferBinningSource.hpp" @ONLY)

set(vis_buffer_resolve_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VisBufferResolve.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${vis_buffer_resolve_source}"
    "${vis_buffer_binning_common}"
    "${gpu_instance_common}"
    "${decal_common}"
    "${native_occlusion}"
    "${native_froxel_fog}"
    "${native_clustered_lighting_common}"
    "${native_local_shadow}"
    "${native_reflection_common}"
    "${native_ddgi_common}"
    "${native_forward_common}"
    "${native_procedural_checker}"
    "${native_surface_lighting}")
file(READ "${vis_buffer_resolve_source}" KITE_VIS_BUFFER_RESOLVE_SOURCE)
string(REPLACE "#include \"VisBufferBinningCommon.hlsli\"" "${KITE_VIS_BUFFER_BINNING_COMMON}" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${KITE_GPU_INSTANCE_COMMON}" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"DecalCommon.hlsli\"" "${KITE_DECAL_COMMON}" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"Occlusion.hlsli\"" "${KITE_NATIVE_OCCLUSION}" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"FroxelFogCommon.hlsli\"" "${KITE_NATIVE_FROXEL}" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"ClusteredLightingCommon.hlsli\"" "${KITE_NATIVE_CLUSTERED_LIGHTING_COMMON}" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"LocalShadows.hlsli\"" "${KITE_NATIVE_LOCAL_SHADOW}" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"ReflectionProbeCommon.hlsli\"" "${KITE_NATIVE_REFLECTION}" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"DDGICommon.hlsli\"" "${KITE_NATIVE_DDGI}" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"PBRCommon.hlsli\"" "${KITE_NATIVE_FORWARD_COMMON}" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"ProceduralChecker.hlsli\"" "${KITE_NATIVE_PROCEDURAL_CHECKER}" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "#include \"SurfaceLightingCommon.hlsli\"" "${KITE_NATIVE_SURFACE_LIGHTING}" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
string(REPLACE "\n" "\n)KITE_VIS_RES\"\nR\"KITE_VIS_RES(" KITE_VIS_BUFFER_RESOLVE_SOURCE "${KITE_VIS_BUFFER_RESOLVE_SOURCE}")
configure_file(src/VisBufferResolveSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/VisBufferResolveSource.hpp" @ONLY)

set(vis_buffer_stage1_extract_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VisBufferStage1Extract.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${vis_buffer_stage1_extract_source}" "${gpu_instance_common}")
file(READ "${vis_buffer_stage1_extract_source}" KITE_VIS_BUFFER_STAGE1_EXTRACT_SOURCE)
string(REPLACE "#include \"GPUInstanceCommon.hlsli\"" "${KITE_GPU_INSTANCE_COMMON}" KITE_VIS_BUFFER_STAGE1_EXTRACT_SOURCE "${KITE_VIS_BUFFER_STAGE1_EXTRACT_SOURCE}")
string(REPLACE "\n" "\n)KITE_VIS_S1\"\nR\"KITE_VIS_S1(" KITE_VIS_BUFFER_STAGE1_EXTRACT_SOURCE "${KITE_VIS_BUFFER_STAGE1_EXTRACT_SOURCE}")
configure_file(src/VisBufferStage1ExtractSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/VisBufferStage1ExtractSource.hpp" @ONLY)

set(decal_tile_cull_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/DecalTileCullCS.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${decal_tile_cull_source}" "${decal_common}")
file(READ "${decal_tile_cull_source}" KITE_DECAL_TILE_CULL_CS_SOURCE)
string(REPLACE "#include \"DecalCommon.hlsli\"" "${KITE_DECAL_COMMON}" KITE_DECAL_TILE_CULL_CS_SOURCE "${KITE_DECAL_TILE_CULL_CS_SOURCE}")
string(REPLACE "\n" "\n)KITE_DECAL_CULL\"\nR\"KITE_DECAL_CULL(" KITE_DECAL_TILE_CULL_CS_SOURCE "${KITE_DECAL_TILE_CULL_CS_SOURCE}")
configure_file(src/DecalTileCullCSSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/DecalTileCullCSSource.hpp" @ONLY)

set(decal_project_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/DecalProjectCS.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${decal_project_source}" "${decal_common}")
file(READ "${decal_project_source}" KITE_DECAL_PROJECT_CS_SOURCE)
string(REPLACE "#include \"DecalCommon.hlsli\"" "${KITE_DECAL_COMMON}" KITE_DECAL_PROJECT_CS_SOURCE "${KITE_DECAL_PROJECT_CS_SOURCE}")
string(REPLACE "\n" "\n)KITE_DECAL_PROJ\"\nR\"KITE_DECAL_PROJ(" KITE_DECAL_PROJECT_CS_SOURCE "${KITE_DECAL_PROJECT_CS_SOURCE}")
configure_file(src/DecalProjectCSSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/DecalProjectCSSource.hpp" @ONLY)

set(decal_clear_corr_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/DecalClearCorrespondenceCS.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${decal_clear_corr_source}")
file(READ "${decal_clear_corr_source}" KITE_DECAL_CLEAR_CORRESPONDENCE_CS_SOURCE)
string(REPLACE "\n" "\n)KITE_DEC_CLR\"\nR\"KITE_DEC_CLR(" KITE_DECAL_CLEAR_CORRESPONDENCE_CS_SOURCE "${KITE_DECAL_CLEAR_CORRESPONDENCE_CS_SOURCE}")
configure_file(src/DecalClearCorrespondenceCSSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/DecalClearCorrespondenceCSSource.hpp" @ONLY)

set(octahedral_prefilter_source "${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/OctahedralPrefilter.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${octahedral_prefilter_source}")
file(READ "${octahedral_prefilter_source}" KITE_OCTAHEDRAL_PREFILTER_SOURCE)
string(REPLACE "\n" "\n)KITE_OCT_PREF\"\nR\"KITE_OCT_PREF(" KITE_OCTAHEDRAL_PREFILTER_SOURCE "${KITE_OCTAHEDRAL_PREFILTER_SOURCE}")
configure_file(src/OctahedralPrefilterSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/OctahedralPrefilterSource.hpp" @ONLY)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${vfx_uber_source}" "${vfx_pull_common}")
file(READ "${vfx_uber_source}" KITE_NATIVE_VFX)
string(REPLACE "#include \"VFXVertexPullCommon.hlsli\"" "${KITE_NATIVE_VFX_PULL_COMMON}" KITE_NATIVE_VFX "${KITE_NATIVE_VFX}")
string(REPLACE "#include \"FroxelFogCommon.hlsli\"" "${KITE_NATIVE_FROXEL}" KITE_NATIVE_VFX "${KITE_NATIVE_VFX}")
string(REPLACE "#include \"DDGICommon.hlsli\"" "${KITE_NATIVE_DDGI}" KITE_NATIVE_VFX "${KITE_NATIVE_VFX}")
string(REPLACE "\n" "\n)KITEVFX\"\nR\"KITEVFX(" KITE_NATIVE_VFX "${KITE_NATIVE_VFX}")
configure_file(src/NativeVFXShaderSource.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/NativeVFXShaderSource.hpp" @ONLY)

add_library(KiteSceneRendering STATIC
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
    src/Passes/DecalBufferPass.cpp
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
add_library(Kite::SceneRendering ALIAS KiteSceneRendering)

target_include_directories(KiteSceneRendering
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/generated"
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
