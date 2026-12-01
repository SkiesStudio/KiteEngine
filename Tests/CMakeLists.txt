add_executable(AxleLocalShadowRenderingTests EXCLUDE_FROM_ALL src/Test_LocalShadowRendering.cpp)
target_link_libraries(AxleLocalShadowRenderingTests PRIVATE Axle::SceneRendering Axle::Scene)
option(AXLE_ENABLE_LOCAL_SHADOW_GPU_TESTS "Register physical local shadow map tests" OFF)
if(AXLE_ENABLE_LOCAL_SHADOW_GPU_TESTS)
    foreach(backend dx12 vulkan)
        add_test(NAME LocalShadowGPU_${backend} COMMAND $<TARGET_FILE:AxleLocalShadowRenderingTests> ${backend} "${CMAKE_CURRENT_BINARY_DIR}/LocalShadows/$<CONFIG>/${backend}")
        set_tests_properties(LocalShadowGPU_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "lighting;gpu" RUN_SERIAL TRUE TIMEOUT 180)
    endforeach()
endif()
if(WIN32)
    add_custom_command(TARGET AxleLocalShadowRenderingTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleLocalShadowRenderingTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleLocalShadowRenderingTests>/dxil.dll")
endif()
add_executable(AxleLocalShadowTests EXCLUDE_FROM_ALL src/Test_LocalShadows.cpp)
target_link_libraries(AxleLocalShadowTests PRIVATE Axle::Renderer)
add_test(NAME LocalShadowTests COMMAND $<TARGET_FILE:AxleLocalShadowTests>)
set_tests_properties(LocalShadowTests PROPERTIES LABELS "lighting;cpu" TIMEOUT 30)
add_executable(AxleStaticPluginLifetimeTests EXCLUDE_FROM_ALL src/Test_StaticPluginLifetime.cpp)
target_link_libraries(AxleStaticPluginLifetimeTests PRIVATE Axle::PluginRuntime)
add_test(NAME StaticPluginLifetimeTests COMMAND $<TARGET_FILE:AxleStaticPluginLifetimeTests>)
add_executable(AxleArchitectureStressTests EXCLUDE_FROM_ALL src/ArchitectureStressMain.cpp)
target_link_libraries(AxleArchitectureStressTests PRIVATE Axle::Physics Axle::SceneData)
add_test(NAME ArchitectureStressTests COMMAND $<TARGET_FILE:AxleArchitectureStressTests>)
set_tests_properties(ArchitectureStressTests PROPERTIES LABELS "architecture;ecs-jobs;physics;cpu" TIMEOUT 120)
add_executable(AxleMaterialGraphTests EXCLUDE_FROM_ALL src/Test_MaterialGraph.cpp)
target_link_libraries(AxleMaterialGraphTests PRIVATE Axle::Asset)
add_test(NAME MaterialGraphTests COMMAND $<TARGET_FILE:AxleMaterialGraphTests>
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.axleasset"
    "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraph/$<CONFIG>")
set_tests_properties(MaterialGraphTests PROPERTIES LABELS "asset;material;cpu" TIMEOUT 30)
add_executable(AxleEnvironmentBakeTests EXCLUDE_FROM_ALL src/Test_EnvironmentBake.cpp)
target_link_libraries(AxleEnvironmentBakeTests PRIVATE Axle::Renderer)
add_test(NAME EnvironmentBakeTests COMMAND $<TARGET_FILE:AxleEnvironmentBakeTests>)
set_tests_properties(EnvironmentBakeTests PROPERTIES LABELS "environment;lighting;cpu" TIMEOUT 90)
add_executable(AxleEnvironmentRenderingTests EXCLUDE_FROM_ALL
    src/Test_EnvironmentRendering.cpp rendering/Test_M15_OcclusionRendering.cpp
    rendering/Test_M15_OcclusionSurfaceRendering.cpp rendering/Test_M15_HiZRendering.cpp
    rendering/Test_M15_ReflectionCaptureRendering.cpp rendering/Test_M15_FroxelFogRendering.cpp
    rendering/Test_M15_DDGIRendering.cpp rendering/Test_M15_PostTemporalRendering.cpp
    rendering/Test_M15_AdvancedMaterialRendering.cpp)
target_include_directories(AxleEnvironmentRenderingTests PRIVATE rendering)
target_link_libraries(AxleEnvironmentRenderingTests PRIVATE Axle::SceneRendering Axle::Scene AxleRenderContractOracles glad glfw)
target_compile_definitions(AxleEnvironmentRenderingTests PRIVATE
    AXLE_GTAO_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/GTAO.hlsl"
    AXLE_HIZ_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/HiZ.hlsl")
option(AXLE_ENABLE_ENVIRONMENT_GPU_TESTS "Register physical D3D12/Vulkan/OpenGL HDR and IBL tests" OFF)
if(AXLE_ENABLE_ENVIRONMENT_GPU_TESTS)
    foreach(backend dx12 vulkan gl)
        add_test(NAME EnvironmentGPU_${backend} COMMAND $<TARGET_FILE:AxleEnvironmentRenderingTests> ${backend} "${CMAKE_CURRENT_BINARY_DIR}/Environment/$<CONFIG>/${backend}")
        set_tests_properties(EnvironmentGPU_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "environment;lighting;gpu" RUN_SERIAL TRUE TIMEOUT 180)
    endforeach()
endif()
if(WIN32)
    add_custom_command(TARGET AxleEnvironmentRenderingTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleEnvironmentRenderingTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleEnvironmentRenderingTests>/dxil.dll")
endif()
add_executable(AxleCascadedShadowMapTests EXCLUDE_FROM_ALL src/Test_CascadedShadowMap.cpp)
target_link_libraries(AxleCascadedShadowMapTests PRIVATE Axle::Renderer)
add_test(NAME CascadedShadowMapTests COMMAND $<TARGET_FILE:AxleCascadedShadowMapTests>)
set_tests_properties(CascadedShadowMapTests PROPERTIES LABELS "renderer;lighting;cpu" TIMEOUT 30)
add_executable(AxleCascadedShadowRenderingTests EXCLUDE_FROM_ALL src/Test_CascadedShadowRendering.cpp)
target_link_libraries(AxleCascadedShadowRenderingTests PRIVATE Axle::SceneRendering Axle::Scene)
option(AXLE_ENABLE_CASCADE_GPU_TESTS "Register physical D3D12/Vulkan cascaded shadow tests" OFF)
if(AXLE_ENABLE_CASCADE_GPU_TESTS)
    foreach(backend dx12 vulkan)
        add_test(NAME CascadedShadowGPU_${backend} COMMAND $<TARGET_FILE:AxleCascadedShadowRenderingTests> ${backend} "${CMAKE_CURRENT_BINARY_DIR}/CascadedShadows/$<CONFIG>/${backend}")
        set_tests_properties(CascadedShadowGPU_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "lighting;gpu" RUN_SERIAL TRUE TIMEOUT 180)
    endforeach()
endif()
if(WIN32)
    add_custom_command(TARGET AxleCascadedShadowRenderingTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleCascadedShadowRenderingTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleCascadedShadowRenderingTests>/dxil.dll")
endif()
add_executable(AxleSkinnedRenderingTests EXCLUDE_FROM_ALL src/Test_SkinnedRenderingGPU.cpp)
target_link_libraries(AxleSkinnedRenderingTests PRIVATE Axle::SceneRendering Axle::Scene Axle::Cooker glad glfw)
target_compile_definitions(AxleSkinnedRenderingTests PRIVATE
    AXLE_FORWARD_PBR_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ForwardPBR.hlsl"
    AXLE_SKINNING_COMMON_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SkinningCommon.hlsli"
    AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
option(AXLE_ENABLE_SKINNED_GPU_TESTS "Register physical D3D12/Vulkan skinned rendering tests" OFF)
if(AXLE_ENABLE_SKINNED_GPU_TESTS)
    foreach(backend dx12 vulkan)
        add_test(NAME SkinnedGPU_${backend} COMMAND $<TARGET_FILE:AxleSkinnedRenderingTests> ${backend})
        set_tests_properties(SkinnedGPU_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "animation;render;gpu" RUN_SERIAL TRUE TIMEOUT 180)
    endforeach()
endif()
if(WIN32)
    add_custom_command(TARGET AxleSkinnedRenderingTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleSkinnedRenderingTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleSkinnedRenderingTests>/dxil.dll")
endif()

add_executable(AxleDetachedRuntimeAnimationTests EXCLUDE_FROM_ALL src/Test_DetachedRuntimeAnimation.cpp)
target_link_libraries(AxleDetachedRuntimeAnimationTests PRIVATE
    Axle::Core Axle::Asset Axle::Cooker Axle::Animation Axle::Project Axle::RHI Axle::Renderer Axle::Scene Axle::SceneRendering)
add_dependencies(AxleDetachedRuntimeAnimationTests AxleRuntime AxleRuntimeScripts)
target_compile_definitions(AxleDetachedRuntimeAnimationTests PRIVATE
    AXLE_DETACHED_RUNTIME_DIR="$<TARGET_FILE_DIR:AxleRuntime>"
    AXLE_DETACHED_RUNTIME_EXE="$<TARGET_FILE:AxleRuntime>")
add_test(NAME AnimationDetachedCookUnitTests COMMAND $<TARGET_FILE:AxleDetachedRuntimeAnimationTests> cook)
set_tests_properties(AnimationDetachedCookUnitTests PROPERTIES LABELS "animation;asset;cpu" TIMEOUT 60)

add_executable(AxleAnimationC11ReferenceTests EXCLUDE_FROM_ALL src/Test_AnimationC11Reference.cpp)
target_link_libraries(AxleAnimationC11ReferenceTests PRIVATE
    Axle::Core Axle::Asset Axle::Cooker Axle::Animation Axle::Physics Axle::Project Axle::RHI Axle::Renderer Axle::Scene Axle::SceneRendering)
add_dependencies(AxleAnimationC11ReferenceTests AxleRuntime AxleRuntimeScripts)
target_compile_definitions(AxleAnimationC11ReferenceTests PRIVATE
    AXLE_DETACHED_RUNTIME_DIR="$<TARGET_FILE_DIR:AxleRuntime>"
    AXLE_DETACHED_RUNTIME_EXE="$<TARGET_FILE:AxleRuntime>")
if(MSVC)
    target_compile_options(AxleAnimationC11ReferenceTests PRIVATE /bigobj /FS)
endif()
add_test(NAME AnimationC11ReferenceCookUnitTests COMMAND $<TARGET_FILE:AxleAnimationC11ReferenceTests> cook)
set_tests_properties(AnimationC11ReferenceCookUnitTests PROPERTIES LABELS "animation;asset;cpu" TIMEOUT 120)

add_executable(AxleAnimationC12BenchmarkTests EXCLUDE_FROM_ALL src/Test_AnimationC12Benchmark.cpp)
target_link_libraries(AxleAnimationC12BenchmarkTests PRIVATE
    Axle::Core Axle::Asset Axle::Animation Axle::Physics Axle::Project Axle::RHI Axle::Renderer Axle::Scene)
target_compile_definitions(AxleAnimationC12BenchmarkTests PRIVATE
    AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(MSVC)
    target_compile_options(AxleAnimationC12BenchmarkTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET AxleAnimationC12BenchmarkTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleAnimationC12BenchmarkTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleAnimationC12BenchmarkTests>/dxil.dll")
endif()
add_test(NAME AnimationC12BenchmarkUnitTests COMMAND $<TARGET_FILE:AxleAnimationC12BenchmarkTests> cpu)
set_tests_properties(AnimationC12BenchmarkUnitTests PROPERTIES LABELS "animation;benchmark;cpu" TIMEOUT 120)
add_executable(AxleMaterialGraphCompilerTests EXCLUDE_FROM_ALL src/Test_MaterialGraphCompiler.cpp)
target_link_libraries(AxleMaterialGraphCompilerTests PRIVATE Axle::Asset Axle::SceneRendering Axle::Scene)
target_include_directories(AxleMaterialGraphCompilerTests PRIVATE src)
target_compile_definitions(AxleMaterialGraphCompilerTests PRIVATE AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
add_test(NAME MaterialGraphCompilerTests COMMAND $<TARGET_FILE:AxleMaterialGraphCompilerTests> policy
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.axleasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphCompiler/$<CONFIG>/policy")
set_tests_properties(MaterialGraphCompilerTests PROPERTIES LABELS "material;compiler;cpu" TIMEOUT 120)
add_executable(AxleMaterialGraphOpenGLPolicyTests EXCLUDE_FROM_ALL src/Test_MaterialGraphOpenGLPolicy.cpp)
target_link_libraries(AxleMaterialGraphOpenGLPolicyTests PRIVATE Axle::SceneRendering Axle::Scene)
add_test(NAME MaterialGraphOpenGLPolicyTests COMMAND $<TARGET_FILE:AxleMaterialGraphOpenGLPolicyTests>)
set_tests_properties(MaterialGraphOpenGLPolicyTests PROPERTIES LABELS "material;opengl;cpu" TIMEOUT 60)
option(AXLE_ENABLE_MATERIAL_GRAPH_GPU_TESTS "Register physical DX12/Vulkan graph compiler image tests" OFF)
add_executable(AxleMaterialGraphSlangTests EXCLUDE_FROM_ALL src/Test_MaterialGraphSlang.cpp)
target_link_libraries(AxleMaterialGraphSlangTests PRIVATE Axle::SceneRendering Axle::Scene)
target_include_directories(AxleMaterialGraphSlangTests PRIVATE src)
target_compile_definitions(AxleMaterialGraphSlangTests PRIVATE AXLE_EXPECT_SLANG=$<BOOL:${AXLE_ENABLE_SLANG}>
    AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
add_test(NAME MaterialGraphCompilerSelectionTests COMMAND $<TARGET_FILE:AxleMaterialGraphSlangTests> selection
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.axleasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphSlang/$<CONFIG>")
if(AXLE_ENABLE_SLANG)
    add_test(NAME MaterialGraphSlangTests COMMAND $<TARGET_FILE:AxleMaterialGraphSlangTests> policy
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.axleasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphSlang/$<CONFIG>")
    set_tests_properties(MaterialGraphSlangTests PROPERTIES LABELS "material;slang;cpu" TIMEOUT 120)
    if(AXLE_ENABLE_MATERIAL_GRAPH_GPU_TESTS)
        foreach(backend dx12 vulkan)
            add_test(NAME MaterialGraphSlangGPU_${backend} COMMAND $<TARGET_FILE:AxleMaterialGraphSlangTests> ${backend}
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.axleasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphSlang/$<CONFIG>")
            set_tests_properties(MaterialGraphSlangGPU_${backend} PROPERTIES LABELS "material;slang;gpu" RUN_SERIAL TRUE TIMEOUT 120)
        endforeach()
    endif()
endif()
set_tests_properties(MaterialGraphCompilerSelectionTests PROPERTIES LABELS "material;compiler;cpu" TIMEOUT 60)
add_executable(AxleMaterialGraphRuntimeTests EXCLUDE_FROM_ALL src/Test_MaterialGraphRuntime.cpp)
target_link_libraries(AxleMaterialGraphRuntimeTests PRIVATE Axle::SceneRendering Axle::Scene)
target_include_directories(AxleMaterialGraphRuntimeTests PRIVATE src)
target_compile_definitions(AxleMaterialGraphRuntimeTests PRIVATE AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
add_test(NAME MaterialGraphRuntimeTests COMMAND $<TARGET_FILE:AxleMaterialGraphRuntimeTests> policy
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.axleasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphRuntime/$<CONFIG>")
set_tests_properties(MaterialGraphRuntimeTests PROPERTIES LABELS "material;compiler;cpu" TIMEOUT 120)
add_executable(AxleMaterialGraphResourceTests EXCLUDE_FROM_ALL src/Test_MaterialGraphResources.cpp)
target_link_libraries(AxleMaterialGraphResourceTests PRIVATE Axle::SceneRendering Axle::Scene)
target_include_directories(AxleMaterialGraphResourceTests PRIVATE src)
target_compile_definitions(AxleMaterialGraphResourceTests PRIVATE AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
add_test(NAME MaterialGraphResourceTests COMMAND $<TARGET_FILE:AxleMaterialGraphResourceTests> policy
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.axleasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphResources/$<CONFIG>")
set_tests_properties(MaterialGraphResourceTests PROPERTIES LABELS "material;resource;cpu" TIMEOUT 120)
if(AXLE_ENABLE_MATERIAL_GRAPH_GPU_TESTS)
    foreach(backend dx12 vulkan)
        add_test(NAME MaterialGraphResourceGPU_${backend} COMMAND $<TARGET_FILE:AxleMaterialGraphResourceTests> ${backend}
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.axleasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphResources/$<CONFIG>")
        set_tests_properties(MaterialGraphResourceGPU_${backend} PROPERTIES LABELS "material;resource;gpu" RUN_SERIAL TRUE TIMEOUT 120)
        add_test(NAME MaterialGraphRuntimeGPU_${backend} COMMAND $<TARGET_FILE:AxleMaterialGraphRuntimeTests> ${backend}
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.axleasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphRuntime/$<CONFIG>")
        set_tests_properties(MaterialGraphRuntimeGPU_${backend} PROPERTIES LABELS "material;gpu" RUN_SERIAL TRUE TIMEOUT 120)
        add_test(NAME MaterialGraphGPU_${backend} COMMAND $<TARGET_FILE:AxleMaterialGraphCompilerTests> ${backend}
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.axleasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphCompiler/$<CONFIG>/${backend}")
        set_tests_properties(MaterialGraphGPU_${backend} PROPERTIES LABELS "material;gpu" RUN_SERIAL TRUE TIMEOUT 120)
    endforeach()
endif()
if(WIN32)
    add_custom_command(TARGET AxleMaterialGraphSlangTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphSlangTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphSlangTests>/dxil.dll")
    add_custom_command(TARGET AxleMaterialGraphOpenGLPolicyTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphOpenGLPolicyTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphOpenGLPolicyTests>/dxil.dll")
    add_custom_command(TARGET AxleMaterialGraphResourceTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphResourceTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphResourceTests>/dxil.dll")
    add_custom_command(TARGET AxleMaterialGraphRuntimeTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphRuntimeTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphRuntimeTests>/dxil.dll")
    add_custom_command(TARGET AxleMaterialGraphCompilerTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/Engine/Resources" "${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>/Resources"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphCompilerTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphCompilerTests>/dxil.dll")
endif()
if(NOT AXLE_BUILD_EDITOR)
    add_executable(AxlePluginFoundationTests EXCLUDE_FROM_ALL src/Test_PluginFoundation.cpp)
    target_link_libraries(AxlePluginFoundationTests PRIVATE Axle::Plugin Axle::Project)
    add_test(NAME PluginFoundationTests COMMAND $<TARGET_FILE:AxlePluginFoundationTests>)
    add_custom_target(AxleAllTests DEPENDS AxleLocalShadowRenderingTests AxleLocalShadowTests AxleEnvironmentRenderingTests AxleEnvironmentBakeTests AxleCascadedShadowRenderingTests AxlePluginFoundationTests AxleStaticPluginLifetimeTests AxleArchitectureStressTests AxleMaterialGraphTests AxleCascadedShadowMapTests AxleMaterialGraphCompilerTests AxleMaterialGraphRuntimeTests AxleMaterialGraphResourceTests AxleMaterialGraphSlangTests AxleMaterialGraphOpenGLPolicyTests)
    return()
endif()

# Dedicated Test Executable for Automated Verifications
add_executable(AxleTests EXCLUDE_FROM_ALL
    src/Test.cpp
    src/Test_Milestone1.cpp
    src/Test_Milestone2.cpp
    src/Test_Milestone3.cpp
    src/Test_Milestone4.cpp
    src/Test_Milestone5.cpp
    src/Test_Milestone6.cpp
    src/Test_Milestone7.cpp
    src/Test_Milestone8_Part1.cpp
    src/Test_Milestone8_Part2.cpp
    src/Test_Milestone8_Part3.cpp
    src/Test_Milestone8_Part4.cpp
    src/Test_Milestone9.cpp
    src/Test_Milestone10.cpp
    src/Test_MaterialRendering.cpp
    src/Test_MaterialMeshImport.cpp
    src/Test_MaterialAcceptance.cpp
    src/Test_VFXRendering.cpp
    src/Test_AssetInspectorLifetimeGPU.cpp
)

if (MSVC)
    target_compile_options(AxleTests PRIVATE /bigobj /FS)
endif()

# Tests own their writable workspace; fixture source data is never an Editor asset root.
set(AXLE_TEST_WORKSPACE "${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
add_custom_target(AxleTestResources
    COMMAND ${CMAKE_COMMAND} -E make_directory "${AXLE_TEST_WORKSPACE}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Assets" "${AXLE_TEST_WORKSPACE}/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/Engine/Resources" "${AXLE_TEST_WORKSPACE}/Resources"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "${AXLE_TEST_WORKSPACE}/dxcompiler.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "${AXLE_TEST_WORKSPACE}/dxil.dll"
    VERBATIM)

# Demo scripts belong to fixture tests, not the production Editor/Runtime module.
file(GLOB AXLE_FIXTURE_SCRIPT_HEADERS "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Assets/scripts/*.hpp")
set(AXLE_FIXTURE_INCLUDES "// Generated test-fixture script includes\n")
foreach(script IN LISTS AXLE_FIXTURE_SCRIPT_HEADERS)
    string(APPEND AXLE_FIXTURE_INCLUDES "#include \"${script}\"\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/AutoScripts.inc" CONTENT "${AXLE_FIXTURE_INCLUDES}")
add_library(AxleTestScripts SHARED EXCLUDE_FROM_ALL "${CMAKE_SOURCE_DIR}/Editor/src/Scripts/ScriptsModule.cpp")
set_target_properties(AxleTestScripts PROPERTIES OUTPUT_NAME AxleScripts)
target_include_directories(AxleTestScripts PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" Fixtures/Assets/scripts)
target_compile_definitions(AxleTestScripts PRIVATE AXLE_SCRIPTS_DLL AXLE_SCRIPT_BUILD_DLL)
target_link_libraries(AxleTestScripts PRIVATE Axle::Scene)
add_dependencies(AxleTestScripts AxleTestResources)
add_custom_command(TARGET AxleTestScripts POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:AxleTestScripts>" "${AXLE_TEST_WORKSPACE}/$<TARGET_FILE_NAME:AxleTestScripts>"
    VERBATIM)
add_dependencies(AxleTests AxleTestResources AxleTestScripts)

target_include_directories(AxleTests PRIVATE
    src
    Fixtures/Assets/scripts
)

target_link_libraries(AxleTests PRIVATE
    Axle::Core
    Axle::Platform
    Axle::RHI
    Axle::Renderer
    Axle::Audio
    Axle::Asset
    Axle::UI
    Axle::UI2D
    Axle::Physics
    Axle::Scene
    Axle::ScriptTooling
    Axle::Project
    Axle::Spline
    Axle::Terrain
    Axle::TerrainEditor
    Axle::Animation
    Axle::VFX
)



# Dedicated CPU-Only Material Unit Test Target (Phase 38.3)
add_executable(AxleMaterialUnitTests EXCLUDE_FROM_ALL
    src/MaterialUnitTestMain.cpp
    src/Test_MaterialSerializationUnit.cpp
    src/Test_MaterialTextureSelectionUnit.cpp
    src/Test_MaterialBindingPlanUnit.cpp
    src/Test_MaterialProgramCacheUnit.cpp
    src/Test_ShaderDragDropUnit.cpp
    src/Test_MaterialAcceptance.cpp
)

target_include_directories(AxleMaterialUnitTests PRIVATE
    src
)

target_link_libraries(AxleMaterialUnitTests PRIVATE
    Axle::Core
    Axle::Platform
    Axle::Renderer
    Axle::Scene
    Axle::SceneRendering
)

if (MSVC)
    target_compile_options(AxleMaterialUnitTests PRIVATE /bigobj /FS)
endif()

add_test(NAME MaterialUnitTests COMMAND $<TARGET_FILE:AxleMaterialUnitTests>)

# Dedicated CPU-Only VFX Unit Test Target (Phase 39)
add_executable(AxleVFXUnitTests EXCLUDE_FROM_ALL
    src/VFXUnitTestMain.cpp
    src/Test_VFXAuthoringUnit.cpp
    src/Test_VFXDefinitionUnit.cpp
    src/Test_VFXPersistenceUnit.cpp
    src/Test_VFXDocumentUnit.cpp
    src/Test_VFXPreviewIsolationUnit.cpp
    src/Test_VFXPlaybackUnit.cpp
    src/Test_VFXRenderPlanUnit.cpp
    src/Test_VFXEventsAndMeshUnit.cpp
    src/Test_VFXScalabilityUnit.cpp
)

target_include_directories(AxleVFXUnitTests PRIVATE
    src
)

target_link_libraries(AxleVFXUnitTests PRIVATE
    Axle::Core
    Axle::Platform
    Axle::Renderer
    Axle::Asset
    Axle::VFX
    Axle::Scene
    Axle::UI
)

if (MSVC)
    target_compile_options(AxleVFXUnitTests PRIVATE /bigobj /FS)
endif()

add_test(NAME VFXUnitTests COMMAND $<TARGET_FILE:AxleVFXUnitTests>)

if(TARGET Axle::UI)
    add_executable(AxleEditorThemeTests EXCLUDE_FROM_ALL src/Test_EditorThemeAndIconsUnit.cpp)
    target_link_libraries(AxleEditorThemeTests PRIVATE Axle::Core Axle::UI)
    if(MSVC)
        target_compile_options(AxleEditorThemeTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleEditorThemeTests)
    add_test(NAME EditorThemeTests COMMAND $<TARGET_FILE:AxleEditorThemeTests>)
    set_tests_properties(EditorThemeTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "ui;cpu" TIMEOUT 30)

    add_executable(AxleEditorWidgetsTests EXCLUDE_FROM_ALL src/Test_EditorWidgetsUnit.cpp)
    target_link_libraries(AxleEditorWidgetsTests PRIVATE Axle::Core Axle::UI)
    if(MSVC)
        target_compile_options(AxleEditorWidgetsTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleEditorWidgetsTests)
    add_test(NAME EditorWidgetsTests COMMAND $<TARGET_FILE:AxleEditorWidgetsTests>)
    set_tests_properties(EditorWidgetsTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "ui;cpu" TIMEOUT 30)

    add_executable(AxleNodeCanvasUnitTests EXCLUDE_FROM_ALL src/Test_NodeCanvasUnit.cpp)
    target_link_libraries(AxleNodeCanvasUnitTests PRIVATE Axle::Core Axle::Asset Axle::UI)
    if(MSVC)
        target_compile_options(AxleNodeCanvasUnitTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleNodeCanvasUnitTests)
    add_test(NAME NodeCanvasUnitTests COMMAND $<TARGET_FILE:AxleNodeCanvasUnitTests>)
    set_tests_properties(NodeCanvasUnitTests PROPERTIES LABELS "ui;material;cpu" TIMEOUT 30)

    add_executable(AxleMaterialGraphStudioUnitTests EXCLUDE_FROM_ALL src/Test_MaterialGraphStudioUnit.cpp)
    target_include_directories(AxleMaterialGraphStudioUnitTests PRIVATE src)
    target_link_libraries(AxleMaterialGraphStudioUnitTests PRIVATE Axle::Core Axle::Asset Axle::Scene Axle::UI)
    target_compile_definitions(AxleMaterialGraphStudioUnitTests PRIVATE AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
    if(MSVC)
        target_compile_options(AxleMaterialGraphStudioUnitTests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET AxleMaterialGraphStudioUnitTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphStudioUnitTests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphStudioUnitTests>/dxil.dll")
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleMaterialGraphStudioUnitTests)
    add_test(NAME MaterialGraphStudioUnitTests COMMAND $<TARGET_FILE:AxleMaterialGraphStudioUnitTests>)
    set_tests_properties(MaterialGraphStudioUnitTests PROPERTIES LABELS "ui;material;cpu" TIMEOUT 120)

    add_executable(AxleVFXStudioTests EXCLUDE_FROM_ALL src/Test_VFXStudio.cpp)
    target_include_directories(AxleVFXStudioTests PRIVATE src)
    target_link_libraries(AxleVFXStudioTests PRIVATE Axle::Core Axle::Asset Axle::Scene Axle::VFX Axle::UI glad glfw)
    target_compile_definitions(AxleVFXStudioTests PRIVATE AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
    if(MSVC)
        target_compile_options(AxleVFXStudioTests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET AxleVFXStudioTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleVFXStudioTests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleVFXStudioTests>/dxil.dll")
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleVFXStudioTests)
    add_test(NAME VFXStudioTests COMMAND $<TARGET_FILE:AxleVFXStudioTests> --headless)
    set_tests_properties(VFXStudioTests PROPERTIES LABELS "vfx;ui;cpu" TIMEOUT 120)

    add_executable(AxleAnimationStudioTests EXCLUDE_FROM_ALL
        src/Test_AnimationStudioB11.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/DocumentGuard.cpp")
    target_include_directories(AxleAnimationStudioTests PRIVATE
        src
        "${CMAKE_SOURCE_DIR}/Editor/src")
    target_link_libraries(AxleAnimationStudioTests PRIVATE
        Axle::Core
        Axle::Asset
        Axle::Animation
        Axle::Project
        Axle::Scene
        Axle::UI
        glad
        glfw)
    target_compile_definitions(AxleAnimationStudioTests PRIVATE
        AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>"
        AXLE_ANIMATION_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Animation")
    if(MSVC)
        target_compile_options(AxleAnimationStudioTests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET AxleAnimationStudioTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleAnimationStudioTests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleAnimationStudioTests>/dxil.dll")
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleAnimationStudioTests)
    add_test(NAME AnimationStudioUnitTests COMMAND $<TARGET_FILE:AxleAnimationStudioTests> cpu)
    set_tests_properties(AnimationStudioUnitTests PROPERTIES LABELS "animation;ui;cpu" TIMEOUT 120)

    add_executable(AxleAnimationStudioB12Tests EXCLUDE_FROM_ALL
        src/Test_AnimationStudioB12.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/DocumentGuard.cpp")
    target_include_directories(AxleAnimationStudioB12Tests PRIVATE
        src
        "${CMAKE_SOURCE_DIR}/Editor/src")
    target_link_libraries(AxleAnimationStudioB12Tests PRIVATE
        Axle::Core
        Axle::Asset
        Axle::Animation
        Axle::Project
        Axle::Scene
        Axle::UI
        glad
        glfw)
    target_compile_definitions(AxleAnimationStudioB12Tests PRIVATE
        AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>"
        AXLE_ANIMATION_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Animation")
    if(MSVC)
        target_compile_options(AxleAnimationStudioB12Tests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET AxleAnimationStudioB12Tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleAnimationStudioB12Tests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleAnimationStudioB12Tests>/dxil.dll")
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleAnimationStudioB12Tests)
    add_test(NAME AnimationStudioB12UnitTests COMMAND $<TARGET_FILE:AxleAnimationStudioB12Tests> cpu)
    set_tests_properties(AnimationStudioB12UnitTests PROPERTIES LABELS "animation;ui;cpu" TIMEOUT 120)

    add_executable(AxleAnimationStudioB21Tests EXCLUDE_FROM_ALL
        src/Test_AnimationStudioB21.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/DocumentGuard.cpp")
    target_include_directories(AxleAnimationStudioB21Tests PRIVATE
        src
        "${CMAKE_SOURCE_DIR}/Editor/src")
    target_link_libraries(AxleAnimationStudioB21Tests PRIVATE
        Axle::Core
        Axle::Asset
        Axle::Animation
        Axle::Project
        Axle::Scene
        Axle::UI
        glad
        glfw)
    target_compile_definitions(AxleAnimationStudioB21Tests PRIVATE
        AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>"
        AXLE_ANIMATION_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Animation")
    if(MSVC)
        target_compile_options(AxleAnimationStudioB21Tests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET AxleAnimationStudioB21Tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleAnimationStudioB21Tests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleAnimationStudioB21Tests>/dxil.dll")
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleAnimationStudioB21Tests)
    add_test(NAME AnimationStudioB21UnitTests COMMAND $<TARGET_FILE:AxleAnimationStudioB21Tests> cpu)
    set_tests_properties(AnimationStudioB21UnitTests PROPERTIES LABELS "animation;ui;cpu" TIMEOUT 120)

    add_executable(AxleAnimationStudioB22Tests EXCLUDE_FROM_ALL
        src/Test_AnimationStudioB22.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/DocumentGuard.cpp")
    target_include_directories(AxleAnimationStudioB22Tests PRIVATE
        src
        "${CMAKE_SOURCE_DIR}/Editor/src")
    target_link_libraries(AxleAnimationStudioB22Tests PRIVATE
        Axle::Core
        Axle::Asset
        Axle::Cooker
        Axle::Animation
        Axle::Project
        Axle::Scene
        Axle::UI
        glad
        glfw)
    target_compile_definitions(AxleAnimationStudioB22Tests PRIVATE
        AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>"
        AXLE_ANIMATION_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Animation")
    if(MSVC)
        target_compile_options(AxleAnimationStudioB22Tests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET AxleAnimationStudioB22Tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleAnimationStudioB22Tests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleAnimationStudioB22Tests>/dxil.dll")
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleAnimationStudioB22Tests)
    add_test(NAME AnimationStudioB22UnitTests COMMAND $<TARGET_FILE:AxleAnimationStudioB22Tests> cpu)
    set_tests_properties(AnimationStudioB22UnitTests PROPERTIES LABELS "animation;ui;cpu" TIMEOUT 120)

    add_executable(AxleMaterialGraphStudioGPUTests EXCLUDE_FROM_ALL src/Test_MaterialGraphStudioGPU.cpp)
    target_include_directories(AxleMaterialGraphStudioGPUTests PRIVATE src)
    target_link_libraries(AxleMaterialGraphStudioGPUTests PRIVATE Axle::Core Axle::Asset Axle::Scene Axle::UI glad glfw)
    target_compile_definitions(AxleMaterialGraphStudioGPUTests PRIVATE AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
    if(MSVC)
        target_compile_options(AxleMaterialGraphStudioGPUTests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET AxleMaterialGraphStudioGPUTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphStudioGPUTests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphStudioGPUTests>/dxil.dll")
    endif()
    if(AXLE_ENABLE_MATERIAL_GRAPH_GPU_TESTS)
        foreach(backend dx12 vulkan)
            add_test(NAME MaterialGraphStudioGPU_${backend} COMMAND $<TARGET_FILE:AxleMaterialGraphStudioGPUTests> ${backend})
            set_tests_properties(MaterialGraphStudioGPU_${backend} PROPERTIES LABELS "ui;material;gpu" RUN_SERIAL TRUE TIMEOUT 120)
        endforeach()
    endif()

    add_executable(AxleMaterialGraphAcceptanceTests EXCLUDE_FROM_ALL src/Test_MaterialGraphAcceptance.cpp)
    target_include_directories(AxleMaterialGraphAcceptanceTests PRIVATE src)
    target_link_libraries(AxleMaterialGraphAcceptanceTests PRIVATE Axle::Core Axle::Asset Axle::Cooker Axle::Project Axle::Scene Axle::UI glad glfw)
    target_compile_definitions(AxleMaterialGraphAcceptanceTests PRIVATE
        AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>"
        AXLE_MATERIAL_GRAPH_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph")
    if(MSVC)
        target_compile_options(AxleMaterialGraphAcceptanceTests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET AxleMaterialGraphAcceptanceTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphAcceptanceTests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleMaterialGraphAcceptanceTests>/dxil.dll")
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleMaterialGraphAcceptanceTests)
    if(AXLE_ENABLE_MATERIAL_GRAPH_GPU_TESTS)
        foreach(backend dx12 vulkan)
            add_test(NAME MaterialGraphAcceptanceGPU_${backend} COMMAND $<TARGET_FILE:AxleMaterialGraphAcceptanceTests> ${backend})
            set_tests_properties(MaterialGraphAcceptanceGPU_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "ui;material;gpu" RUN_SERIAL TRUE TIMEOUT 240)
        endforeach()
    endif()
endif()



# Pure-CPU VFX foundation tests: links ONLY Axle::VFX (and transitively Core + Asset).
add_executable(AxleVFXCoreTests EXCLUDE_FROM_ALL src/VFXCoreTestMain.cpp)
target_include_directories(AxleVFXCoreTests PRIVATE src)
target_compile_definitions(AxleVFXCoreTests PRIVATE AXLE_VFX_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(AxleVFXCoreTests PRIVATE Axle::VFX)
if(MSVC)
    target_compile_options(AxleVFXCoreTests PRIVATE /bigobj /FS)
endif()
add_test(NAME VFXCoreTests COMMAND $<TARGET_FILE:AxleVFXCoreTests>)
set_tests_properties(VFXCoreTests PROPERTIES LABELS "vfx;cpu" TIMEOUT 30)

# Permanent AssetInspector D3D12 descriptor/texture retirement regression (isolated from VFX).
add_executable(AxleAssetInspectorGPUTests EXCLUDE_FROM_ALL src/AssetInspectorGPUTestMain.cpp src/Test_AssetInspectorLifetimeGPU.cpp)
target_include_directories(AxleAssetInspectorGPUTests PRIVATE src)
target_link_libraries(AxleAssetInspectorGPUTests PRIVATE Axle::Scene Axle::Asset Axle::UI)
if(MSVC)
    target_compile_options(AxleAssetInspectorGPUTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET AxleAssetInspectorGPUTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll $<TARGET_FILE_DIR:AxleAssetInspectorGPUTests>/dxcompiler.dll
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll $<TARGET_FILE_DIR:AxleAssetInspectorGPUTests>/dxil.dll)
endif()

# Opt-in physical GPU verification. CPU-only environments never silently substitute a mock.
add_executable(AxleVFXGPUTests EXCLUDE_FROM_ALL src/VFXGPUTestMain.cpp src/Test_VFXRendering.cpp src/Test_AssetInspectorLifetimeGPU.cpp)
target_include_directories(AxleVFXGPUTests PRIVATE src)
target_link_libraries(AxleVFXGPUTests PRIVATE Axle::Scene Axle::VFX Axle::Asset Axle::UI)
target_compile_definitions(AxleVFXGPUTests PRIVATE AXLE_VFX_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(WIN32)
    add_custom_command(TARGET AxleVFXGPUTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll $<TARGET_FILE_DIR:AxleVFXGPUTests>/dxcompiler.dll
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll $<TARGET_FILE_DIR:AxleVFXGPUTests>/dxil.dll)
endif()

add_executable(AxleRHIIndirectTests EXCLUDE_FROM_ALL src/Test_RHIIndirectFoundation.cpp)
target_link_libraries(AxleRHIIndirectTests PRIVATE Axle::Core Axle::RHI Axle::Renderer)
if(WIN32)
    add_custom_command(TARGET AxleRHIIndirectTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll $<TARGET_FILE_DIR:AxleRHIIndirectTests>/dxcompiler.dll
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll $<TARGET_FILE_DIR:AxleRHIIndirectTests>/dxil.dll)
endif()

option(AXLE_ENABLE_VFX_GPU_TESTS "Register physical DX12/Vulkan VFX readback tests" OFF)
if(AXLE_ENABLE_VFX_GPU_TESTS)
    foreach(backend D3D12 Vulkan)
        add_test(NAME VFXGPU_${backend} COMMAND $<TARGET_FILE:AxleVFXGPUTests>)
        set_tests_properties(VFXGPU_${backend} PROPERTIES ENVIRONMENT "AXLE_VFX_TEST_BACKEND=${backend}" LABELS "gpu;vfx" RUN_SERIAL TRUE)
    endforeach()
endif()
add_test(NAME RHIIndirectFoundation_D3D12 COMMAND $<TARGET_FILE:AxleRHIIndirectTests> dx12)
add_test(NAME RHIIndirectFoundation_Vulkan COMMAND $<TARGET_FILE:AxleRHIIndirectTests> vulkan)
set_tests_properties(RHIIndirectFoundation_D3D12 RHIIndirectFoundation_Vulkan PROPERTIES LABELS "gpu;rhi;indirect;m23" RUN_SERIAL TRUE TIMEOUT 60)

add_executable(AxleDetachedRuntimeVFXTests EXCLUDE_FROM_ALL src/Test_DetachedRuntimeVFX.cpp)
target_link_libraries(AxleDetachedRuntimeVFXTests PRIVATE
    Axle::Core Axle::Asset Axle::Cooker Axle::VFX Axle::Project Axle::RHI Axle::Renderer Axle::Scene)
add_dependencies(AxleDetachedRuntimeVFXTests AxleRuntime AxleRuntimeScripts)
target_compile_definitions(AxleDetachedRuntimeVFXTests PRIVATE
    AXLE_DETACHED_RUNTIME_DIR="$<TARGET_FILE_DIR:AxleRuntime>"
    AXLE_DETACHED_RUNTIME_EXE="$<TARGET_FILE:AxleRuntime>"
    AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(MSVC)
    target_compile_options(AxleDetachedRuntimeVFXTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET AxleDetachedRuntimeVFXTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleDetachedRuntimeVFXTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleDetachedRuntimeVFXTests>/dxil.dll")
endif()
add_test(NAME DetachedRuntimeVFXTests COMMAND $<TARGET_FILE:AxleDetachedRuntimeVFXTests> cook)
set_tests_properties(DetachedRuntimeVFXTests PROPERTIES LABELS "vfx;asset;cpu" TIMEOUT 180)

add_executable(AxleVFXBenchmarkTests EXCLUDE_FROM_ALL src/Test_VFXBenchmark.cpp)
target_link_libraries(AxleVFXBenchmarkTests PRIVATE
    Axle::Core Axle::Asset Axle::VFX Axle::Physics Axle::Project Axle::RHI Axle::Renderer Axle::Scene Axle::SceneRendering)
target_compile_definitions(AxleVFXBenchmarkTests PRIVATE
    AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders"
    AXLE_VFX_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(MSVC)
    target_compile_options(AxleVFXBenchmarkTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET AxleVFXBenchmarkTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleVFXBenchmarkTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleVFXBenchmarkTests>/dxil.dll")
endif()
add_test(NAME VFXBenchmarkTests COMMAND $<TARGET_FILE:AxleVFXBenchmarkTests> cpu)
set_tests_properties(VFXBenchmarkTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "vfx;benchmark;cpu" TIMEOUT 180)

# Pure-CPU Animation foundation tests: links ONLY Axle::Animation (and transitively Core + Asset).
add_executable(AxleAnimationCoreTests EXCLUDE_FROM_ALL src/AnimationCoreTestMain.cpp)
target_include_directories(AxleAnimationCoreTests PRIVATE src)
target_compile_definitions(AxleAnimationCoreTests PRIVATE AXLE_ANIMATION_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(AxleAnimationCoreTests PRIVATE Axle::Animation)
if(MSVC)
    target_compile_options(AxleAnimationCoreTests PRIVATE /bigobj /FS)
endif()
add_test(NAME AnimationCoreTests COMMAND $<TARGET_FILE:AxleAnimationCoreTests>)
set_tests_properties(AnimationCoreTests PROPERTIES LABELS "animation;cpu")

# Animation foundations run without application/window/graphics initialization.
add_executable(AxleAnimationUnitTests EXCLUDE_FROM_ALL src/AnimationUnitTestMain.cpp src/Test_AnimationCorrections.cpp src/Test_AnimationAssetCorrections.cpp src/Test_AnimationImporterCorrections.cpp src/Test_AnimationControllerCorrections.cpp src/Test_AnimationSceneCorrections.cpp src/Test_AnimationPackageCorrections.cpp src/Test_AnimationBakeValidation.cpp src/Test_AnimationDocumentUnit.cpp src/Test_AnimationBatch2.cpp src/Test_AnimationBatch3.cpp src/Test_AnimationBatch4.cpp src/Test_AnimationBatch5.cpp)
target_include_directories(AxleAnimationUnitTests PRIVATE src "${CMAKE_SOURCE_DIR}/ThirdParty/ufbx")
target_compile_definitions(AxleAnimationUnitTests PRIVATE AXLE_ANIMATION_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(AxleAnimationUnitTests PRIVATE Axle::Animation Axle::SceneRendering Axle::Scene Axle::Physics Axle::Cooker)
if(MSVC)
    target_compile_options(AxleAnimationUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME AnimationUnitTests COMMAND $<TARGET_FILE:AxleAnimationUnitTests>)
add_test(NAME AnimationHarnessFailure COMMAND $<TARGET_FILE:AxleAnimationUnitTests> --self-test-failure)
set_tests_properties(AnimationUnitTests AnimationHarnessFailure PROPERTIES LABELS "animation;cpu")
set_tests_properties(AnimationHarnessFailure PROPERTIES WILL_FAIL TRUE)

add_executable(AxleProjectUnitTests EXCLUDE_FROM_ALL src/Test_ProjectStartup.cpp)
target_include_directories(AxleProjectUnitTests PRIVATE src "${CMAKE_SOURCE_DIR}/Editor/src")
target_link_libraries(AxleProjectUnitTests PRIVATE Axle::Project Axle::Scene Axle::UI)
add_test(NAME ProjectStartupTests COMMAND $<TARGET_FILE:AxleProjectUnitTests>)

add_executable(AxlePluginFoundationTests EXCLUDE_FROM_ALL src/Test_PluginFoundation.cpp)
target_link_libraries(AxlePluginFoundationTests PRIVATE Axle::Plugin Axle::Project)
add_test(NAME PluginFoundationTests COMMAND $<TARGET_FILE:AxlePluginFoundationTests>)
set_tests_properties(PluginFoundationTests PROPERTIES LABELS "plugin;cpu")

add_executable(AxlePluginSelectionTests EXCLUDE_FROM_ALL src/Test_PluginSelectionModel.cpp)
target_link_libraries(AxlePluginSelectionTests PRIVATE Axle::Plugin)
add_test(NAME PluginSelectionTests COMMAND $<TARGET_FILE:AxlePluginSelectionTests>)
set_tests_properties(PluginSelectionTests PROPERTIES LABELS "plugin;cpu")

add_executable(AxlePluginsPanelWorkflowTests EXCLUDE_FROM_ALL src/Test_PluginsPanelWorkflow.cpp "${CMAKE_SOURCE_DIR}/Editor/src/PluginsPanel.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/ProjectPluginCreator.cpp")
target_include_directories(AxlePluginsPanelWorkflowTests PRIVATE src "${CMAKE_SOURCE_DIR}/Editor/src")
target_link_libraries(AxlePluginsPanelWorkflowTests PRIVATE Axle::Plugin Axle::Project Axle::Core Axle::UI)
add_test(NAME PluginsPanelWorkflowTests COMMAND $<TARGET_FILE:AxlePluginsPanelWorkflowTests>)
set_tests_properties(PluginsPanelWorkflowTests PROPERTIES LABELS "plugin;cpu")
add_executable(AxlePluginDocumentGuardTests EXCLUDE_FROM_ALL src/Test_PluginDocumentGuard.cpp "${CMAKE_SOURCE_DIR}/Editor/src/DocumentGuard.cpp")
target_include_directories(AxlePluginDocumentGuardTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src")
add_test(NAME PluginDocumentGuardTests COMMAND $<TARGET_FILE:AxlePluginDocumentGuardTests>)
add_executable(AxlePluginRestartTests EXCLUDE_FROM_ALL src/Test_PluginRestart.cpp "${CMAKE_SOURCE_DIR}/Editor/src/PluginRestart.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginRestartSnapshot.cpp")
target_include_directories(AxlePluginRestartTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src")
target_link_libraries(AxlePluginRestartTests PRIVATE Axle::Plugin)
add_test(NAME PluginRestartTests COMMAND $<TARGET_FILE:AxlePluginRestartTests>)
set_tests_properties(PluginRestartTests PROPERTIES LABELS "plugin;editor;native" TIMEOUT 30)
set_tests_properties(PluginDocumentGuardTests PROPERTIES LABELS "plugin;editor;cpu")

# Explicit baseline toolchain; failure probes must validate their exact cause.
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# Dedicated CPU-Only Asset Identity and Safe Persistence Test Target (AF-01)
add_executable(AxleAssetUnitTests EXCLUDE_FROM_ALL src/Test_AssetIdentityAndPersistence.cpp)
target_include_directories(AxleAssetUnitTests PRIVATE src)
target_link_libraries(AxleAssetUnitTests PRIVATE Axle::Asset Axle::Project Axle::Scene)
if (MSVC)
    target_compile_options(AxleAssetUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME AssetIdentityAndPersistenceTests COMMAND $<TARGET_FILE:AxleAssetUnitTests>)
set_tests_properties(AssetIdentityAndPersistenceTests PROPERTIES LABELS "asset;cpu" TIMEOUT 45)
add_test(NAME AssetHarnessFailure COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/verify_failure_probe.py" $<TARGET_FILE:AxleAssetUnitTests> --case asset-probe)
set_tests_properties(AssetHarnessFailure PROPERTIES LABELS "asset;cpu" TIMEOUT 15)

# Dedicated Headless Asset Registry and Format Unit Tests (AF-04)
add_executable(AxleAssetFormatUnitTests EXCLUDE_FROM_ALL src/Test_AssetUnit.cpp)
target_include_directories(AxleAssetFormatUnitTests PRIVATE src)
target_link_libraries(AxleAssetFormatUnitTests PRIVATE Axle::Core Axle::Asset Axle::Renderer Axle::Physics)
if (MSVC)
    target_compile_options(AxleAssetFormatUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME AssetFormatUnitTests COMMAND $<TARGET_FILE:AxleAssetFormatUnitTests>)
set_tests_properties(AssetFormatUnitTests PROPERTIES LABELS "asset;cpu" TIMEOUT 30)

# Dedicated Canonical Prefab Format & Serialization Unit Tests (M21-A0.2)
add_executable(AxlePrefabUnitTests EXCLUDE_FROM_ALL src/Test_PrefabUnit.cpp)
target_include_directories(AxlePrefabUnitTests PRIVATE src)
target_link_libraries(AxlePrefabUnitTests PRIVATE Axle::Core Axle::Asset Axle::SceneData Axle::Scene Axle::Physics)
if (MSVC)
    target_compile_options(AxlePrefabUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME PrefabUnitTests COMMAND $<TARGET_FILE:AxlePrefabUnitTests>)
set_tests_properties(PrefabUnitTests PROPERTIES LABELS "scene;asset;cpu" TIMEOUT 30)

# Dedicated Nested Prefabs, Variants, 3-ID & Scene Delta Unit Tests (M21-A0.3)
add_executable(AxlePrefabVariantUnitTests EXCLUDE_FROM_ALL src/Test_PrefabVariantUnit.cpp)
target_include_directories(AxlePrefabVariantUnitTests PRIVATE src)
target_link_libraries(AxlePrefabVariantUnitTests PRIVATE Axle::Core Axle::Asset Axle::SceneData Axle::Scene Axle::Physics)
if (MSVC)
    target_compile_options(AxlePrefabVariantUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME PrefabVariantUnitTests COMMAND $<TARGET_FILE:AxlePrefabVariantUnitTests>)
set_tests_properties(PrefabVariantUnitTests PROPERTIES LABELS "scene;asset;cpu" TIMEOUT 30)

# Dedicated CPU-Only Render Contracts & Always-Active Harness (P41-00)
add_executable(AxleRHIFoundationTests EXCLUDE_FROM_ALL rendering/RHIFoundationMain.cpp)
target_include_directories(AxleRHIFoundationTests PRIVATE rendering)
target_link_libraries(AxleRHIFoundationTests PRIVATE Axle::RHI Axle::Renderer Axle::UI glad glfw)
add_test(NAME RHIFoundationPolicy COMMAND $<TARGET_FILE:AxleRHIFoundationTests> policy)
set_tests_properties(RHIFoundationPolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)

add_executable(AxleRHIResourceTests EXCLUDE_FROM_ALL rendering/RHIResourceMain.cpp)
target_include_directories(AxleRHIResourceTests PRIVATE rendering)
target_link_libraries(AxleRHIResourceTests PRIVATE Axle::RHI)
add_test(NAME RHIResourcePolicy COMMAND $<TARGET_FILE:AxleRHIResourceTests> policy)
set_tests_properties(RHIResourcePolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)

add_executable(AxleRenderGraphTests EXCLUDE_FROM_ALL rendering/RenderGraphMain.cpp)
target_include_directories(AxleRenderGraphTests PRIVATE rendering)
target_link_libraries(AxleRenderGraphTests PRIVATE Axle::Renderer)
foreach(backend dx12 vulkan)
    add_test(NAME RenderGraphGPU_${backend} COMMAND $<TARGET_FILE:AxleRenderGraphTests> ${backend})
    set_tests_properties(RenderGraphGPU_${backend} PROPERTIES LABELS "render;gpu" RUN_SERIAL TRUE TIMEOUT 60)
endforeach()

add_executable(AxleBCnRuntimeUploadTests EXCLUDE_FROM_ALL rendering/BCnRuntimeUploadMain.cpp)
target_include_directories(AxleBCnRuntimeUploadTests PRIVATE rendering)
target_link_libraries(AxleBCnRuntimeUploadTests PRIVATE Axle::Renderer Axle::Asset Axle::RHI AxleBCnDecode glad glfw)
target_compile_definitions(AxleBCnRuntimeUploadTests PRIVATE AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET AxleBCnRuntimeUploadTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleBCnRuntimeUploadTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleBCnRuntimeUploadTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleBCnRuntimeUploadTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleBCnRuntimeUploadTests)
add_test(NAME BCnRuntimeUploadCPU COMMAND $<TARGET_FILE:AxleBCnRuntimeUploadTests> cpu)
set_tests_properties(BCnRuntimeUploadCPU PROPERTIES LABELS "render;bcn;cpu" TIMEOUT 30)
foreach(backend dx12 vulkan opengl)
    add_test(NAME BCnRuntimeUpload_${backend} COMMAND $<TARGET_FILE:AxleBCnRuntimeUploadTests> ${backend})
    set_tests_properties(BCnRuntimeUpload_${backend} PROPERTIES LABELS "render;bcn;gpu;${backend}" RUN_SERIAL TRUE TIMEOUT 60)
endforeach()

# Dedicated M21-B2.2 TextureCooker, .axletex & CookManifest Unit + GPU Tests
add_executable(AxleTextureCookerUnitTests EXCLUDE_FROM_ALL src/Test_TextureCookerUnit.cpp)
target_include_directories(AxleTextureCookerUnitTests PRIVATE src)
target_link_libraries(AxleTextureCookerUnitTests PRIVATE Axle::Cooker Axle::Asset Axle::Core AxleBCnDecode)
if(MSVC)
    target_compile_options(AxleTextureCookerUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleTextureCookerUnitTests)
add_test(NAME TextureCookerUnitTests COMMAND $<TARGET_FILE:AxleTextureCookerUnitTests>)
set_tests_properties(TextureCookerUnitTests PROPERTIES LABELS "cooker;bcn;cpu" TIMEOUT 60)

add_executable(AxleTextureGPUTests EXCLUDE_FROM_ALL rendering/TextureCookerGPUMain.cpp)
target_include_directories(AxleTextureGPUTests PRIVATE rendering)
target_link_libraries(AxleTextureGPUTests PRIVATE Axle::Cooker Axle::SceneRendering Axle::Scene Axle::Renderer Axle::Asset Axle::RHI AxleBCnDecode glad glfw)
if(WIN32)
    add_custom_command(TARGET AxleTextureGPUTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleTextureGPUTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleTextureGPUTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleTextureGPUTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleTextureGPUTests)
foreach(backend dx12 vulkan opengl)
    add_test(NAME AxleTextureGPU_${backend} COMMAND $<TARGET_FILE:AxleTextureGPUTests> ${backend})
    set_tests_properties(AxleTextureGPU_${backend} PROPERTIES LABELS "render;bcn;cooker;gpu;${backend}" RUN_SERIAL TRUE TIMEOUT 60)
endforeach()

# Dedicated M21-B3.1 Runtime .axleshader Hook & Zero-DXC Caller Tests
add_executable(AxleShaderPrewarmHookTests EXCLUDE_FROM_ALL rendering/ShaderPrewarmHookMain.cpp)
target_include_directories(AxleShaderPrewarmHookTests PRIVATE rendering "${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src")
target_link_libraries(AxleShaderPrewarmHookTests PRIVATE Axle::SceneRendering Axle::Scene Axle::Renderer Axle::Asset Axle::RHI glad glfw)
target_compile_definitions(AxleShaderPrewarmHookTests PRIVATE AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET AxleShaderPrewarmHookTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleShaderPrewarmHookTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleShaderPrewarmHookTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleShaderPrewarmHookTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleShaderPrewarmHookTests)
add_test(NAME ShaderPrewarmHookCPU COMMAND $<TARGET_FILE:AxleShaderPrewarmHookTests> cpu)
set_tests_properties(ShaderPrewarmHookCPU PROPERTIES LABELS "render;shader;cpu" TIMEOUT 30)
foreach(backend dx12 vulkan)
    add_test(NAME ShaderPrewarmHook_${backend} COMMAND $<TARGET_FILE:AxleShaderPrewarmHookTests> ${backend})
    set_tests_properties(ShaderPrewarmHook_${backend} PROPERTIES LABELS "render;shader;gpu;${backend}" RUN_SERIAL TRUE TIMEOUT 90)
endforeach()

# Dedicated M21-B3.2 Offline ShaderPrewarmer, Shipping Gate & DXC-Free Launch Tests
add_executable(AxleShaderPrewarmTests EXCLUDE_FROM_ALL rendering/ShaderPrewarmMain.cpp)
target_include_directories(AxleShaderPrewarmTests PRIVATE rendering)
target_link_libraries(AxleShaderPrewarmTests PRIVATE Axle::Cooker Axle::Scene Axle::Renderer Axle::Asset Axle::RHI)
add_dependencies(AxleShaderPrewarmTests AxleRuntime AxleCooker)
target_compile_definitions(AxleShaderPrewarmTests PRIVATE
    AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders"
    AXLE_RUNTIME_DIR="$<TARGET_FILE_DIR:AxleRuntime>"
    AXLE_COOKER_EXE="$<TARGET_FILE:AxleCooker>")
if(WIN32)
    add_custom_command(TARGET AxleShaderPrewarmTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleShaderPrewarmTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleShaderPrewarmTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleShaderPrewarmTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleShaderPrewarmTests)
add_test(NAME ShaderPrewarmCPU COMMAND $<TARGET_FILE:AxleShaderPrewarmTests> cpu)
set_tests_properties(ShaderPrewarmCPU PROPERTIES LABELS "cooker;shader;cpu" TIMEOUT 180)
foreach(backend dx12 vulkan opengl)
    add_test(NAME ShaderPrewarm_${backend} COMMAND $<TARGET_FILE:AxleShaderPrewarmTests> ${backend})
    set_tests_properties(ShaderPrewarm_${backend} PROPERTIES LABELS "cooker;render;shader;gpu;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

# Dedicated M21-B3.3 External User-Local Driver PSO Cache Tests
add_executable(AxlePipelineCacheTests EXCLUDE_FROM_ALL rendering/PipelineCacheMain.cpp)
target_include_directories(AxlePipelineCacheTests PRIVATE rendering)
target_link_libraries(AxlePipelineCacheTests PRIVATE Axle::Core Axle::RHI)
target_compile_definitions(AxlePipelineCacheTests PRIVATE AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
if(WIN32)
    add_custom_command(TARGET AxlePipelineCacheTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxlePipelineCacheTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxlePipelineCacheTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxlePipelineCacheTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxlePipelineCacheTests)
add_test(NAME PipelineCacheCPU COMMAND $<TARGET_FILE:AxlePipelineCacheTests> cpu)
set_tests_properties(PipelineCacheCPU PROPERTIES LABELS "rhi;pipeline;cpu" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME PipelineCache_${backend} COMMAND $<TARGET_FILE:AxlePipelineCacheTests> ${backend})
    set_tests_properties(PipelineCache_${backend} PROPERTIES LABELS "rhi;pipeline;gpu;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

# Dedicated M21-C2.1 Integrated Gameplay Fixture, Loose-vs-Pak Parity & M23 Handoff Tests
add_executable(AxlePackagedProductTests EXCLUDE_FROM_ALL rendering/PackagedProductMain.cpp)
target_include_directories(AxlePackagedProductTests PRIVATE rendering)
target_link_libraries(AxlePackagedProductTests PRIVATE
    Axle::Cooker Axle::Scene Axle::Renderer Axle::Asset Axle::RHI Axle::Animation Axle::VFX Axle::Project)
add_dependencies(AxlePackagedProductTests AxleRuntime AxleCooker)
target_compile_definitions(AxlePackagedProductTests PRIVATE
    AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders"
    AXLE_RUNTIME_DIR="$<TARGET_FILE_DIR:AxleRuntime>"
    AXLE_TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    AXLE_COOKER_EXE="$<TARGET_FILE:AxleCooker>")
if(WIN32)
    add_custom_command(TARGET AxlePackagedProductTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxlePackagedProductTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxlePackagedProductTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxlePackagedProductTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxlePackagedProductTests)
add_test(NAME PackagedProductCPU COMMAND $<TARGET_FILE:AxlePackagedProductTests> cook)
set_tests_properties(PackagedProductCPU PROPERTIES LABELS "cooker;packaged;cpu" TIMEOUT 180)
foreach(backend dx12 vulkan opengl)
    add_test(NAME PackagedProduct_${backend} COMMAND $<TARGET_FILE:AxlePackagedProductTests> ${backend})
    set_tests_properties(PackagedProduct_${backend} PROPERTIES LABELS "cooker;packaged;render;gpu;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(AxleRHIResourceViewTests EXCLUDE_FROM_ALL rendering/RHIResourceViewMain.cpp)
target_include_directories(AxleRHIResourceViewTests PRIVATE rendering)
target_link_libraries(AxleRHIResourceViewTests PRIVATE Axle::UI Axle::Scene)

add_executable(AxleRenderServiceTests EXCLUDE_FROM_ALL rendering/RenderServiceMain.cpp)
add_executable(AxleRenderAcceptanceTests EXCLUDE_FROM_ALL rendering/RenderAcceptanceMain.cpp rendering/RenderAcceptanceMeasure.cpp)
target_include_directories(AxleRenderAcceptanceTests PRIVATE rendering)
target_link_libraries(AxleRenderAcceptanceTests PRIVATE Axle::SceneRendering Axle::Scene)
add_test(NAME RenderAcceptancePolicy COMMAND $<TARGET_FILE:AxleRenderAcceptanceTests>)
set_tests_properties(RenderAcceptancePolicy PROPERTIES LABELS "render;cpu;acceptance" TIMEOUT 30)
target_include_directories(AxleRenderServiceTests PRIVATE rendering)
target_link_libraries(AxleRenderServiceTests PRIVATE Axle::UI Axle::Scene glad glfw)
if(AXLE_ENABLE_LOCAL_SHADOW_GPU_TESTS)
    add_test(NAME LocalShadowGLPolicy COMMAND $<TARGET_FILE:AxleRenderServiceTests> gl)
    set_tests_properties(LocalShadowGLPolicy PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        LABELS "lighting;gpu;opengl" RUN_SERIAL TRUE TIMEOUT 120)
endif()

add_executable(AxleRuntimeRenderTests EXCLUDE_FROM_ALL rendering/RuntimeProductMain.cpp)
target_include_directories(AxleRuntimeRenderTests PRIVATE rendering)
target_link_libraries(AxleRuntimeRenderTests PRIVATE Axle::RuntimePlayer glad glfw)
target_compile_definitions(AxleRuntimeRenderTests PRIVATE
    AXLE_RUNTIME_TEST_RESOURCES="${CMAKE_SOURCE_DIR}/Engine/Resources"
    AXLE_RUNTIME_TEST_SCRIPTS="$<TARGET_FILE:AxleRuntimeScripts>")
add_dependencies(AxleRuntimeRenderTests AxleRuntimeScripts)

add_executable(AxlePreviewRenderTests EXCLUDE_FROM_ALL rendering/PreviewProductMain.cpp)
target_include_directories(AxlePreviewRenderTests PRIVATE rendering)
target_link_libraries(AxlePreviewRenderTests PRIVATE Axle::UI Axle::Scene glad glfw)

add_executable(AxleRHIErrorTests EXCLUDE_FROM_ALL rendering/RHIErrorMain.cpp)
target_include_directories(AxleRHIErrorTests PRIVATE rendering)
target_link_libraries(AxleRHIErrorTests PRIVATE Axle::RHI)
add_test(NAME RHIErrorPolicy COMMAND $<TARGET_FILE:AxleRHIErrorTests> policy)
set_tests_properties(RHIErrorPolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)

add_executable(AxleRHIIdentityTests EXCLUDE_FROM_ALL rendering/RHIIdentityMain.cpp)
target_include_directories(AxleRHIIdentityTests PRIVATE rendering)
target_link_libraries(AxleRHIIdentityTests PRIVATE Axle::RHI)
add_test(NAME RHIIdentityPolicy COMMAND $<TARGET_FILE:AxleRHIIdentityTests> policy)
set_tests_properties(RHIIdentityPolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)

add_executable(AxleRHIRetirementTests EXCLUDE_FROM_ALL rendering/RHIRetirementMain.cpp)
target_include_directories(AxleRHIRetirementTests PRIVATE rendering)
target_link_libraries(AxleRHIRetirementTests PRIVATE Axle::RHI)
add_test(NAME RHIRetirementPolicy COMMAND $<TARGET_FILE:AxleRHIRetirementTests> policy)
set_tests_properties(RHIRetirementPolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)

add_executable(AxleRHIStateTests EXCLUDE_FROM_ALL rendering/RHIStateMain.cpp)
target_include_directories(AxleRHIStateTests PRIVATE rendering)
target_link_libraries(AxleRHIStateTests PRIVATE Axle::RHI)
add_test(NAME RHIStatePolicy COMMAND $<TARGET_FILE:AxleRHIStateTests> policy)
set_tests_properties(RHIStatePolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)

add_executable(AxleRHIFrameTests EXCLUDE_FROM_ALL rendering/RHIFrameMain.cpp)
add_executable(AxleRenderLifetimeStressTests EXCLUDE_FROM_ALL rendering/RenderLifetimeStressMain.cpp rendering/RenderWorkerStress.cpp rendering/RenderPluginStress.cpp rendering/RenderTransientStress.cpp)
target_include_directories(AxleRenderLifetimeStressTests PRIVATE rendering)
target_link_libraries(AxleRenderLifetimeStressTests PRIVATE Axle::SceneRendering Axle::Scene Axle::PluginRuntime)
add_executable(AxleM15U10BaselineScorecard EXCLUDE_FROM_ALL rendering/M15U10BaselineScorecardMain.cpp)
target_include_directories(AxleM15U10BaselineScorecard PRIVATE rendering)
target_link_libraries(AxleM15U10BaselineScorecard PRIVATE Axle::UI Axle::Scene glad glfw)
add_test(NAME RenderLifetimeStressCPU COMMAND $<TARGET_FILE:AxleRenderLifetimeStressTests>)
set_tests_properties(RenderLifetimeStressCPU PROPERTIES LABELS "render;cpu;stress" TIMEOUT 60)
add_executable(AxleTransientGraphTests EXCLUDE_FROM_ALL rendering/TransientGraphMain.cpp)
target_include_directories(AxleTransientGraphTests PRIVATE rendering)
target_link_libraries(AxleTransientGraphTests PRIVATE Axle::Renderer Axle::RHI)
add_test(NAME TransientGraphPolicy COMMAND $<TARGET_FILE:AxleTransientGraphTests> policy)
set_tests_properties(TransientGraphPolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)
target_include_directories(AxleRHIFrameTests PRIVATE rendering)
target_link_libraries(AxleRHIFrameTests PRIVATE Axle::RHI)

add_executable(AxleRHIPresentationTests EXCLUDE_FROM_ALL rendering/RHIPresentationMain.cpp)
target_include_directories(AxleRHIPresentationTests PRIVATE rendering)
target_link_libraries(AxleRHIPresentationTests PRIVATE Axle::RHI)

add_executable(AxleImageSourceTests EXCLUDE_FROM_ALL rendering/ImageSourceMain.cpp)
target_include_directories(AxleImageSourceTests PRIVATE rendering)
target_link_libraries(AxleImageSourceTests PRIVATE Axle::SceneRendering Axle::Scene glad glfw)
add_test(NAME ImageSourcePolicy COMMAND $<TARGET_FILE:AxleImageSourceTests> policy)
set_tests_properties(ImageSourcePolicy PROPERTIES LABELS "render;cpu" TIMEOUT 45)

add_executable(AxlePrimitiveTests EXCLUDE_FROM_ALL rendering/PrimitiveMain.cpp)
target_include_directories(AxlePrimitiveTests PRIVATE rendering)
target_link_libraries(AxlePrimitiveTests PRIVATE Axle::UI Axle::Scene glad glfw)
add_test(NAME PrimitiveIdentityTests COMMAND $<TARGET_FILE:AxlePrimitiveTests> policy)
set_tests_properties(PrimitiveIdentityTests PROPERTIES LABELS "render;cpu" TIMEOUT 45)

add_library(AxleRenderContractOracles STATIC EXCLUDE_FROM_ALL
    rendering/RenderContractOracles.cpp
)
target_include_directories(AxleRenderContractOracles PUBLIC rendering)
target_link_libraries(AxleRenderContractOracles PUBLIC Axle::Renderer)
if (MSVC)
    target_compile_options(AxleRenderContractOracles PRIVATE /bigobj /FS)
endif()

add_executable(AxleRenderUnitTests EXCLUDE_FROM_ALL
    rendering/RenderUnitTestMain.cpp
    rendering/Test_RenderContractsUnit.cpp
    rendering/Test_RenderBackendPolicyUnit.cpp
    rendering/Test_RenderPrimitiveIdentityUnit.cpp
    rendering/Test_RenderWorldExtractionUnit.cpp
    rendering/Test_RenderServiceUnit.cpp
    rendering/Test_ViewContextUnit.cpp
    rendering/Test_RenderPassUnit.cpp
    rendering/Test_ResolvedSurfaceUnit.cpp
    rendering/Test_LightingServicesUnit.cpp
    rendering/Test_TemporalPostDiagnosticsUnit.cpp
    rendering/Test_RenderSnapshotQueueUnit.cpp
    rendering/Test_RenderWorkerUnit.cpp
    rendering/Test_RenderParallelRecordingUnit.cpp
    rendering/Test_RenderTransientGraphUnit.cpp
    rendering/Test_M15_BRDFReferenceUnit.cpp
    rendering/Test_M15_PrimaryLightingReferenceUnit.cpp
    rendering/Test_M15_RoughnessSweepReferenceUnit.cpp
    rendering/Test_M15_DirectLightEdgeAndFallbackReferenceUnit.cpp
    rendering/Test_M15_EnvironmentContractReferenceUnit.cpp
    rendering/Test_M15_SurfaceAndMaterialContractUnit.cpp
    rendering/Test_M15_OcclusionContractUnit.cpp
    rendering/Test_M15_HiZContractUnit.cpp
    rendering/Test_M15_ReflectionCaptureContractUnit.cpp
    rendering/Test_M15_FroxelFogContractUnit.cpp
    rendering/Test_M15_DDGIContractUnit.cpp
    rendering/Test_M15_PostTemporalContractUnit.cpp
    rendering/Test_M15_AdvancedMaterialContractUnit.cpp
    rendering/Test_M23_A1_CapabilityAndGraphContractUnit.cpp
)
target_include_directories(AxleRenderUnitTests PRIVATE rendering src)
# M15-U1-01.1 & M15-U1-01.4: inspect canonical shader sources for lighting & exposure contracts.
target_compile_definitions(AxleRenderUnitTests PRIVATE
    AXLE_FORWARD_PBR_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ForwardPBR.hlsl"
    AXLE_SKINNING_COMMON_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SkinningCommon.hlsli"
    AXLE_SURFACE_LIGHTING_COMMON_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SurfaceLightingCommon.hlsli"
    AXLE_SURFACE_NORMAL_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SurfaceNormal.hlsl"
    AXLE_MATERIAL_SURFACE_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/MaterialSurface.hlsl"
    AXLE_TONEMAPPING_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ToneMapping.hlsl"
      AXLE_LOCAL_SHADOW_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/LocalShadows.hlsli"
      AXLE_GTAO_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/GTAO.hlsl"
      AXLE_OCCLUSION_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/Occlusion.hlsli"
      AXLE_HIZ_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/HiZ.hlsl"
      AXLE_CUBEMAP_CAPTURE_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/CubemapCapture.hlsl"
      AXLE_CUBEMAP_PREFILTER_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/CubemapPrefilter.hlsl"
      AXLE_SSR_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SSR.hlsl"
      AXLE_PLANAR_REFLECTION_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/PlanarReflection.hlsl"
      AXLE_PLANAR_PASS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/Passes/PlanarReflectionPass.cpp"
      AXLE_REFLECTION_PROBE_COMMON_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ReflectionProbeCommon.hlsli"
      AXLE_PBR_COMMON_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/PBRCommon.hlsli"
      AXLE_SSS_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SSS.hlsl"
      AXLE_SUBSURFACE_PASS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/Passes/SubsurfaceScatteringPass.cpp"
      AXLE_SCENE_PASSES_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/RHISceneRendererPasses.cpp"
      AXLE_GTAO_PASS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/Passes/GTAOPass.cpp"
      AXLE_RHI_VIEW_TARGETS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/RHI/src/RHIViewTargets.cpp"
      AXLE_RHI_VIEWPORT_DESCRIPTOR_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/UI/src/RHIViewportDescriptor.cpp"
      AXLE_SCENE_RENDERER_HEADER_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/include/Axle/RHISceneRenderer.hpp"
      AXLE_SCENE_RENDERER_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/RHISceneRenderer.cpp"
      AXLE_VOLUMETRIC_FOG_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VolumetricFog.hlsl"
      AXLE_FROXEL_FOG_PASS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/Passes/FroxelFogPass.cpp"
      AXLE_RENDER_CAPABILITIES_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/Renderer/src/RenderCapabilities.cpp"
      AXLE_RENDER_SERVICE_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/RenderService.cpp"
      AXLE_RENDER_CONTRACTS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/Renderer/src/RenderContracts.cpp"
      AXLE_CUSTOM_SHADER_PICKER_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/UI/src/CustomShaderPicker.cpp"
      AXLE_DDGI_POLICY_DOC_PATH="${CMAKE_SOURCE_DIR}/docs/milestones/MILESTONE_15_LIGHTING_MATERIALS/DDGI_ACQUISITION_POLICY.md"
      AXLE_ENTITY_INSPECTOR_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/UI/src/EntityInspector.cpp"
      AXLE_EDITOR_LAYER_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Editor/src/EditorLayer.cpp"
      AXLE_EDITOR_LAYER_HEADER_PATH="${CMAKE_SOURCE_DIR}/Editor/src/EditorLayer.hpp"
      AXLE_DDGI_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/DDGI.hlsl"
      AXLE_DDGI_COMMON_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/DDGICommon.hlsli"
      AXLE_DDGI_PASS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/Passes/DDGIPass.cpp"
      AXLE_AUTO_EXPOSURE_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/AutoExposure.hlsl"
      AXLE_BLOOM_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/Bloom.hlsl"
      AXLE_VELOCITY_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/Velocity.hlsl"
      AXLE_TAA_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/TAA.hlsl"
      AXLE_POST_PROCESS_PASS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/Passes/PostProcessPass.cpp"
      AXLE_RUNTIME_LAYER_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Runtime/src/RuntimeLayer.cpp"
      AXLE_MATERIAL_INSPECTOR_CONTROLS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/UI/src/MaterialInspectorControls.cpp"
      AXLE_ASSET_PREVIEW_PANEL_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/UI/src/AssetPreviewPanel.cpp"
      AXLE_SCENE_HIERARCHY_PANEL_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/UI/src/SceneHierarchyPanel.cpp"
      AXLE_REFRACTION_POLICY_DOC_PATH="${CMAKE_SOURCE_DIR}/docs/milestones/MILESTONE_15_LIGHTING_MATERIALS/REFRACTION_ABSORPTION_POLICY.md")
target_link_libraries(AxleRenderUnitTests PRIVATE
    Axle::Core
    Axle::Platform
    Axle::RHI
    Axle::Renderer
    AxleRenderContractOracles
    Axle::Asset
    Axle::Scene
    Axle::SceneRendering
)
if (MSVC)
    target_compile_options(AxleRenderUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME RenderUnitTests COMMAND $<TARGET_FILE:AxleRenderUnitTests>)
add_test(NAME M15BRDFReference COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-brdf-reference)
set_tests_properties(M15BRDFReference PROPERTIES LABELS "render;cpu;m15" TIMEOUT 30)
add_test(NAME M15PrimaryLightingReference COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-primary-lighting-reference)
set_tests_properties(M15PrimaryLightingReference PROPERTIES LABELS "render;lighting;cpu;m15" TIMEOUT 30)
add_test(NAME M15RoughnessSweepReference COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-roughness-sweep-reference)
set_tests_properties(M15RoughnessSweepReference PROPERTIES LABELS "render;lighting;cpu;m15" TIMEOUT 30)
add_test(NAME M15DirectLightEdgeReference COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-direct-light-edge-reference)
set_tests_properties(M15DirectLightEdgeReference PROPERTIES LABELS "render;lighting;cpu;m15" TIMEOUT 30)
add_test(NAME M15DirectLightFallbackReference COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-direct-light-fallback-reference)
set_tests_properties(M15DirectLightFallbackReference PROPERTIES LABELS "render;lighting;cpu;m15" TIMEOUT 30)
add_test(NAME M15EnvironmentContractReference COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-environment-contract-reference)
set_tests_properties(M15EnvironmentContractReference PROPERTIES LABELS "render;environment;lighting;cpu;m15" TIMEOUT 90)
add_test(NAME M15SurfaceMaterialContract COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-surface-material-contract)
set_tests_properties(M15SurfaceMaterialContract PROPERTIES LABELS "render;material;surface;cpu;m15" TIMEOUT 30)
add_test(NAME M15OcclusionContract COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-occlusion-contract)
set_tests_properties(M15OcclusionContract PROPERTIES LABELS "render;occlusion;gtao;cpu;m15" TIMEOUT 30)
add_test(NAME M15HiZContract COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-hiz-contract)
set_tests_properties(M15HiZContract PROPERTIES LABELS "render;hiz;cpu;m15" TIMEOUT 30)
add_test(NAME M15ReflectionCaptureContract COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-reflection-capture-contract)
set_tests_properties(M15ReflectionCaptureContract PROPERTIES LABELS "render;reflection;capture;cpu;m15" TIMEOUT 30)
add_test(NAME M15FroxelFogContract COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-froxel-fog-contract)
set_tests_properties(M15FroxelFogContract PROPERTIES LABELS "render;fog;froxel;cpu;m15" TIMEOUT 30)
add_test(NAME M15DDGIContract COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-ddgi-contract)
set_tests_properties(M15DDGIContract PROPERTIES LABELS "render;gi;ddgi;cpu;m15" TIMEOUT 30)
add_test(NAME M15U8PostTemporalContract COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-u8-contract)
set_tests_properties(M15U8PostTemporalContract PROPERTIES LABELS "render;post;taa;cpu;m15" TIMEOUT 30)
add_test(NAME M15U9AdvancedMaterialContract COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m15-u9-contract)
set_tests_properties(M15U9AdvancedMaterialContract PROPERTIES LABELS "render;material;sheen;cpu;m15" TIMEOUT 240)
add_test(NAME M23A1CapabilityAndGraphContract COMMAND $<TARGET_FILE:AxleRenderUnitTests> --m23-a1-contract)
set_tests_properties(M23A1CapabilityAndGraphContract PROPERTIES LABELS "render;cpu;m23" TIMEOUT 60)
add_test(NAME RenderHarnessFailure COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/verify_failure_probe.py" $<TARGET_FILE:AxleRenderUnitTests> --case render-probe)
set_tests_properties(RenderUnitTests RenderHarnessFailure PROPERTIES LABELS "render;cpu")
set_tests_properties(RenderUnitTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 300)
set_tests_properties(RenderHarnessFailure PROPERTIES TIMEOUT 30)

option(AXLE_ENABLE_RENDER_GPU_TESTS "Register shared physical D3D12/Vulkan render readback tests" OFF)
if(AXLE_ENABLE_RENDER_GPU_TESTS)
    foreach(backend D3D12 Vulkan)
        add_test(NAME RenderGPU_${backend} COMMAND $<TARGET_FILE:AxleVFXGPUTests>)
        set_tests_properties(RenderGPU_${backend} PROPERTIES
            ENVIRONMENT "AXLE_VFX_TEST_BACKEND=${backend}" LABELS "render;gpu;shared-vfx" RUN_SERIAL TRUE TIMEOUT 120)
    endforeach()
endif()
if(AXLE_ENABLE_VFX_GPU_TESTS OR AXLE_ENABLE_RENDER_GPU_TESTS)
    add_test(NAME AssetInspectorGPU_D3D12 COMMAND $<TARGET_FILE:AxleAssetInspectorGPUTests>)
    set_tests_properties(AssetInspectorGPU_D3D12 PROPERTIES LABELS "ui;render;gpu" RUN_SERIAL TRUE TIMEOUT 120)
endif()
option(AXLE_ENABLE_RENDER_WINDOW_TESTS "Register opt-in real Editor startup/present smoke" OFF)
if(AXLE_ENABLE_RENDER_WINDOW_TESTS)
    foreach(backend dx12 vulkan gl)
        add_test(NAME RenderWindow_${backend} COMMAND $<TARGET_FILE:AxleEditor> --verify-empty-startup --rhi=${backend})
        set_tests_properties(RenderWindow_${backend} PROPERTIES
            WORKING_DIRECTORY "$<TARGET_FILE_DIR:AxleEditor>" LABELS "render;gpu;window;product" RUN_SERIAL TRUE TIMEOUT 90)
    endforeach()
endif()

# Dedicated CPU-Only Plugin Baseline & Retirement Harness (PLG-00)
add_executable(AxlePluginUnitTests EXCLUDE_FROM_ALL
    plugin/PluginUnitTestMain.cpp
    plugin/Test_PluginBaselineUnit.cpp
)
target_include_directories(AxlePluginUnitTests PRIVATE plugin src)
target_link_libraries(AxlePluginUnitTests PRIVATE
    Axle::Core
    Axle::Physics
    Axle::Scene
    Axle::UI
    Axle::Spline
    Axle::Terrain
)
if (MSVC)
    target_compile_options(AxlePluginUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME PluginUnitTests COMMAND $<TARGET_FILE:AxlePluginUnitTests>)
add_test(NAME PluginHarnessFailure COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/verify_failure_probe.py" $<TARGET_FILE:AxlePluginUnitTests> --case plugin-probe)
set_tests_properties(PluginUnitTests PluginHarnessFailure PROPERTIES LABELS "plugin;cpu")
set_tests_properties(PluginUnitTests PluginHarnessFailure PROPERTIES TIMEOUT 30)
# PLG-06 native loader/transaction fixture. These are real shared libraries;
# this slice intentionally does not claim PLG-04/05 host/build integration.
add_library(AxlePluginRuntimeGood SHARED plugin/PluginRuntimeFixture.cpp)
add_library(AxlePluginRuntimeFail SHARED plugin/PluginRuntimeFixture.cpp)
foreach(fixtureTarget AxlePluginRuntimeGood AxlePluginRuntimeFail)
    target_link_libraries(${fixtureTarget} PRIVATE Axle::PluginSDK)
    target_compile_definitions(${fixtureTarget} PRIVATE AXLE_PLUGIN_BUILD_CONFIGURATION="$<CONFIG>")
endforeach()
target_compile_definitions(AxlePluginRuntimeFail PRIVATE AXLE_FIXTURE_FAIL)
add_dependencies(AxleRenderLifetimeStressTests AxlePluginRuntimeGood)
if(WIN32)
    add_test(NAME RenderLifetimeStressPlugin COMMAND $<TARGET_FILE:AxleRenderLifetimeStressTests> plugin $<TARGET_FILE:AxlePluginRuntimeGood> "$<CONFIG>")
    set_tests_properties(RenderLifetimeStressPlugin PROPERTIES LABELS "render;plugin;cpu;stress" TIMEOUT 90)
endif()
option(AXLE_ENABLE_OPT11_LIFETIME_NATIVE_TESTS "Register physical GPU/window OPT-11 lifetime stress" OFF)
if(AXLE_ENABLE_OPT11_LIFETIME_NATIVE_TESTS AND WIN32)
    foreach(backend dx12 vulkan)
        foreach(mode worker exception sync native submit lost plugin)
            add_test(NAME RenderLifetimeStress_${backend}_${mode} COMMAND $<TARGET_FILE:AxleRenderLifetimeStressTests>
                ${backend}_${mode} $<TARGET_FILE:AxlePluginRuntimeGood> "$<CONFIG>")
            set_tests_properties(RenderLifetimeStress_${backend}_${mode} PROPERTIES
                WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "render;gpu;stress" RUN_SERIAL TRUE TIMEOUT 180)
        endforeach()
        add_test(NAME RenderLifetimeWindow_${backend} COMMAND $<TARGET_FILE:AxleRHIPresentationTests> ${backend} stress)
        set_tests_properties(RenderLifetimeWindow_${backend} PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "render;gpu;window;stress" RUN_SERIAL TRUE TIMEOUT 180)
    endforeach()
endif()
option(AXLE_ENABLE_M15_U10_BASELINE_TESTS "Register physical GPU M15-U10 lifecycle and soak baseline tests" OFF)
if(AXLE_ENABLE_M15_U10_BASELINE_TESTS AND WIN32)
    foreach(backend dx12 vulkan)
        add_test(NAME M15U10Lifecycle_${backend} COMMAND $<TARGET_FILE:AxleM15U10BaselineScorecard>
            --mode=lifecycle --backend=${backend} --validate)
        set_tests_properties(M15U10Lifecycle_${backend} PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "render;gpu;stress" RUN_SERIAL TRUE TIMEOUT 180)
        add_test(NAME M15U10Soak_${backend} COMMAND $<TARGET_FILE:AxleM15U10BaselineScorecard>
            --mode=soak --backend=${backend} --res=1080p --preset=High --warmup=120 --frames=1000 --validate)
        set_tests_properties(M15U10Soak_${backend} PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "render;gpu;soak" RUN_SERIAL TRUE TIMEOUT 300)
    endforeach()
endif()
add_executable(AxlePluginRuntimeTests plugin/PluginRuntimeMain.cpp)
target_link_libraries(AxlePluginRuntimeTests PRIVATE Axle::PluginRuntime)
add_dependencies(AxlePluginRuntimeTests AxlePluginRuntimeGood AxlePluginRuntimeFail)
add_test(NAME PluginRuntimeTests COMMAND AxlePluginRuntimeTests
    $<TARGET_FILE:AxlePluginRuntimeGood> $<TARGET_FILE:AxlePluginRuntimeFail> "$<CONFIG>")
set_tests_properties(PluginRuntimeTests PROPERTIES LABELS "plugin;cpu" TIMEOUT 30)

# Dedicated Foundation, Application & Services Unit Test Target (AF-02)
add_executable(AxleFoundationUnitTests EXCLUDE_FROM_ALL
    src/Test_CoreFoundationAndServicesUnit.cpp
)
target_include_directories(AxleFoundationUnitTests PRIVATE src)
target_link_libraries(AxleFoundationUnitTests PRIVATE
    Axle::Core
    Axle::Platform
)
if (MSVC)
    target_compile_options(AxleFoundationUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME FoundationUnitTests COMMAND $<TARGET_FILE:AxleFoundationUnitTests>)
set_tests_properties(FoundationUnitTests PROPERTIES LABELS "foundation;cpu" TIMEOUT 30)

# Dedicated Scene Command Buffer & Mutation Boundaries Unit Test Target (EJ-09)
add_executable(AxleSceneMutationUnitTests EXCLUDE_FROM_ALL
    src/Test_SceneCommandAndMutationUnit.cpp
)
target_include_directories(AxleSceneMutationUnitTests PRIVATE src)
target_link_libraries(AxleSceneMutationUnitTests PRIVATE
    Axle::Scene
    Axle::Physics
    Axle::Core
)
if (MSVC)
    target_compile_options(AxleSceneMutationUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME SceneMutationUnitTests COMMAND $<TARGET_FILE:AxleSceneMutationUnitTests>)
set_tests_properties(SceneMutationUnitTests PROPERTIES LABELS "scene;cpu" TIMEOUT 30)

# Dedicated SceneData & System Bridge Boundaries Unit Test Target (AF-03)
add_executable(AxleSceneDataUnitTests EXCLUDE_FROM_ALL
    src/Test_SceneDataUnit.cpp
)
target_include_directories(AxleSceneDataUnitTests PRIVATE src)
target_link_libraries(AxleSceneDataUnitTests PRIVATE
    Axle::Scene
    Axle::Core
)
if (MSVC)
    target_compile_options(AxleSceneDataUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME SceneDataUnitTests COMMAND $<TARGET_FILE:AxleSceneDataUnitTests>)
set_tests_properties(SceneDataUnitTests PROPERTIES LABELS "scene;data;cpu" TIMEOUT 30)

# Dedicated SceneComponentCodec & Unified SceneSerializer Unit Test Target (M21-A0.1)
add_executable(AxleSceneCodecUnitTests EXCLUDE_FROM_ALL
    src/Test_SceneComponentCodecUnit.cpp
)
target_include_directories(AxleSceneCodecUnitTests PRIVATE src)
target_link_libraries(AxleSceneCodecUnitTests PRIVATE
    Axle::Core
    Axle::SceneData
    Axle::Scene
    Axle::Physics
    Axle::Animation
    Axle::VFX
    Axle::UI2D
)
if (MSVC)
    target_compile_options(AxleSceneCodecUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME SceneCodecUnitTests COMMAND $<TARGET_FILE:AxleSceneCodecUnitTests>)
set_tests_properties(SceneCodecUnitTests PROPERTIES LABELS "scene;codec;cpu" TIMEOUT 30)

# Dedicated Shared Runtime Phases and Script API Unit Test Target (EJ-11)
add_executable(AxleSharedRuntimePhasesUnitTests EXCLUDE_FROM_ALL
    src/Test_SharedRuntimePhasesUnit.cpp
)
target_include_directories(AxleSharedRuntimePhasesUnitTests PRIVATE src)
target_link_libraries(AxleSharedRuntimePhasesUnitTests PRIVATE
    Axle::SceneRendering
    Axle::Scene
    Axle::Physics
    Axle::Core
)
if (MSVC)
    target_compile_options(AxleSharedRuntimePhasesUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME SharedRuntimePhasesUnitTests COMMAND $<TARGET_FILE:AxleSharedRuntimePhasesUnitTests>)
set_tests_properties(SharedRuntimePhasesUnitTests PROPERTIES LABELS "scene;sim;cpu" TIMEOUT 30)

# Dedicated Simulation Clock, Inputs and Pause/Step Unit Test Target (EJ-12)
add_executable(AxleSimulationClockUnitTests EXCLUDE_FROM_ALL
    src/Test_SimulationClockAndInputUnit.cpp
)
target_include_directories(AxleSimulationClockUnitTests PRIVATE src)
target_link_libraries(AxleSimulationClockUnitTests PRIVATE
    Axle::Scene
    Axle::Physics
    Axle::Core
    Axle::Platform
)
if (MSVC)
    target_compile_options(AxleSimulationClockUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME SimulationClockUnitTests COMMAND $<TARGET_FILE:AxleSimulationClockUnitTests>)
set_tests_properties(SimulationClockUnitTests PROPERTIES LABELS "scene;sim;clock;cpu" TIMEOUT 30)

add_executable(AxleM22ScaleScorecardTests EXCLUDE_FROM_ALL
    src/Test_M22ScaleScorecard.cpp
)
target_include_directories(AxleM22ScaleScorecardTests PRIVATE src)
target_link_libraries(AxleM22ScaleScorecardTests PRIVATE
    Axle::SceneRendering
    Axle::Scene
    Axle::Physics
    Axle::Animation
    Axle::Asset
    Axle::Core
)
if (MSVC)
    target_compile_options(AxleM22ScaleScorecardTests PRIVATE /bigobj /FS)
endif()
add_test(NAME M22ScaleScorecardTests COMMAND $<TARGET_FILE:AxleM22ScaleScorecardTests>)
set_tests_properties(M22ScaleScorecardTests PROPERTIES LABELS "sim;benchmark;cpu" TIMEOUT 180)

# Dedicated Editor Cutover Unit Test Target (EJ-13)
add_executable(AxleEditorCutoverUnitTests EXCLUDE_FROM_ALL
    src/Test_EditorCutoverUnit.cpp
)
target_include_directories(AxleEditorCutoverUnitTests PRIVATE src)
target_link_libraries(AxleEditorCutoverUnitTests PRIVATE
    Axle::Scene
    Axle::Physics
    Axle::Core
    Axle::Platform
)
if (MSVC)
    target_compile_options(AxleEditorCutoverUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME EditorCutoverUnitTests COMMAND $<TARGET_FILE:AxleEditorCutoverUnitTests>)
set_tests_properties(EditorCutoverUnitTests PROPERTIES LABELS "editor;sim;scene;cpu" TIMEOUT 30)

# Dedicated Runtime Cutover and Product Parity Unit Test Target (EJ-14)
add_executable(AxleRuntimeProductParityUnitTests EXCLUDE_FROM_ALL
    src/Test_RuntimeProductParityUnit.cpp
)
target_include_directories(AxleRuntimeProductParityUnitTests PRIVATE src)
target_link_libraries(AxleRuntimeProductParityUnitTests PRIVATE
    Axle::Scene
    Axle::Physics
    Axle::Core
    Axle::Platform
)
if (MSVC)
    target_compile_options(AxleRuntimeProductParityUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME RuntimeProductParityUnitTests COMMAND $<TARGET_FILE:AxleRuntimeProductParityUnitTests>)
set_tests_properties(RuntimeProductParityUnitTests PROPERTIES LABELS "runtime;sim;scene;cpu" TIMEOUT 30)

# Dedicated CPU-Only Jobs and ECS Harness (EJ-00)
add_executable(AxleJobsECSTests EXCLUDE_FROM_ALL
    src/JobsECSTestMain.cpp
)

target_include_directories(AxleJobsECSTests PRIVATE
    src
)

target_link_libraries(AxleJobsECSTests PRIVATE
    Axle::Core
    Axle::Physics
    Axle::Scene
    Axle::ScriptTooling
)

if (MSVC)
    target_compile_options(AxleJobsECSTests PRIVATE /bigobj /FS)
endif()

# Python is part of the explicit baseline test toolchain; missing it must fail configure.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
function(axle_add_jobs_control name scenario)
    add_test(NAME ${name} COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_SOURCE_DIR}/scripts/run_jobs_ecs_harness.py" "$<TARGET_FILE:AxleJobsECSTests>"
        --case "${scenario}" --workspace "${CMAKE_CURRENT_BINARY_DIR}/baseline/$<CONFIG>/workspace"
        --report "${CMAKE_CURRENT_BINARY_DIR}/baseline/$<CONFIG>/${name}.json")
    set_tests_properties(${name} PROPERTIES LABELS "ecs-jobs;cpu" TIMEOUT 25)
endfunction()
axle_add_jobs_control(JobsECS_Control ecsj-03-bridge-control)
axle_add_jobs_control(JobsECS_QueuedDelivery queued-delivery-control)
axle_add_jobs_control(JobsECS_ThreadIdentity ecsj-02-thread-identity)
axle_add_jobs_control(JobsECS_LifecycleAdmission ej01-lifecycle-admission)
axle_add_jobs_control(JobsECS_ReviewFixes ej01-review-fixes)
axle_add_jobs_control(JobsECS_DeferredExecutor ej02-deferred-executor)
axle_add_jobs_control(JobsECS_CompilerThread ecsj-01-compiler-thread)
axle_add_jobs_control(JobsECS_CompilerHandoff ej03-compiler-handoff)
axle_add_jobs_control(JobsECS_ReloadCommit ej04-reload-commit)
axle_add_jobs_control(JobsECS_PhysicsLifetime ej05-physics-lifetime)
axle_add_jobs_control(JobsECS_PhysicsWaits ej06-physics-waits)
axle_add_jobs_control(JobsECS_HandlesShutdown ej07-handles-shutdown)
axle_add_jobs_control(JobsECS_Lifecycle current-format-lifecycle)
axle_add_jobs_control(JobsECS_HarnessFailure deliberate-failure)
axle_add_jobs_control(JobsECS_Watchdog watchdog-hang)

add_test(NAME ArchitectureBoundaryChecks COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/scripts/check_architecture.py" --root "${CMAKE_SOURCE_DIR}")
add_test(NAME ArchitectureForbiddenEdgeFixture COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/scripts/check_architecture.py"
    --fixture "${CMAKE_SOURCE_DIR}/Tests/Fixtures/ArchitectureViolationFixture" --expect-violation)
add_test(NAME BaselineToolRegressions COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/scripts/test_baseline_tools.py")
add_test(NAME WatchdogRunnerRegressions COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/scripts/test_run_with_watchdog.py")
add_test(NAME AcceptanceEvidenceRegressions COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/scripts/test_architecture_acceptance.py")
add_test(NAME M14P0BaselineManifest COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/scripts/m14_p0_baseline.py" --root "${CMAKE_SOURCE_DIR}" --check)
add_test(NAME M14P0BaselineRegressions COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/scripts/test_m14_p0_baseline.py")
add_test(NAME M15RoughnessFixture COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/scripts/test_m15_roughness_fixture.py")
add_test(NAME M15HiZReference COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/scripts/test_m15_hiz_reference.py")
add_test(NAME M15RoughnessMipReference COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/scripts/test_m15_roughness_mip_reference.py")
add_test(NAME M15ImageCompare COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/scripts/test_m15_image_compare.py")
add_test(NAME M15ArtifactIdentity COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_SOURCE_DIR}/scripts/test_m15_artifact_identity.py")
set_tests_properties(ArchitectureBoundaryChecks ArchitectureForbiddenEdgeFixture BaselineToolRegressions AcceptanceEvidenceRegressions M14P0BaselineManifest M14P0BaselineRegressions M15RoughnessFixture M15HiZReference M15RoughnessMipReference M15ImageCompare M15ArtifactIdentity
    PROPERTIES LABELS "architecture;cpu" TIMEOUT 60)

# Explicit developer/test build. Neither this target nor its executables are in ALL.
add_executable(AxleOpt0203ReviewTests EXCLUDE_FROM_ALL src/Test_Opt0203Review.cpp)
if(WIN32)
    foreach(variant A B BadABI BadBuild BadExports BadMetadata ThrowBind)
        add_library(AxleReviewScript${variant} SHARED EXCLUDE_FROM_ALL src/ReviewScriptModule.cpp)
        target_link_libraries(AxleReviewScript${variant} PRIVATE Axle::Scene Axle::Platform)
        target_include_directories(AxleReviewScript${variant} PRIVATE "${CMAKE_SOURCE_DIR}/Engine/Scene/include")
        target_compile_definitions(AxleReviewScript${variant} PRIVATE AXLE_SCRIPT_BUILD_DLL)
    endforeach()
    target_compile_definitions(AxleReviewScriptB PRIVATE REVIEW_GENERATION=2)
    target_compile_definitions(AxleReviewScriptBadABI PRIVATE REVIEW_BAD_ABI)
    target_compile_definitions(AxleReviewScriptBadBuild PRIVATE REVIEW_BAD_BUILD)
    target_compile_definitions(AxleReviewScriptBadExports PRIVATE REVIEW_BAD_EXPORTS)
    target_compile_definitions(AxleReviewScriptBadMetadata PRIVATE REVIEW_BAD_METADATA)
    target_compile_definitions(AxleReviewScriptThrowBind PRIVATE REVIEW_THROW_BIND REVIEW_GENERATION=3)
    add_executable(AxleScriptLifecycleReviewTests EXCLUDE_FROM_ALL src/Test_ScriptLifecycleReview.cpp)
    target_link_libraries(AxleScriptLifecycleReviewTests PRIVATE Axle::Scene)
    add_dependencies(AxleScriptLifecycleReviewTests AxleReviewScriptA AxleReviewScriptB AxleReviewScriptBadABI AxleReviewScriptBadBuild AxleReviewScriptBadExports AxleReviewScriptBadMetadata AxleReviewScriptThrowBind)
    add_test(NAME ScriptLifecycleReviewTests COMMAND $<TARGET_FILE:AxleScriptLifecycleReviewTests>
        $<TARGET_FILE:AxleReviewScriptA> $<TARGET_FILE:AxleReviewScriptB> $<TARGET_FILE:AxleReviewScriptBadABI> $<TARGET_FILE:AxleReviewScriptBadBuild> $<TARGET_FILE:AxleReviewScriptBadExports> $<TARGET_FILE:AxleReviewScriptBadMetadata> $<TARGET_FILE:AxleReviewScriptThrowBind>)
    set_tests_properties(ScriptLifecycleReviewTests PROPERTIES LABELS "script;review;cpu" TIMEOUT 30 RUN_SERIAL TRUE)
endif()
add_executable(AxleSceneDataBoundaryTests EXCLUDE_FROM_ALL src/Test_SceneDataBoundary.cpp)
target_link_libraries(AxleSceneDataBoundaryTests PRIVATE Axle::SceneData)
add_test(NAME SceneDataBoundaryTests COMMAND $<TARGET_FILE:AxleSceneDataBoundaryTests>)
set_tests_properties(SceneDataBoundaryTests PROPERTIES LABELS "scene;data;cpu" TIMEOUT 30)
target_link_libraries(AxleOpt0203ReviewTests PRIVATE Axle::Scene)
if(MSVC)
    target_compile_options(AxleOpt0203ReviewTests PRIVATE /bigobj /FS)
endif()
add_test(NAME Opt0203ReviewRegressions COMMAND $<TARGET_FILE:AxleOpt0203ReviewTests>)
set_tests_properties(Opt0203ReviewRegressions PROPERTIES LABELS "review;ecs-jobs;sim;cpu" TIMEOUT 60)

list(APPEND AXLE_TEST_TARGETS AxleStaticPluginLifetimeTests AxleSceneDataBoundaryTests AxleOpt0203ReviewTests AxleFoundationUnitTests AxleSceneMutationUnitTests AxleSimulationClockUnitTests AxleM22ScaleScorecardTests AxleEditorCutoverUnitTests AxleRuntimeProductParityUnitTests AxleProjectUnitTests AxleAssetUnitTests AxleAssetFormatUnitTests AxlePrefabUnitTests AxlePrefabVariantUnitTests AxleSceneDataUnitTests AxleSceneCodecUnitTests AxleSharedRuntimePhasesUnitTests AxleRenderUnitTests AxlePluginUnitTests AxleTests AxleMaterialUnitTests AxleVFXCoreTests AxleVFXUnitTests AxleVFXGPUTests AxleAssetInspectorGPUTests AxleAnimationCoreTests AxleAnimationUnitTests AxleJobsECSTests)
list(APPEND AXLE_TEST_TARGETS AxlePluginFoundationTests AxlePluginSelectionTests AxlePluginsPanelWorkflowTests AxlePluginRuntimeTests AxlePluginDocumentGuardTests AxlePluginRestartTests)
list(APPEND AXLE_TEST_TARGETS AxlePrimitiveTests AxleRHIIdentityTests AxleRHIRetirementTests AxleRHIStateTests AxleRHIFrameTests AxleRHIPresentationTests AxleImageSourceTests)
list(APPEND AXLE_TEST_TARGETS AxleTransientGraphTests AxleRHIIndirectTests)
list(APPEND AXLE_TEST_TARGETS AxleLocalShadowRenderingTests AxleLocalShadowTests AxleEnvironmentRenderingTests AxleEnvironmentBakeTests AxleMaterialGraphTests AxleCascadedShadowMapTests AxleCascadedShadowRenderingTests AxleSkinnedRenderingTests AxleDetachedRuntimeAnimationTests AxleDetachedRuntimeVFXTests AxleVFXBenchmarkTests AxleAnimationC11ReferenceTests AxleAnimationC12BenchmarkTests)
if(TARGET AxleVFXStudioTests)
    list(APPEND AXLE_TEST_TARGETS AxleVFXStudioTests)
endif()
list(APPEND AXLE_TEST_TARGETS AxleMaterialGraphCompilerTests AxleMaterialGraphRuntimeTests AxleMaterialGraphResourceTests AxleMaterialGraphSlangTests AxleMaterialGraphOpenGLPolicyTests)
list(APPEND AXLE_TEST_TARGETS AxleRenderLifetimeStressTests AxleM15U10BaselineScorecard)
list(APPEND AXLE_TEST_TARGETS AxleRenderAcceptanceTests)
if(WIN32)
    add_executable(AxleBuildWorkflowTests EXCLUDE_FROM_ALL src/Test_BuildWorkflow.cpp "${CMAKE_SOURCE_DIR}/Editor/src/RuntimeBuild.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
    target_include_directories(AxleBuildWorkflowTests PRIVATE src "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/Editor/generated/$<CONFIG>")
    target_link_libraries(AxleBuildWorkflowTests PRIVATE Axle::Asset Axle::Cooker Axle::Project Axle::Plugin)
    add_dependencies(AxleBuildWorkflowTests AxleRuntime)
    target_compile_definitions(AxleBuildWorkflowTests PRIVATE AXLE_TEST_RUNTIME_EXE="$<TARGET_FILE:AxleRuntime>" AXLE_TEST_RUNTIME_HOST="$<TARGET_FILE:AxleRuntimeHost>")
    list(APPEND AXLE_TEST_TARGETS AxleBuildWorkflowTests AxleScriptLifecycleReviewTests)
    add_test(NAME BuildWorkflowFixtureConfigure COMMAND "${CMAKE_COMMAND}"
        -G "${CMAKE_GENERATOR}"
        -S "${CMAKE_CURRENT_SOURCE_DIR}/src/BuildWorkflowFixture"
        -B "${CMAKE_CURRENT_BINARY_DIR}/Build Workflow Fixture")
    set_tests_properties(BuildWorkflowFixtureConfigure PROPERTIES FIXTURES_SETUP BuildWorkflow)
    add_test(NAME BuildWorkflowTests COMMAND $<TARGET_FILE:AxleBuildWorkflowTests>
        "${CMAKE_COMMAND}" "${CMAKE_CURRENT_BINARY_DIR}/Build Workflow Fixture" "$<CONFIG>")
    set_tests_properties(BuildWorkflowTests PROPERTIES FIXTURES_REQUIRED BuildWorkflow RUN_SERIAL TRUE TIMEOUT 90)

    add_executable(AxlePluginBuildWorkflowTests EXCLUDE_FROM_ALL src/Test_PluginBuildWorkflow.cpp "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
    target_include_directories(AxlePluginBuildWorkflowTests PRIVATE src "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
    target_link_libraries(AxlePluginBuildWorkflowTests PRIVATE Axle::Plugin Axle::Core Axle::PluginRuntime Axle::RuntimeHost)
    add_dependencies(AxlePluginBuildWorkflowTests AxlePluginSDKPackage)
    add_custom_command(TARGET AxlePluginBuildWorkflowTests POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:AxleRuntimeHost>" "$<TARGET_FILE_DIR:AxlePluginBuildWorkflowTests>")
    list(APPEND AXLE_TEST_TARGETS AxlePluginBuildWorkflowTests)
    add_executable(AxleProjectPluginCreatorTests EXCLUDE_FROM_ALL src/Test_ProjectPluginCreator.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/ProjectPluginCreator.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginsPanel.cpp"
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
    target_include_directories(AxleProjectPluginCreatorTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
    target_link_libraries(AxleProjectPluginCreatorTests PRIVATE Axle::Plugin Axle::Project Axle::UI Axle::RuntimeHost)
    add_dependencies(AxleProjectPluginCreatorTests AxlePluginSDKPackage)
    add_custom_command(TARGET AxleProjectPluginCreatorTests POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:AxleRuntimeHost>" "$<TARGET_FILE_DIR:AxleProjectPluginCreatorTests>")
    list(APPEND AXLE_TEST_TARGETS AxleProjectPluginCreatorTests)
    add_test(NAME ProjectPluginCreatorTests COMMAND $<TARGET_FILE:AxleProjectPluginCreatorTests> "${CMAKE_COMMAND}" "${CMAKE_SOURCE_DIR}/Templates/ProjectPlugin")
    set_tests_properties(ProjectPluginCreatorTests PROPERTIES LABELS "plugin;editor;native" TIMEOUT 150 RUN_SERIAL TRUE)
    add_test(NAME PluginBuildWorkflowTests COMMAND $<TARGET_FILE:AxlePluginBuildWorkflowTests>
        "${CMAKE_COMMAND}" "${CMAKE_CURRENT_SOURCE_DIR}/src/PluginBuildFixture" "$<CONFIG>")
    set_tests_properties(PluginBuildWorkflowTests PROPERTIES RUN_SERIAL TRUE TIMEOUT 180)
    add_executable(AxlePluginServicesTests EXCLUDE_FROM_ALL src/Test_PluginServices.cpp "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginEditorServices.cpp")
    target_include_directories(AxlePluginServicesTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
    target_link_libraries(AxlePluginServicesTests PRIVATE Axle::PluginServices Axle::UI Axle::EditorHost)
    add_dependencies(AxlePluginServicesTests AxlePluginSDKPackage)
    add_custom_command(TARGET AxlePluginServicesTests POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:AxleRuntimeHost>" "$<TARGET_FILE_DIR:AxlePluginServicesTests>")
    add_custom_command(TARGET AxlePluginServicesTests POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:AxleEditorHost>" "$<TARGET_FILE_DIR:AxlePluginServicesTests>")
    list(APPEND AXLE_TEST_TARGETS AxlePluginServicesTests)
    add_test(NAME PluginServicesTests COMMAND $<TARGET_FILE:AxlePluginServicesTests> "${CMAKE_COMMAND}" "${CMAKE_CURRENT_SOURCE_DIR}/src/PluginBuildFixture")
    add_executable(AxlePluginSessionTests EXCLUDE_FROM_ALL src/Test_PluginSession.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginRestartSnapshot.cpp"
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginSession.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp"
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginEditorServices.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
    target_include_directories(AxlePluginSessionTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
    target_link_libraries(AxlePluginSessionTests PRIVATE Axle::PluginServices Axle::Cooker Axle::UI Axle::EditorHost)
    add_dependencies(AxlePluginSessionTests AxlePluginSDKPackage)
    add_custom_command(TARGET AxlePluginSessionTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:AxleRuntimeHost>" "$<TARGET_FILE_DIR:AxlePluginSessionTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:AxleEditorHost>" "$<TARGET_FILE_DIR:AxlePluginSessionTests>" VERBATIM)
    list(APPEND AXLE_TEST_TARGETS AxlePluginSessionTests)
    add_executable(AxleOptionalPluginFoundationTests EXCLUDE_FROM_ALL src/Test_OptionalPluginFoundation.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginRestartSnapshot.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginSession.cpp"
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginEditorServices.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
    target_include_directories(AxleOptionalPluginFoundationTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
    target_link_libraries(AxleOptionalPluginFoundationTests PRIVATE Axle::PluginServices Axle::UI Axle::EditorHost)
    add_dependencies(AxleOptionalPluginFoundationTests AxlePluginSDKPackage)
    add_custom_command(TARGET AxleOptionalPluginFoundationTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:AxleRuntimeHost>" "$<TARGET_FILE_DIR:AxleOptionalPluginFoundationTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:AxleEditorHost>" "$<TARGET_FILE_DIR:AxleOptionalPluginFoundationTests>" VERBATIM)
    list(APPEND AXLE_TEST_TARGETS AxleOptionalPluginFoundationTests)
    add_test(NAME OptionalPluginFoundationTests COMMAND $<TARGET_FILE:AxleOptionalPluginFoundationTests> "${CMAKE_COMMAND}" "${CMAKE_SOURCE_DIR}/Plugins")
    set_tests_properties(OptionalPluginFoundationTests PROPERTIES LABELS "plugin;native;foundation" TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME PluginSessionTests COMMAND $<TARGET_FILE:AxlePluginSessionTests> "${CMAKE_COMMAND}" "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/create_project_plugin.py")
    set_tests_properties(PluginSessionTests PROPERTIES TIMEOUT 150 LABELS "plugin;editor;native")
    add_executable(AxlePluginSubmissionTests EXCLUDE_FROM_ALL src/Test_PluginSubmission.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginRestartSnapshot.cpp"
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginSession.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp"
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginEditorServices.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
    target_include_directories(AxlePluginSubmissionTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
    target_link_libraries(AxlePluginSubmissionTests PRIVATE Axle::PluginServices Axle::UI Axle::EditorHost)
    add_dependencies(AxlePluginSubmissionTests AxlePluginSDKPackage)
    add_custom_command(TARGET AxlePluginSubmissionTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:AxleRuntimeHost>" "$<TARGET_FILE_DIR:AxlePluginSubmissionTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:AxleEditorHost>" "$<TARGET_FILE_DIR:AxlePluginSubmissionTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxlePluginSubmissionTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxlePluginSubmissionTests>" VERBATIM)
    list(APPEND AXLE_TEST_TARGETS AxlePluginSubmissionTests)
    set_tests_properties(PluginServicesTests PROPERTIES RUN_SERIAL TRUE LABELS "plugin;scene;cpu" TIMEOUT 180)

    add_executable(AxleVehiclePluginDataTests EXCLUDE_FROM_ALL
        src/Test_VehiclePluginData.cpp
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehicleComponents.cpp")
    target_include_directories(AxleVehiclePluginDataTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include")
    target_link_libraries(AxleVehiclePluginDataTests PRIVATE Axle::Plugin Axle::Core)
    list(APPEND AXLE_TEST_TARGETS AxleVehiclePluginDataTests)
    add_test(NAME VehiclePluginDataTests COMMAND $<TARGET_FILE:AxleVehiclePluginDataTests> "${CMAKE_SOURCE_DIR}")
    set_tests_properties(VehiclePluginDataTests PROPERTIES LABELS "plugin;cpu;vehicle")

    add_executable(AxleVehiclePhysicsTests EXCLUDE_FROM_ALL
        src/Test_VehiclePhysics.cpp
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehicleComponents.cpp"
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehiclePhysics.cpp")
    target_include_directories(AxleVehiclePhysicsTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include"
        "${CMAKE_SOURCE_DIR}/Engine/Physics/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics"
        "${CMAKE_SOURCE_DIR}/ThirdParty/glm")
    target_link_libraries(AxleVehiclePhysicsTests PRIVATE Axle::Physics Axle::Core Axle::Plugin)
    list(APPEND AXLE_TEST_TARGETS AxleVehiclePhysicsTests)
    add_test(NAME VehiclePhysicsTests COMMAND $<TARGET_FILE:AxleVehiclePhysicsTests> "${CMAKE_SOURCE_DIR}")
    set_tests_properties(VehiclePhysicsTests PROPERTIES LABELS "plugin;physics;vehicle;cpu")

    add_executable(AxleVehicleEditorTests EXCLUDE_FROM_ALL
        src/Test_VehicleEditorAuthoring.cpp
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehicleComponents.cpp"
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehiclePhysics.cpp"
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehiclePluginRuntime.cpp")
    target_include_directories(AxleVehicleEditorTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Editor/include"
        "${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include"
        "${CMAKE_SOURCE_DIR}/Engine/Physics/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics"
        "${CMAKE_SOURCE_DIR}/ThirdParty/glm")
    target_link_libraries(AxleVehicleEditorTests PRIVATE Axle::Scene Axle::Physics Axle::Core Axle::Plugin Axle::RuntimeHost)
    add_custom_command(TARGET AxleVehicleEditorTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:AxleRuntimeHost>" "$<TARGET_FILE_DIR:AxleVehicleEditorTests>")
    list(APPEND AXLE_TEST_TARGETS AxleVehicleEditorTests)
    add_test(NAME VehicleEditorTests COMMAND $<TARGET_FILE:AxleVehicleEditorTests> "${CMAKE_SOURCE_DIR}")
    set_tests_properties(VehicleEditorTests PROPERTIES LABELS "plugin;editor;vehicle;cpu")

    add_executable(AxleVehicleAudioVFXTests EXCLUDE_FROM_ALL
        src/Test_VehicleAudioVFX.cpp
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehicleComponents.cpp")
    target_include_directories(AxleVehicleAudioVFXTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/glm")
    target_link_libraries(AxleVehicleAudioVFXTests PRIVATE Axle::Core Axle::Plugin)
    list(APPEND AXLE_TEST_TARGETS AxleVehicleAudioVFXTests)
    add_test(NAME VehicleAudioVFXTests COMMAND $<TARGET_FILE:AxleVehicleAudioVFXTests> "${CMAKE_SOURCE_DIR}")
    set_tests_properties(VehicleAudioVFXTests PROPERTIES LABELS "plugin;audio;vfx;vehicle;cpu")

    add_executable(AxleSplinePluginTests EXCLUDE_FROM_ALL
        src/Test_SplinePlugin.cpp)
    target_include_directories(AxleSplinePluginTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/glm"
        "${CMAKE_SOURCE_DIR}/ThirdParty/entt/src"
        "${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics")
    target_link_libraries(AxleSplinePluginTests PRIVATE Axle::SplineRuntime Axle::Physics Axle::Scene Axle::Core Axle::Plugin)
    list(APPEND AXLE_TEST_TARGETS AxleSplinePluginTests)
    add_test(NAME SplinePluginTests COMMAND $<TARGET_FILE:AxleSplinePluginTests> "${CMAKE_SOURCE_DIR}")
    set_tests_properties(SplinePluginTests PROPERTIES LABELS "plugin;spline;physics;cpu")
endif()
if (TARGET AxleTerrainRuntime)
    add_executable(AxleTerrainPluginTests src/Test_TerrainPlugin.cpp)
    target_include_directories(AxleTerrainPluginTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Editor/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Spline/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/glm"
        "${CMAKE_SOURCE_DIR}/ThirdParty/entt/src"
        "${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics")
    target_link_libraries(AxleTerrainPluginTests PRIVATE Axle::TerrainRuntime Axle::TerrainEditor Axle::SplineRuntime Axle::Physics Axle::Scene Axle::Core Axle::Plugin)
    list(APPEND AXLE_TEST_TARGETS AxleTerrainPluginTests)
    add_test(NAME TerrainPluginTests COMMAND $<TARGET_FILE:AxleTerrainPluginTests> "${CMAKE_SOURCE_DIR}")
    set_tests_properties(TerrainPluginTests PROPERTIES LABELS "plugin;terrain;physics;cpu")
endif()
add_executable(AxleProjectScriptBoundaryTests EXCLUDE_FROM_ALL src/Test_ProjectScriptBoundary.cpp)
target_include_directories(AxleProjectScriptBoundaryTests PRIVATE src "${CMAKE_SOURCE_DIR}/Runtime/src" "${CMAKE_BINARY_DIR}/Editor/generated/$<CONFIG>")
target_link_libraries(AxleProjectScriptBoundaryTests PRIVATE
    Axle::RuntimePlayer
    Axle::Project
    Axle::Scene
    Axle::ScriptTooling
    Axle::UI
    Axle::Physics
    Axle::Core
    Axle::Platform
)
if (MSVC)
    target_compile_options(AxleProjectScriptBoundaryTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleProjectScriptBoundaryTests)
add_dependencies(AxleProjectScriptBoundaryTests AxleRuntimeScripts)
add_custom_command(TARGET AxleProjectScriptBoundaryTests POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:AxleRuntimeHost>" "$<TARGET_FILE_DIR:AxleProjectScriptBoundaryTests>" VERBATIM)
add_test(NAME ProjectScriptBoundaryTests COMMAND $<TARGET_FILE:AxleProjectScriptBoundaryTests> $<TARGET_FILE:AxleRuntimeScripts>)
set_tests_properties(ProjectScriptBoundaryTests PROPERTIES LABELS "script;scene;cpu" TIMEOUT 120)

add_executable(AxleCanvas2DDocumentUnitTests EXCLUDE_FROM_ALL src/Test_Canvas2DDocumentUnit.cpp)
target_link_libraries(AxleCanvas2DDocumentUnitTests PRIVATE Axle::Core Axle::Asset Axle::Scene Axle::UI2D)
if(MSVC)
    target_compile_options(AxleCanvas2DDocumentUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleCanvas2DDocumentUnitTests)
add_test(NAME Canvas2DDocumentUnitTests COMMAND $<TARGET_FILE:AxleCanvas2DDocumentUnitTests>)
set_tests_properties(Canvas2DDocumentUnitTests PROPERTIES LABELS "ui;scene;cpu" TIMEOUT 30)

add_executable(AxleCanvas2DLayoutUnitTests EXCLUDE_FROM_ALL src/Test_Canvas2DLayoutUnit.cpp)
target_link_libraries(AxleCanvas2DLayoutUnitTests PRIVATE Axle::Core Axle::UI2D)
if(MSVC)
    target_compile_options(AxleCanvas2DLayoutUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleCanvas2DLayoutUnitTests)
add_test(NAME Canvas2DLayoutUnitTests COMMAND $<TARGET_FILE:AxleCanvas2DLayoutUnitTests>)
set_tests_properties(Canvas2DLayoutUnitTests PROPERTIES LABELS "ui;cpu" TIMEOUT 30)

add_executable(AxleCanvas2DInputAndBindingTests EXCLUDE_FROM_ALL src/Test_Canvas2DInputAndBindingUnit.cpp)
target_link_libraries(AxleCanvas2DInputAndBindingTests PRIVATE Axle::Core Axle::Scene Axle::UI2D)
if(MSVC)
    target_compile_options(AxleCanvas2DInputAndBindingTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleCanvas2DInputAndBindingTests)
add_test(NAME Canvas2DInputAndBindingUnitTests COMMAND $<TARGET_FILE:AxleCanvas2DInputAndBindingTests>)
set_tests_properties(Canvas2DInputAndBindingUnitTests PROPERTIES LABELS "ui;scene;cpu" TIMEOUT 30)

add_executable(AxleCanvas2DFontAndPacketTests EXCLUDE_FROM_ALL src/Test_Canvas2DFontAndPacketUnit.cpp)
target_link_libraries(AxleCanvas2DFontAndPacketTests PRIVATE Axle::Core Axle::Platform Axle::Renderer Axle::UI2D Axle::Scene)
if(MSVC)
    target_compile_options(AxleCanvas2DFontAndPacketTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleCanvas2DFontAndPacketTests)
add_test(NAME Canvas2DFontAndPacketUnitTests COMMAND $<TARGET_FILE:AxleCanvas2DFontAndPacketTests>)
set_tests_properties(Canvas2DFontAndPacketUnitTests PROPERTIES LABELS "ui;renderer;cpu" TIMEOUT 30)

add_executable(AxleCanvas2DExportValidationTests EXCLUDE_FROM_ALL src/Test_Canvas2DExportValidationUnit.cpp)
target_link_libraries(AxleCanvas2DExportValidationTests PRIVATE Axle::Core Axle::Asset Axle::Cooker Axle::Scene Axle::UI2D)
if(MSVC)
    target_compile_options(AxleCanvas2DExportValidationTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleCanvas2DExportValidationTests)
add_test(NAME Canvas2DExportValidationUnitTests COMMAND $<TARGET_FILE:AxleCanvas2DExportValidationTests>)
set_tests_properties(Canvas2DExportValidationUnitTests PROPERTIES LABELS "ui;asset;scene;cpu" TIMEOUT 30)

if(TARGET Axle::UI)
    add_executable(AxleCanvas2DAndUIBridgeTests EXCLUDE_FROM_ALL src/Test_Canvas2DAndUIBridgeUnit.cpp)
    target_link_libraries(AxleCanvas2DAndUIBridgeTests PRIVATE Axle::Core Axle::Scene Axle::UI2D Axle::UI)
    if(MSVC)
        target_compile_options(AxleCanvas2DAndUIBridgeTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleCanvas2DAndUIBridgeTests)
    add_test(NAME Canvas2DAndUIBridgeUnitTests COMMAND $<TARGET_FILE:AxleCanvas2DAndUIBridgeTests>)
    set_tests_properties(Canvas2DAndUIBridgeUnitTests PROPERTIES LABELS "ui;scene;cpu" TIMEOUT 30)

    add_executable(AxleCanvasDesignerUnitTests EXCLUDE_FROM_ALL src/Test_CanvasDesignerUnit.cpp)
    target_link_libraries(AxleCanvasDesignerUnitTests PRIVATE Axle::Core Axle::Scene Axle::UI2D Axle::UI)
    if(MSVC)
        target_compile_options(AxleCanvasDesignerUnitTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleCanvasDesignerUnitTests)
    add_test(NAME CanvasDesignerUnitTests COMMAND $<TARGET_FILE:AxleCanvasDesignerUnitTests>)
    set_tests_properties(CanvasDesignerUnitTests PROPERTIES LABELS "ui;editor;cpu" TIMEOUT 30)

    # Dedicated Prefab Studio & EntityInspector Variant UI Headless Tests (M21-A0.4)
    add_executable(AxlePrefabStudioUnitTests EXCLUDE_FROM_ALL src/Test_PrefabStudioUnit.cpp)
    target_include_directories(AxlePrefabStudioUnitTests PRIVATE src)
    target_link_libraries(AxlePrefabStudioUnitTests PRIVATE Axle::Core Axle::Asset Axle::SceneData Axle::Scene Axle::Physics Axle::UI)
    if(MSVC)
        target_compile_options(AxlePrefabStudioUnitTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND AXLE_TEST_TARGETS AxlePrefabStudioUnitTests)
    add_test(NAME PrefabStudioUnitTests COMMAND $<TARGET_FILE:AxlePrefabStudioUnitTests>)
    set_tests_properties(PrefabStudioUnitTests PROPERTIES LABELS "scene;ui;editor;cpu" TIMEOUT 30)

    # Dedicated Editor Scene Undo/Redo & Panel Integration Tests (M21-A0.5)
    add_executable(AxleEditorSceneUndoTests EXCLUDE_FROM_ALL src/Test_EditorSceneUndo.cpp)
    target_include_directories(AxleEditorSceneUndoTests PRIVATE src)
    target_link_libraries(AxleEditorSceneUndoTests PRIVATE Axle::Core Axle::Asset Axle::SceneData Axle::Scene Axle::Physics Axle::UI)
    if(MSVC)
        target_compile_options(AxleEditorSceneUndoTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND AXLE_TEST_TARGETS AxleEditorSceneUndoTests)
    add_test(NAME EditorSceneUndoTests COMMAND $<TARGET_FILE:AxleEditorSceneUndoTests>)
    set_tests_properties(EditorSceneUndoTests PROPERTIES LABELS "scene;ui;editor;cpu" TIMEOUT 30)
endif()

# Dedicated Pure-CPU SceneTransactionHistory Zero-Disk Undo/Redo Unit Tests (M21-A0.5)
add_executable(AxleSceneUndoUnitTests EXCLUDE_FROM_ALL src/Test_SceneUndoUnit.cpp)
target_include_directories(AxleSceneUndoUnitTests PRIVATE src)
target_link_libraries(AxleSceneUndoUnitTests PRIVATE Axle::Core Axle::Asset Axle::SceneData Axle::Scene Axle::Physics)
if(MSVC)
    target_compile_options(AxleSceneUndoUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleSceneUndoUnitTests)
add_test(NAME SceneUndoUnitTests COMMAND $<TARGET_FILE:AxleSceneUndoUnitTests>)
set_tests_properties(SceneUndoUnitTests PROPERTIES LABELS "scene;cpu" TIMEOUT 30)

add_executable(AxleScriptPersistenceAndReflectionTests EXCLUDE_FROM_ALL src/Test_ScriptPersistenceAndReflectionUnit.cpp)
target_link_libraries(AxleScriptPersistenceAndReflectionTests PRIVATE Axle::Core Axle::SceneData Axle::Scene Axle::Physics)
if(MSVC)
    target_compile_options(AxleScriptPersistenceAndReflectionTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleScriptPersistenceAndReflectionTests)
add_test(NAME ScriptPersistenceAndReflectionUnitTests COMMAND $<TARGET_FILE:AxleScriptPersistenceAndReflectionTests>)
set_tests_properties(ScriptPersistenceAndReflectionUnitTests PROPERTIES LABELS "script;scene;cpu" TIMEOUT 30)

add_executable(AxleActorGameplayTests EXCLUDE_FROM_ALL src/Test_ActorGameplayUnit.cpp)
target_link_libraries(AxleActorGameplayTests PRIVATE Axle::Core Axle::SceneData Axle::SceneRendering Axle::Scene Axle::Physics Axle::Project)
if(MSVC)
    target_compile_options(AxleActorGameplayTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleActorGameplayTests)
add_test(NAME ActorGameplayUnitTests COMMAND $<TARGET_FILE:AxleActorGameplayTests>)
set_tests_properties(ActorGameplayUnitTests PROPERTIES LABELS "scene;physics;cpu" TIMEOUT 30)

add_executable(AxleCameraFoundationTests EXCLUDE_FROM_ALL src/Test_CameraFoundationUnit.cpp)
target_include_directories(AxleCameraFoundationTests PRIVATE rendering)
target_link_libraries(AxleCameraFoundationTests PRIVATE Axle::Core Axle::SceneData Axle::Renderer Axle::RHI Axle::SceneRendering Axle::Scene)
if(MSVC)
    target_compile_options(AxleCameraFoundationTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET AxleCameraFoundationTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleCameraFoundationTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleCameraFoundationTests>/dxil.dll")
endif()
list(APPEND AXLE_TEST_TARGETS AxleCameraFoundationTests)
add_test(NAME CameraFoundationUnitTests COMMAND $<TARGET_FILE:AxleCameraFoundationTests>)
set_tests_properties(CameraFoundationUnitTests PROPERTIES LABELS "renderer;scene;cpu" TIMEOUT 30)

add_executable(AxleCameraDirectorTests EXCLUDE_FROM_ALL src/Test_CameraDirectorUnit.cpp)
target_include_directories(AxleCameraDirectorTests PRIVATE rendering)
target_link_libraries(AxleCameraDirectorTests PRIVATE Axle::Core Axle::SceneData Axle::Renderer Axle::RHI Axle::Physics Axle::Audio Axle::SceneRendering Axle::Scene)
if(MSVC)
    target_compile_options(AxleCameraDirectorTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET AxleCameraDirectorTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleCameraDirectorTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleCameraDirectorTests>/dxil.dll")
endif()
list(APPEND AXLE_TEST_TARGETS AxleCameraDirectorTests)
add_test(NAME CameraDirectorUnitTests COMMAND $<TARGET_FILE:AxleCameraDirectorTests>)
set_tests_properties(CameraDirectorUnitTests PROPERTIES LABELS "scene;physics;renderer;cpu" TIMEOUT 30)

add_executable(AxleEditorCameraUXTests EXCLUDE_FROM_ALL src/Test_EditorCameraUXUnit.cpp)
target_include_directories(AxleEditorCameraUXTests PRIVATE rendering)
target_link_libraries(AxleEditorCameraUXTests PRIVATE Axle::Core Axle::SceneData Axle::Renderer Axle::RHI Axle::SceneRendering Axle::Scene)
if(MSVC)
    target_compile_options(AxleEditorCameraUXTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET AxleEditorCameraUXTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleEditorCameraUXTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleEditorCameraUXTests>/dxil.dll")
endif()
list(APPEND AXLE_TEST_TARGETS AxleEditorCameraUXTests)
add_test(NAME EditorCameraUXUnitTests COMMAND $<TARGET_FILE:AxleEditorCameraUXTests>)
set_tests_properties(EditorCameraUXUnitTests PROPERTIES LABELS "renderer;scene;cpu" TIMEOUT 30)

set(AXLE_VFX_REGRESSION_TARGETS
    AxleVFXCoreTests
    AxleVFXUnitTests
    AxleRenderUnitTests
    AxleAnimationUnitTests
    AxleVehicleAudioVFXTests
    AxleMaterialGraphTests
    AxleMaterialGraphCompilerTests
    AxleMaterialUnitTests
)
if(TARGET AxleMaterialGraphStudioUnitTests)
    list(APPEND AXLE_VFX_REGRESSION_TARGETS AxleMaterialGraphStudioUnitTests)
endif()
if(TARGET AxleVFXStudioTests)
    list(APPEND AXLE_VFX_REGRESSION_TARGETS AxleVFXStudioTests)
endif()
if(TARGET AxleVFXGPUTests)
    list(APPEND AXLE_VFX_REGRESSION_TARGETS AxleVFXGPUTests)
endif()
if(TARGET AxleDetachedRuntimeVFXTests)
    list(APPEND AXLE_VFX_REGRESSION_TARGETS AxleDetachedRuntimeVFXTests)
endif()
if(TARGET AxleRHIIndirectTests)
    list(APPEND AXLE_VFX_REGRESSION_TARGETS AxleRHIIndirectTests)
endif()
if(TARGET AxleVFXBenchmarkTests)
    list(APPEND AXLE_VFX_REGRESSION_TARGETS AxleVFXBenchmarkTests)
endif()
add_custom_target(AxleVFXRegressionTests DEPENDS ${AXLE_VFX_REGRESSION_TARGETS})

add_executable(AxleCookerCLIUnitTests EXCLUDE_FROM_ALL src/Test_CookerCLIUnit.cpp)
target_link_libraries(AxleCookerCLIUnitTests PRIVATE Axle::Cooker Axle::Core Axle::Asset Axle::Project)
add_dependencies(AxleCookerCLIUnitTests AxleCooker)
target_compile_definitions(AxleCookerCLIUnitTests PRIVATE AXLE_COOKER_EXE="$<TARGET_FILE:AxleCooker>")
if(MSVC)
    target_compile_options(AxleCookerCLIUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleCookerCLIUnitTests)
add_test(NAME CookerCLIUnitTests COMMAND $<TARGET_FILE:AxleCookerCLIUnitTests>)
set_tests_properties(CookerCLIUnitTests PROPERTIES LABELS "cooker;cli;cpu" TIMEOUT 60)

add_executable(AxleCookerGraphUnitTests EXCLUDE_FROM_ALL src/Test_CookGraphUnit.cpp)
target_link_libraries(AxleCookerGraphUnitTests PRIVATE
    Axle::Cooker Axle::Core Axle::Asset Axle::Animation Axle::VFX Axle::Project Axle::Plugin)
if(MSVC)
    target_compile_options(AxleCookerGraphUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleCookerGraphUnitTests)
add_test(NAME CookGraphUnitTests COMMAND $<TARGET_FILE:AxleCookerGraphUnitTests>)
set_tests_properties(CookGraphUnitTests PROPERTIES LABELS "cooker;graph;cpu" TIMEOUT 60)

add_executable(AxleCookerLintTests EXCLUDE_FROM_ALL src/Test_CookerLintUnit.cpp)
target_link_libraries(AxleCookerLintTests PRIVATE
    Axle::Cooker Axle::Core Axle::Asset Axle::Animation Axle::VFX Axle::Project Axle::Plugin Axle::SceneData)
add_dependencies(AxleCookerLintTests AxleCooker)
target_compile_definitions(AxleCookerLintTests PRIVATE AXLE_COOKER_EXE="$<TARGET_FILE:AxleCooker>")
if(MSVC)
    target_compile_options(AxleCookerLintTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleCookerLintTests)
add_test(NAME AxleCookerLintTests COMMAND $<TARGET_FILE:AxleCookerLintTests>)
set_tests_properties(AxleCookerLintTests PROPERTIES LABELS "cooker;lint;cpu" TIMEOUT 60)

add_executable(AxleDerivedCacheUnitTests EXCLUDE_FROM_ALL src/Test_DerivedCacheUnit.cpp)
target_link_libraries(AxleDerivedCacheUnitTests PRIVATE
    Axle::Cooker Axle::Core Axle::Asset Axle::Project)
if(MSVC)
    target_compile_options(AxleDerivedCacheUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleDerivedCacheUnitTests)
add_test(NAME DerivedCacheUnitTests COMMAND $<TARGET_FILE:AxleDerivedCacheUnitTests>)
set_tests_properties(DerivedCacheUnitTests PROPERTIES LABELS "cooker;cache;cpu" TIMEOUT 60)

add_executable(AxlePackageV2UnitTests EXCLUDE_FROM_ALL src/Test_PackageV2Unit.cpp)
target_link_libraries(AxlePackageV2UnitTests PRIVATE Axle::Core)
target_compile_definitions(AxlePackageV2UnitTests PRIVATE AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
if(MSVC)
    target_compile_options(AxlePackageV2UnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxlePackageV2UnitTests)
add_test(NAME PackageV2UnitTests COMMAND $<TARGET_FILE:AxlePackageV2UnitTests>)
set_tests_properties(PackageV2UnitTests PROPERTIES LABELS "core;package;cpu" TIMEOUT 90)

add_executable(AxleStrictVFSAndAudioTests EXCLUDE_FROM_ALL src/Test_StrictVFSAndAudio.cpp)
target_include_directories(AxleStrictVFSAndAudioTests PRIVATE "${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src")
target_link_libraries(AxleStrictVFSAndAudioTests PRIVATE
    Axle::Core Axle::Audio Axle::Asset Axle::Cooker Axle::RHI Axle::Scene Axle::SceneRendering Axle::UI2D)
target_compile_definitions(AxleStrictVFSAndAudioTests PRIVATE AXLE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
if(MSVC)
    target_compile_options(AxleStrictVFSAndAudioTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleStrictVFSAndAudioTests)
add_test(NAME StrictVFSAndAudioTests COMMAND $<TARGET_FILE:AxleStrictVFSAndAudioTests>)
set_tests_properties(StrictVFSAndAudioTests PROPERTIES LABELS "core;vfs;audio;cooker;cpu" TIMEOUT 90)

add_executable(AxleCookerFaultAndDeterminismTests EXCLUDE_FROM_ALL src/Test_CookerFaultAndDeterminism.cpp)
target_link_libraries(AxleCookerFaultAndDeterminismTests PRIVATE
    Axle::Cooker Axle::Core Axle::Asset Axle::Project Axle::Scene Axle::Animation Axle::VFX)
add_dependencies(AxleCookerFaultAndDeterminismTests AxleCooker AxleRuntime)
target_compile_definitions(AxleCookerFaultAndDeterminismTests PRIVATE
    AXLE_COOKER_EXE="$<TARGET_FILE:AxleCooker>"
    AXLE_RUNTIME_EXE="$<TARGET_FILE:AxleRuntime>"
    AXLE_RUNTIME_DIR="$<TARGET_FILE_DIR:AxleRuntime>"
    AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(MSVC)
    target_compile_options(AxleCookerFaultAndDeterminismTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET AxleCookerFaultAndDeterminismTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleCookerFaultAndDeterminismTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleCookerFaultAndDeterminismTests>/dxil.dll")
endif()
list(APPEND AXLE_TEST_TARGETS AxleCookerFaultAndDeterminismTests)
add_test(NAME CookerFaultAndDeterminismTests COMMAND $<TARGET_FILE:AxleCookerFaultAndDeterminismTests>)
set_tests_properties(CookerFaultAndDeterminismTests PROPERTIES LABELS "cooker;fault;determinism;cpu" RUN_SERIAL TRUE TIMEOUT 240)

add_executable(AxleStaticMeshLODTests EXCLUDE_FROM_ALL src/Test_StaticMeshLODUnit.cpp)
target_link_libraries(AxleStaticMeshLODTests PRIVATE Axle::Core Axle::Asset Axle::Cooker)
if(MSVC)
    target_compile_options(AxleStaticMeshLODTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleStaticMeshLODTests)
add_test(NAME StaticMeshLODUnitTests COMMAND $<TARGET_FILE:AxleStaticMeshLODTests>)
set_tests_properties(StaticMeshLODUnitTests PROPERTIES LABELS "asset;cooker;cpu;m23" TIMEOUT 60)

add_executable(AxleSkeletalMeshLODTests EXCLUDE_FROM_ALL src/Test_SkeletalMeshLODUnit.cpp)
target_link_libraries(AxleSkeletalMeshLODTests PRIVATE Axle::Core Axle::Asset Axle::Animation Axle::Cooker Axle::Scene Axle::SceneRendering)
if(MSVC)
    target_compile_options(AxleSkeletalMeshLODTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleSkeletalMeshLODTests)
add_test(NAME SkeletalMeshLODUnitTests COMMAND $<TARGET_FILE:AxleSkeletalMeshLODTests>)
set_tests_properties(SkeletalMeshLODUnitTests PROPERTIES LABELS "animation;asset;cooker;cpu;m23" TIMEOUT 60)

add_executable(AxleLODSelectionTests EXCLUDE_FROM_ALL src/Test_LODSelectionUnit.cpp)
target_link_libraries(AxleLODSelectionTests PRIVATE Axle::Core Axle::Renderer Axle::Asset Axle::Cooker)
if(MSVC)
    target_compile_options(AxleLODSelectionTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleLODSelectionTests)
add_test(NAME LODSelectionUnitTests COMMAND $<TARGET_FILE:AxleLODSelectionTests>)
set_tests_properties(LODSelectionUnitTests PROPERTIES LABELS "renderer;lod;cpu;m23" TIMEOUT 60)

add_executable(AxleLODRenderingGPUTests EXCLUDE_FROM_ALL src/Test_LODRenderingGPU.cpp)
target_link_libraries(AxleLODRenderingGPUTests PRIVATE
    Axle::SceneRendering Axle::Scene Axle::Renderer Axle::Asset Axle::Animation Axle::Cooker Axle::RHI Axle::Core)
if(WIN32)
    add_custom_command(TARGET AxleLODRenderingGPUTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleLODRenderingGPUTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleLODRenderingGPUTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleLODRenderingGPUTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleLODRenderingGPUTests)
foreach(backend dx12 vulkan)
    add_test(NAME LODRenderingGPU_${backend} COMMAND $<TARGET_FILE:AxleLODRenderingGPUTests> ${backend})
    set_tests_properties(LODRenderingGPU_${backend} PROPERTIES LABELS "renderer;lod;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

add_executable(AxleGPUInstanceStreamTests EXCLUDE_FROM_ALL src/Test_GPUInstanceStream.cpp)
target_link_libraries(AxleGPUInstanceStreamTests PRIVATE
    Axle::SceneRendering Axle::Scene Axle::Renderer Axle::Asset Axle::Animation Axle::RHI Axle::Core)
target_compile_definitions(AxleGPUInstanceStreamTests PRIVATE AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET AxleGPUInstanceStreamTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleGPUInstanceStreamTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleGPUInstanceStreamTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleGPUInstanceStreamTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleGPUInstanceStreamTests)
add_test(NAME GPUInstanceStreamCPU COMMAND $<TARGET_FILE:AxleGPUInstanceStreamTests> cpu)
set_tests_properties(GPUInstanceStreamCPU PROPERTIES LABELS "renderer;scene;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME GPUInstanceStream_${backend} COMMAND $<TARGET_FILE:AxleGPUInstanceStreamTests> ${backend})
    set_tests_properties(GPUInstanceStream_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

# Dedicated GPU Indirect Frustum + Discrete-LOD Culling & ShadowPass Indirect Test Target (M23-D2.1 / M23-D2.2)
add_executable(AxleGPUIndirectCullingTests EXCLUDE_FROM_ALL src/Test_GPUIndirectCulling.cpp)
target_link_libraries(AxleGPUIndirectCullingTests PRIVATE
    Axle::SceneRendering Axle::Scene Axle::Renderer Axle::RHI Axle::Core)
target_compile_definitions(AxleGPUIndirectCullingTests PRIVATE AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET AxleGPUIndirectCullingTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleGPUIndirectCullingTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleGPUIndirectCullingTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleGPUIndirectCullingTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleGPUIndirectCullingTests)
add_test(NAME GPUIndirectCullingCPU COMMAND $<TARGET_FILE:AxleGPUIndirectCullingTests> cpu)
set_tests_properties(GPUIndirectCullingCPU PROPERTIES LABELS "renderer;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME GPUIndirectCulling_${backend} COMMAND $<TARGET_FILE:AxleGPUIndirectCullingTests> ${backend})
    set_tests_properties(GPUIndirectCulling_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

add_executable(AxleFlatMeshletAndAdmissionTests EXCLUDE_FROM_ALL src/Test_FlatMeshletAndAdmission.cpp)
target_link_libraries(AxleFlatMeshletAndAdmissionTests PRIVATE
    Axle::SceneRendering Axle::Scene Axle::Cooker Axle::Asset Axle::Renderer Axle::RHI Axle::Core)
target_compile_definitions(AxleFlatMeshletAndAdmissionTests PRIVATE AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET AxleFlatMeshletAndAdmissionTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleFlatMeshletAndAdmissionTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleFlatMeshletAndAdmissionTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleFlatMeshletAndAdmissionTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleFlatMeshletAndAdmissionTests)
add_test(NAME FlatMeshletAdmissionCPU COMMAND $<TARGET_FILE:AxleFlatMeshletAndAdmissionTests> cpu)
set_tests_properties(FlatMeshletAdmissionCPU PROPERTIES LABELS "asset;cooker;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME FlatMeshletAdmission_${backend} COMMAND $<TARGET_FILE:AxleFlatMeshletAndAdmissionTests> ${backend})
    set_tests_properties(FlatMeshletAdmission_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

add_executable(AxleClusterConeAndHiZTests EXCLUDE_FROM_ALL src/Test_ClusterConeAndHiZCulling.cpp)
target_link_libraries(AxleClusterConeAndHiZTests PRIVATE
    Axle::SceneRendering Axle::Scene Axle::Cooker Axle::Asset Axle::Renderer Axle::RHI Axle::Core)
target_compile_definitions(AxleClusterConeAndHiZTests PRIVATE AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET AxleClusterConeAndHiZTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleClusterConeAndHiZTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleClusterConeAndHiZTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleClusterConeAndHiZTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleClusterConeAndHiZTests)
add_test(NAME ClusterConeAndHiZCPU COMMAND $<TARGET_FILE:AxleClusterConeAndHiZTests> cpu)
set_tests_properties(ClusterConeAndHiZCPU PROPERTIES LABELS "renderer;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME ClusterConeAndHiZ_${backend} COMMAND $<TARGET_FILE:AxleClusterConeAndHiZTests> ${backend})
    set_tests_properties(ClusterConeAndHiZ_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

add_executable(AxleClusteredForwardPlusTests EXCLUDE_FROM_ALL src/Test_ClusteredForwardPlus.cpp)
target_link_libraries(AxleClusteredForwardPlusTests PRIVATE
    Axle::SceneRendering Axle::Scene Axle::MaterialGraphCompiler Axle::Renderer Axle::RHI Axle::Core)
target_compile_definitions(AxleClusteredForwardPlusTests PRIVATE AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET AxleClusteredForwardPlusTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleClusteredForwardPlusTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleClusteredForwardPlusTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleClusteredForwardPlusTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleClusteredForwardPlusTests)
add_test(NAME ClusteredForwardPlusCPU COMMAND $<TARGET_FILE:AxleClusteredForwardPlusTests> cpu)
set_tests_properties(ClusteredForwardPlusCPU PROPERTIES LABELS "renderer;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME ClusteredForwardPlus_${backend} COMMAND $<TARGET_FILE:AxleClusteredForwardPlusTests> ${backend})
    set_tests_properties(ClusteredForwardPlus_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(AxleVisibilityBufferBindlessTests EXCLUDE_FROM_ALL src/Test_VisibilityBufferAndBindless.cpp)
target_link_libraries(AxleVisibilityBufferBindlessTests PRIVATE
    Axle::SceneRendering Axle::Scene Axle::Renderer Axle::RHI Axle::Core)
target_compile_definitions(AxleVisibilityBufferBindlessTests PRIVATE AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET AxleVisibilityBufferBindlessTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleVisibilityBufferBindlessTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleVisibilityBufferBindlessTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleVisibilityBufferBindlessTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleVisibilityBufferBindlessTests)
add_test(NAME VisibilityBufferBindlessCPU COMMAND $<TARGET_FILE:AxleVisibilityBufferBindlessTests> cpu)
set_tests_properties(VisibilityBufferBindlessCPU PROPERTIES LABELS "renderer;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME VisibilityBufferBindless_${backend} COMMAND $<TARGET_FILE:AxleVisibilityBufferBindlessTests> ${backend})
    set_tests_properties(VisibilityBufferBindless_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(AxleClusterDAGTests EXCLUDE_FROM_ALL src/Test_ClusterDAG.cpp)
target_link_libraries(AxleClusterDAGTests PRIVATE
    Axle::Cooker Axle::SceneRendering Axle::Scene Axle::Asset Axle::Renderer Axle::RHI Axle::Core)
target_compile_definitions(AxleClusterDAGTests PRIVATE AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET AxleClusterDAGTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleClusterDAGTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleClusterDAGTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleClusterDAGTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleClusterDAGTests)
add_test(NAME ClusterDAGCPU COMMAND $<TARGET_FILE:AxleClusterDAGTests> cpu)
set_tests_properties(ClusterDAGCPU PROPERTIES LABELS "renderer;asset;cooker;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME ClusterDAG_${backend} COMMAND $<TARGET_FILE:AxleClusterDAGTests> ${backend})
    set_tests_properties(ClusterDAG_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(AxleM23HybridVisibilityIntegrationTests EXCLUDE_FROM_ALL src/Test_M23HybridVisibilityIntegration.cpp)
target_link_libraries(AxleM23HybridVisibilityIntegrationTests PRIVATE
    Axle::SceneRendering Axle::Scene Axle::MaterialGraphCompiler Axle::Asset Axle::Renderer Axle::RHI Axle::Core)
target_compile_definitions(AxleM23HybridVisibilityIntegrationTests PRIVATE AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET AxleM23HybridVisibilityIntegrationTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleM23HybridVisibilityIntegrationTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleM23HybridVisibilityIntegrationTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleM23HybridVisibilityIntegrationTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleM23HybridVisibilityIntegrationTests)
add_test(NAME M23HybridVisibilityIntegrationCPU COMMAND $<TARGET_FILE:AxleM23HybridVisibilityIntegrationTests> cpu)
set_tests_properties(M23HybridVisibilityIntegrationCPU PROPERTIES LABELS "renderer;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME M23HybridVisibilityIntegration_${backend} COMMAND $<TARGET_FILE:AxleM23HybridVisibilityIntegrationTests> ${backend})
    set_tests_properties(M23HybridVisibilityIntegration_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(AxleMeshShaderVisibilityTests EXCLUDE_FROM_ALL src/Test_MeshShaderVisibility.cpp)
target_link_libraries(AxleMeshShaderVisibilityTests PRIVATE
    Axle::Cooker Axle::SceneRendering Axle::Scene Axle::Asset Axle::Renderer Axle::RHI Axle::Core)
target_compile_definitions(AxleMeshShaderVisibilityTests PRIVATE AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET AxleMeshShaderVisibilityTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleMeshShaderVisibilityTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleMeshShaderVisibilityTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleMeshShaderVisibilityTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleMeshShaderVisibilityTests)
add_test(NAME MeshShaderVisibilityCPU COMMAND $<TARGET_FILE:AxleMeshShaderVisibilityTests> cpu)
set_tests_properties(MeshShaderVisibilityCPU PROPERTIES LABELS "renderer;rhi;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME MeshShaderVisibility_${backend} COMMAND $<TARGET_FILE:AxleMeshShaderVisibilityTests> ${backend})
    set_tests_properties(MeshShaderVisibility_${backend} PROPERTIES LABELS "renderer;rhi;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(AxleVisBufferBinningTests EXCLUDE_FROM_ALL src/Test_VisBufferBinning.cpp)
target_link_libraries(AxleVisBufferBinningTests PRIVATE
    Axle::SceneRendering Axle::Scene Axle::Asset Axle::Renderer Axle::RHI Axle::Core)
target_compile_definitions(AxleVisBufferBinningTests PRIVATE AXLE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET AxleVisBufferBinningTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleVisBufferBinningTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleVisBufferBinningTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleVisBufferBinningTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleVisBufferBinningTests)
add_test(NAME VisBufferBinningCPU COMMAND $<TARGET_FILE:AxleVisBufferBinningTests> cpu)
set_tests_properties(VisBufferBinningCPU PROPERTIES LABELS "renderer;rhi;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME VisBufferBinning_${backend} COMMAND $<TARGET_FILE:AxleVisBufferBinningTests> ${backend})
    set_tests_properties(VisBufferBinning_${backend} PROPERTIES LABELS "renderer;rhi;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(AxleM23AcceptanceAndScorecardTests EXCLUDE_FROM_ALL src/Test_M23AcceptanceAndScorecard.cpp)
target_link_libraries(AxleM23AcceptanceAndScorecardTests PRIVATE
    Axle::Cooker Axle::SceneRendering Axle::Scene Axle::Asset Axle::Renderer Axle::RHI Axle::Core glad glfw)
if(WIN32)
    target_link_libraries(AxleM23AcceptanceAndScorecardTests PRIVATE psapi)
    add_custom_command(TARGET AxleM23AcceptanceAndScorecardTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:AxleM23AcceptanceAndScorecardTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:AxleM23AcceptanceAndScorecardTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(AxleM23AcceptanceAndScorecardTests PRIVATE /bigobj /FS)
endif()
list(APPEND AXLE_TEST_TARGETS AxleM23AcceptanceAndScorecardTests)
add_test(NAME M23AcceptanceCPU COMMAND $<TARGET_FILE:AxleM23AcceptanceAndScorecardTests> cpu)
set_tests_properties(M23AcceptanceCPU PROPERTIES LABELS "renderer;cooker;cpu;m23" TIMEOUT 90)
foreach(backend dx12 vulkan gl)
    add_test(NAME M23Acceptance_${backend} COMMAND $<TARGET_FILE:AxleM23AcceptanceAndScorecardTests> ${backend})
    set_tests_properties(M23Acceptance_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 360)
endforeach()

list(REMOVE_DUPLICATES AXLE_TEST_TARGETS)
add_custom_target(AxleAllTests DEPENDS ${AXLE_TEST_TARGETS} AxleRHIFoundationTests AxleRHIResourceTests AxleRHIResourceViewTests AxleRHIErrorTests AxleRHIIndirectTests AxleRenderServiceTests AxleRuntimeRenderTests AxlePreviewRenderTests AxleArchitectureStressTests)

# Explicit review gate for known OPT-06 contract failures. Keep out of the
# routine regression suite until the incomplete plugin candidate is repaired.
add_executable(AxleOpt06ReviewProbes EXCLUDE_FROM_ALL
    plugin/Opt06ReviewProbes.cpp "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
target_include_directories(AxleOpt06ReviewProbes PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src")
target_link_libraries(AxleOpt06ReviewProbes PRIVATE Axle::Plugin Axle::PluginRuntime Axle::Scene)
add_dependencies(AxleOpt06ReviewProbes AxlePluginRuntimeGood)
if(MSVC)
    target_compile_options(AxleOpt06ReviewProbes PRIVATE /bigobj /FS)
endif()

foreach(testTarget IN LISTS AXLE_TEST_TARGETS)
    target_include_directories(${testTarget} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(${testTarget} PRIVATE
        AXLE_TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        AXLE_TEST_WORKSPACE_DIR="${AXLE_TEST_WORKSPACE}"
        AXLE_TEST_CMAKE_GENERATOR="${CMAKE_GENERATOR}")
    add_dependencies(${testTarget} AxleTestResources)
    if(AXLE_USE_PCH)
        get_target_property(_axle_test_srcs ${testTarget} SOURCES)
        set(_axle_test_cpp_count 0)
        foreach(_src IN LISTS _axle_test_srcs)
            if(_src MATCHES "\\.cpp$")
                math(EXPR _axle_test_cpp_count "${_axle_test_cpp_count} + 1")
            endif()
        endforeach()
        if(_axle_test_cpp_count GREATER_EQUAL 3)
            axle_target_pch(${testTarget} CORE)
        endif()
    endif()
endforeach()
