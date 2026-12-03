add_executable(KiteLocalShadowRenderingTests EXCLUDE_FROM_ALL src/Test_LocalShadowRendering.cpp)
target_link_libraries(KiteLocalShadowRenderingTests PRIVATE Kite::SceneRendering Kite::Scene)
option(KITE_ENABLE_LOCAL_SHADOW_GPU_TESTS "Register physical local shadow map tests" OFF)
if(KITE_ENABLE_LOCAL_SHADOW_GPU_TESTS)
    foreach(backend dx12 vulkan)
        add_test(NAME LocalShadowGPU_${backend} COMMAND $<TARGET_FILE:KiteLocalShadowRenderingTests> ${backend} "${CMAKE_CURRENT_BINARY_DIR}/LocalShadows/$<CONFIG>/${backend}")
        set_tests_properties(LocalShadowGPU_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "lighting;gpu" RUN_SERIAL TRUE TIMEOUT 180)
    endforeach()
endif()
if(WIN32)
    add_custom_command(TARGET KiteLocalShadowRenderingTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteLocalShadowRenderingTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteLocalShadowRenderingTests>/dxil.dll")
endif()
add_executable(KiteLocalShadowTests EXCLUDE_FROM_ALL src/Test_LocalShadows.cpp)
target_link_libraries(KiteLocalShadowTests PRIVATE Kite::Renderer)
add_test(NAME LocalShadowTests COMMAND $<TARGET_FILE:KiteLocalShadowTests>)
set_tests_properties(LocalShadowTests PROPERTIES LABELS "lighting;cpu" TIMEOUT 30)
add_executable(KiteStaticPluginLifetimeTests EXCLUDE_FROM_ALL src/Test_StaticPluginLifetime.cpp)
target_link_libraries(KiteStaticPluginLifetimeTests PRIVATE Kite::PluginRuntime)
add_test(NAME StaticPluginLifetimeTests COMMAND $<TARGET_FILE:KiteStaticPluginLifetimeTests>)
add_executable(KiteArchitectureStressTests EXCLUDE_FROM_ALL src/ArchitectureStressMain.cpp)
target_link_libraries(KiteArchitectureStressTests PRIVATE Kite::Physics Kite::SceneData)
add_test(NAME ArchitectureStressTests COMMAND $<TARGET_FILE:KiteArchitectureStressTests>)
set_tests_properties(ArchitectureStressTests PROPERTIES LABELS "architecture;ecs-jobs;physics;cpu" TIMEOUT 120)
add_executable(KiteMaterialGraphTests EXCLUDE_FROM_ALL src/Test_MaterialGraph.cpp)
target_link_libraries(KiteMaterialGraphTests PRIVATE Kite::Asset)
add_test(NAME MaterialGraphTests COMMAND $<TARGET_FILE:KiteMaterialGraphTests>
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.kiteasset"
    "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraph/$<CONFIG>")
set_tests_properties(MaterialGraphTests PROPERTIES LABELS "asset;material;cpu" TIMEOUT 30)
add_executable(KiteEnvironmentBakeTests EXCLUDE_FROM_ALL src/Test_EnvironmentBake.cpp)
target_link_libraries(KiteEnvironmentBakeTests PRIVATE Kite::Renderer)
add_test(NAME EnvironmentBakeTests COMMAND $<TARGET_FILE:KiteEnvironmentBakeTests>)
set_tests_properties(EnvironmentBakeTests PROPERTIES LABELS "environment;lighting;cpu" TIMEOUT 90)
add_executable(KiteEnvironmentRenderingTests EXCLUDE_FROM_ALL
    src/Test_EnvironmentRendering.cpp rendering/Test_M15_OcclusionRendering.cpp
    rendering/Test_M15_OcclusionSurfaceRendering.cpp rendering/Test_M15_HiZRendering.cpp
    rendering/Test_M15_ReflectionCaptureRendering.cpp rendering/Test_M15_FroxelFogRendering.cpp
    rendering/Test_M15_DDGIRendering.cpp rendering/Test_M15_PostTemporalRendering.cpp
    rendering/Test_M15_AdvancedMaterialRendering.cpp)
target_include_directories(KiteEnvironmentRenderingTests PRIVATE rendering)
target_link_libraries(KiteEnvironmentRenderingTests PRIVATE Kite::SceneRendering Kite::Scene KiteRenderContractOracles glad glfw)
target_compile_definitions(KiteEnvironmentRenderingTests PRIVATE
    KITE_GTAO_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/GTAO.hlsl"
    KITE_HIZ_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/HiZ.hlsl")
option(KITE_ENABLE_ENVIRONMENT_GPU_TESTS "Register physical D3D12/Vulkan/OpenGL HDR and IBL tests" OFF)
if(KITE_ENABLE_ENVIRONMENT_GPU_TESTS)
    foreach(backend dx12 vulkan gl)
        add_test(NAME EnvironmentGPU_${backend} COMMAND $<TARGET_FILE:KiteEnvironmentRenderingTests> ${backend} "${CMAKE_CURRENT_BINARY_DIR}/Environment/$<CONFIG>/${backend}")
        set_tests_properties(EnvironmentGPU_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "environment;lighting;gpu" RUN_SERIAL TRUE TIMEOUT 180)
    endforeach()
endif()
if(WIN32)
    add_custom_command(TARGET KiteEnvironmentRenderingTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteEnvironmentRenderingTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteEnvironmentRenderingTests>/dxil.dll")
endif()
add_executable(KiteCascadedShadowMapTests EXCLUDE_FROM_ALL src/Test_CascadedShadowMap.cpp)
target_link_libraries(KiteCascadedShadowMapTests PRIVATE Kite::Renderer)
add_test(NAME CascadedShadowMapTests COMMAND $<TARGET_FILE:KiteCascadedShadowMapTests>)
set_tests_properties(CascadedShadowMapTests PROPERTIES LABELS "renderer;lighting;cpu" TIMEOUT 30)
add_executable(KiteCascadedShadowRenderingTests EXCLUDE_FROM_ALL src/Test_CascadedShadowRendering.cpp)
target_link_libraries(KiteCascadedShadowRenderingTests PRIVATE Kite::SceneRendering Kite::Scene)
option(KITE_ENABLE_CASCADE_GPU_TESTS "Register physical D3D12/Vulkan cascaded shadow tests" OFF)
if(KITE_ENABLE_CASCADE_GPU_TESTS)
    foreach(backend dx12 vulkan)
        add_test(NAME CascadedShadowGPU_${backend} COMMAND $<TARGET_FILE:KiteCascadedShadowRenderingTests> ${backend} "${CMAKE_CURRENT_BINARY_DIR}/CascadedShadows/$<CONFIG>/${backend}")
        set_tests_properties(CascadedShadowGPU_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "lighting;gpu" RUN_SERIAL TRUE TIMEOUT 180)
    endforeach()
endif()
if(WIN32)
    add_custom_command(TARGET KiteCascadedShadowRenderingTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteCascadedShadowRenderingTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteCascadedShadowRenderingTests>/dxil.dll")
endif()
add_executable(KiteSkinnedRenderingTests EXCLUDE_FROM_ALL src/Test_SkinnedRenderingGPU.cpp)
target_link_libraries(KiteSkinnedRenderingTests PRIVATE Kite::SceneRendering Kite::Scene Kite::Cooker glad glfw)
target_compile_definitions(KiteSkinnedRenderingTests PRIVATE
    KITE_FORWARD_PBR_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ForwardPBR.hlsl"
    KITE_SKINNING_COMMON_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SkinningCommon.hlsli"
    KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
option(KITE_ENABLE_SKINNED_GPU_TESTS "Register physical D3D12/Vulkan skinned rendering tests" OFF)
if(KITE_ENABLE_SKINNED_GPU_TESTS)
    foreach(backend dx12 vulkan)
        add_test(NAME SkinnedGPU_${backend} COMMAND $<TARGET_FILE:KiteSkinnedRenderingTests> ${backend})
        set_tests_properties(SkinnedGPU_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "animation;render;gpu" RUN_SERIAL TRUE TIMEOUT 180)
    endforeach()
endif()
if(WIN32)
    add_custom_command(TARGET KiteSkinnedRenderingTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteSkinnedRenderingTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteSkinnedRenderingTests>/dxil.dll")
endif()

add_executable(KiteDetachedRuntimeAnimationTests EXCLUDE_FROM_ALL src/Test_DetachedRuntimeAnimation.cpp)
target_link_libraries(KiteDetachedRuntimeAnimationTests PRIVATE
    Kite::Core Kite::Asset Kite::Cooker Kite::Animation Kite::Project Kite::RHI Kite::Renderer Kite::Scene Kite::SceneRendering)
add_dependencies(KiteDetachedRuntimeAnimationTests KiteRuntime KiteRuntimeScripts)
target_compile_definitions(KiteDetachedRuntimeAnimationTests PRIVATE
    KITE_DETACHED_RUNTIME_DIR="$<TARGET_FILE_DIR:KiteRuntime>"
    KITE_DETACHED_RUNTIME_EXE="$<TARGET_FILE:KiteRuntime>")
add_test(NAME AnimationDetachedCookUnitTests COMMAND $<TARGET_FILE:KiteDetachedRuntimeAnimationTests> cook)
set_tests_properties(AnimationDetachedCookUnitTests PROPERTIES LABELS "animation;asset;cpu" TIMEOUT 60)

add_executable(KiteAnimationC11ReferenceTests EXCLUDE_FROM_ALL src/Test_AnimationC11Reference.cpp)
target_link_libraries(KiteAnimationC11ReferenceTests PRIVATE
    Kite::Core Kite::Asset Kite::Cooker Kite::Animation Kite::Physics Kite::Project Kite::RHI Kite::Renderer Kite::Scene Kite::SceneRendering)
add_dependencies(KiteAnimationC11ReferenceTests KiteRuntime KiteRuntimeScripts)
target_compile_definitions(KiteAnimationC11ReferenceTests PRIVATE
    KITE_DETACHED_RUNTIME_DIR="$<TARGET_FILE_DIR:KiteRuntime>"
    KITE_DETACHED_RUNTIME_EXE="$<TARGET_FILE:KiteRuntime>")
if(MSVC)
    target_compile_options(KiteAnimationC11ReferenceTests PRIVATE /bigobj /FS)
endif()
add_test(NAME AnimationC11ReferenceCookUnitTests COMMAND $<TARGET_FILE:KiteAnimationC11ReferenceTests> cook)
set_tests_properties(AnimationC11ReferenceCookUnitTests PROPERTIES LABELS "animation;asset;cpu" TIMEOUT 120)

add_executable(KiteAnimationC12BenchmarkTests EXCLUDE_FROM_ALL src/Test_AnimationC12Benchmark.cpp)
target_link_libraries(KiteAnimationC12BenchmarkTests PRIVATE
    Kite::Core Kite::Asset Kite::Animation Kite::Physics Kite::Project Kite::RHI Kite::Renderer Kite::Scene)
target_compile_definitions(KiteAnimationC12BenchmarkTests PRIVATE
    KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(MSVC)
    target_compile_options(KiteAnimationC12BenchmarkTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET KiteAnimationC12BenchmarkTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteAnimationC12BenchmarkTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteAnimationC12BenchmarkTests>/dxil.dll")
endif()
add_test(NAME AnimationC12BenchmarkUnitTests COMMAND $<TARGET_FILE:KiteAnimationC12BenchmarkTests> cpu)
set_tests_properties(AnimationC12BenchmarkUnitTests PROPERTIES LABELS "animation;benchmark;cpu" TIMEOUT 120)
add_executable(KiteMaterialGraphCompilerTests EXCLUDE_FROM_ALL src/Test_MaterialGraphCompiler.cpp)
target_link_libraries(KiteMaterialGraphCompilerTests PRIVATE Kite::Asset Kite::SceneRendering Kite::Scene)
target_include_directories(KiteMaterialGraphCompilerTests PRIVATE src)
target_compile_definitions(KiteMaterialGraphCompilerTests PRIVATE KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
add_test(NAME MaterialGraphCompilerTests COMMAND $<TARGET_FILE:KiteMaterialGraphCompilerTests> policy
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.kiteasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphCompiler/$<CONFIG>/policy")
set_tests_properties(MaterialGraphCompilerTests PROPERTIES LABELS "material;compiler;cpu" TIMEOUT 240)
add_executable(KiteMaterialGraphOpenGLPolicyTests EXCLUDE_FROM_ALL src/Test_MaterialGraphOpenGLPolicy.cpp)
target_link_libraries(KiteMaterialGraphOpenGLPolicyTests PRIVATE Kite::SceneRendering Kite::Scene)
add_test(NAME MaterialGraphOpenGLPolicyTests COMMAND $<TARGET_FILE:KiteMaterialGraphOpenGLPolicyTests>)
set_tests_properties(MaterialGraphOpenGLPolicyTests PROPERTIES LABELS "material;opengl;cpu" TIMEOUT 60)
option(KITE_ENABLE_MATERIAL_GRAPH_GPU_TESTS "Register physical DX12/Vulkan graph compiler image tests" OFF)
add_executable(KiteMaterialGraphSlangTests EXCLUDE_FROM_ALL src/Test_MaterialGraphSlang.cpp)
target_link_libraries(KiteMaterialGraphSlangTests PRIVATE Kite::SceneRendering Kite::Scene)
target_include_directories(KiteMaterialGraphSlangTests PRIVATE src)
target_compile_definitions(KiteMaterialGraphSlangTests PRIVATE KITE_EXPECT_SLANG=$<BOOL:${KITE_ENABLE_SLANG}>
    KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
add_test(NAME MaterialGraphCompilerSelectionTests COMMAND $<TARGET_FILE:KiteMaterialGraphSlangTests> selection
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.kiteasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphSlang/$<CONFIG>")
if(KITE_ENABLE_SLANG)
    add_test(NAME MaterialGraphSlangTests COMMAND $<TARGET_FILE:KiteMaterialGraphSlangTests> policy
        "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.kiteasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphSlang/$<CONFIG>")
    set_tests_properties(MaterialGraphSlangTests PROPERTIES LABELS "material;slang;cpu" TIMEOUT 120)
    if(KITE_ENABLE_MATERIAL_GRAPH_GPU_TESTS)
        foreach(backend dx12 vulkan)
            add_test(NAME MaterialGraphSlangGPU_${backend} COMMAND $<TARGET_FILE:KiteMaterialGraphSlangTests> ${backend}
                "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.kiteasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphSlang/$<CONFIG>")
            set_tests_properties(MaterialGraphSlangGPU_${backend} PROPERTIES LABELS "material;slang;gpu" RUN_SERIAL TRUE TIMEOUT 120)
        endforeach()
    endif()
endif()
set_tests_properties(MaterialGraphCompilerSelectionTests PROPERTIES LABELS "material;compiler;cpu" TIMEOUT 60)
add_executable(KiteMaterialGraphRuntimeTests EXCLUDE_FROM_ALL src/Test_MaterialGraphRuntime.cpp)
target_link_libraries(KiteMaterialGraphRuntimeTests PRIVATE Kite::SceneRendering Kite::Scene)
target_include_directories(KiteMaterialGraphRuntimeTests PRIVATE src)
target_compile_definitions(KiteMaterialGraphRuntimeTests PRIVATE KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
add_test(NAME MaterialGraphRuntimeTests COMMAND $<TARGET_FILE:KiteMaterialGraphRuntimeTests> policy
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.kiteasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphRuntime/$<CONFIG>")
set_tests_properties(MaterialGraphRuntimeTests PROPERTIES LABELS "material;compiler;cpu" TIMEOUT 120)
add_executable(KiteMaterialGraphResourceTests EXCLUDE_FROM_ALL src/Test_MaterialGraphResources.cpp)
target_link_libraries(KiteMaterialGraphResourceTests PRIVATE Kite::SceneRendering Kite::Scene)
target_include_directories(KiteMaterialGraphResourceTests PRIVATE src)
target_compile_definitions(KiteMaterialGraphResourceTests PRIVATE KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
add_test(NAME MaterialGraphResourceTests COMMAND $<TARGET_FILE:KiteMaterialGraphResourceTests> policy
    "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.kiteasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphResources/$<CONFIG>")
set_tests_properties(MaterialGraphResourceTests PROPERTIES LABELS "material;resource;cpu" TIMEOUT 120)
if(KITE_ENABLE_MATERIAL_GRAPH_GPU_TESTS)
    foreach(backend dx12 vulkan)
        add_test(NAME MaterialGraphResourceGPU_${backend} COMMAND $<TARGET_FILE:KiteMaterialGraphResourceTests> ${backend}
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.kiteasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphResources/$<CONFIG>")
        set_tests_properties(MaterialGraphResourceGPU_${backend} PROPERTIES LABELS "material;resource;gpu" RUN_SERIAL TRUE TIMEOUT 120)
        add_test(NAME MaterialGraphRuntimeGPU_${backend} COMMAND $<TARGET_FILE:KiteMaterialGraphRuntimeTests> ${backend}
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.kiteasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphRuntime/$<CONFIG>")
        set_tests_properties(MaterialGraphRuntimeGPU_${backend} PROPERTIES LABELS "material;gpu" RUN_SERIAL TRUE TIMEOUT 120)
        add_test(NAME MaterialGraphGPU_${backend} COMMAND $<TARGET_FILE:KiteMaterialGraphCompilerTests> ${backend}
            "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph/M_RustMetal.kiteasset" "${CMAKE_CURRENT_BINARY_DIR}/MaterialGraphCompiler/$<CONFIG>/${backend}")
        set_tests_properties(MaterialGraphGPU_${backend} PROPERTIES LABELS "material;gpu" RUN_SERIAL TRUE TIMEOUT 120)
    endforeach()
endif()
if(WIN32)
    add_custom_command(TARGET KiteMaterialGraphSlangTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphSlangTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphSlangTests>/dxil.dll")
    add_custom_command(TARGET KiteMaterialGraphOpenGLPolicyTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphOpenGLPolicyTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphOpenGLPolicyTests>/dxil.dll")
    add_custom_command(TARGET KiteMaterialGraphResourceTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphResourceTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphResourceTests>/dxil.dll")
    add_custom_command(TARGET KiteMaterialGraphRuntimeTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphRuntimeTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphRuntimeTests>/dxil.dll")
    add_custom_command(TARGET KiteMaterialGraphCompilerTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/Engine/Resources" "${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>/Resources"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphCompilerTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphCompilerTests>/dxil.dll")
endif()
if(NOT KITE_BUILD_EDITOR)
    add_executable(KitePluginFoundationTests EXCLUDE_FROM_ALL src/Test_PluginFoundation.cpp)
    target_link_libraries(KitePluginFoundationTests PRIVATE Kite::Plugin Kite::Project)
    add_test(NAME PluginFoundationTests COMMAND $<TARGET_FILE:KitePluginFoundationTests>)
    add_custom_target(KiteAllTests DEPENDS KiteLocalShadowRenderingTests KiteLocalShadowTests KiteEnvironmentRenderingTests KiteEnvironmentBakeTests KiteCascadedShadowRenderingTests KitePluginFoundationTests KiteStaticPluginLifetimeTests KiteArchitectureStressTests KiteMaterialGraphTests KiteCascadedShadowMapTests KiteMaterialGraphCompilerTests KiteMaterialGraphRuntimeTests KiteMaterialGraphResourceTests KiteMaterialGraphSlangTests KiteMaterialGraphOpenGLPolicyTests)
    return()
endif()

# Dedicated Test Executable for Automated Verifications
add_executable(KiteTests EXCLUDE_FROM_ALL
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
    target_compile_options(KiteTests PRIVATE /bigobj /FS)
endif()

# Tests own their writable workspace; fixture source data is never an Editor asset root.
set(KITE_TEST_WORKSPACE "${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
add_custom_target(KiteTestResources
    COMMAND ${CMAKE_COMMAND} -E make_directory "${KITE_TEST_WORKSPACE}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Assets" "${KITE_TEST_WORKSPACE}/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/Engine/Resources" "${KITE_TEST_WORKSPACE}/Resources"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "${KITE_TEST_WORKSPACE}/dxcompiler.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "${KITE_TEST_WORKSPACE}/dxil.dll"
    VERBATIM)

# Demo scripts belong to fixture tests, not the production Editor/Runtime module.
file(GLOB KITE_FIXTURE_SCRIPT_HEADERS "${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Assets/scripts/*.hpp")
set(KITE_FIXTURE_INCLUDES "// Generated test-fixture script includes\n")
foreach(script IN LISTS KITE_FIXTURE_SCRIPT_HEADERS)
    string(APPEND KITE_FIXTURE_INCLUDES "#include \"${script}\"\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/AutoScripts.inc" CONTENT "${KITE_FIXTURE_INCLUDES}")
add_library(KiteTestScripts SHARED EXCLUDE_FROM_ALL "${CMAKE_SOURCE_DIR}/Editor/src/Scripts/ScriptsModule.cpp")
set_target_properties(KiteTestScripts PROPERTIES OUTPUT_NAME KiteScripts)
target_include_directories(KiteTestScripts PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" Fixtures/Assets/scripts)
target_compile_definitions(KiteTestScripts PRIVATE KITE_SCRIPTS_DLL KITE_SCRIPT_BUILD_DLL)
target_link_libraries(KiteTestScripts PRIVATE Kite::Scene)
add_dependencies(KiteTestScripts KiteTestResources)
add_custom_command(TARGET KiteTestScripts POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:KiteTestScripts>" "${KITE_TEST_WORKSPACE}/$<TARGET_FILE_NAME:KiteTestScripts>"
    VERBATIM)
add_dependencies(KiteTests KiteTestResources KiteTestScripts)

target_include_directories(KiteTests PRIVATE
    src
    Fixtures/Assets/scripts
)

target_link_libraries(KiteTests PRIVATE
    Kite::Core
    Kite::Platform
    Kite::RHI
    Kite::Renderer
    Kite::Audio
    Kite::Asset
    Kite::UI
    Kite::UI2D
    Kite::Physics
    Kite::Scene
    Kite::ScriptTooling
    Kite::Project
    Kite::Spline
    Kite::Terrain
    Kite::TerrainEditor
    Kite::Animation
    Kite::VFX
)



# Dedicated CPU-Only Material Unit Test Target (Phase 38.3)
add_executable(KiteMaterialUnitTests EXCLUDE_FROM_ALL
    src/MaterialUnitTestMain.cpp
    src/Test_MaterialSerializationUnit.cpp
    src/Test_MaterialTextureSelectionUnit.cpp
    src/Test_MaterialBindingPlanUnit.cpp
    src/Test_MaterialProgramCacheUnit.cpp
    src/Test_ShaderDragDropUnit.cpp
    src/Test_MaterialAcceptance.cpp
)

target_include_directories(KiteMaterialUnitTests PRIVATE
    src
)

target_link_libraries(KiteMaterialUnitTests PRIVATE
    Kite::Core
    Kite::Platform
    Kite::Renderer
    Kite::Scene
    Kite::SceneRendering
)

if (MSVC)
    target_compile_options(KiteMaterialUnitTests PRIVATE /bigobj /FS)
endif()

add_test(NAME MaterialUnitTests COMMAND $<TARGET_FILE:KiteMaterialUnitTests>)

# Dedicated CPU-Only VFX Unit Test Target (Phase 39)
add_executable(KiteVFXUnitTests EXCLUDE_FROM_ALL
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

target_include_directories(KiteVFXUnitTests PRIVATE
    src
)

target_link_libraries(KiteVFXUnitTests PRIVATE
    Kite::Core
    Kite::Platform
    Kite::Renderer
    Kite::Asset
    Kite::VFX
    Kite::Scene
    Kite::UI
)

if (MSVC)
    target_compile_options(KiteVFXUnitTests PRIVATE /bigobj /FS)
endif()

add_test(NAME VFXUnitTests COMMAND $<TARGET_FILE:KiteVFXUnitTests>)

if(TARGET Kite::UI)
    add_executable(KiteEditorThemeTests EXCLUDE_FROM_ALL src/Test_EditorThemeAndIconsUnit.cpp)
    target_link_libraries(KiteEditorThemeTests PRIVATE Kite::Core Kite::UI)
    if(MSVC)
        target_compile_options(KiteEditorThemeTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND KITE_TEST_TARGETS KiteEditorThemeTests)
    add_test(NAME EditorThemeTests COMMAND $<TARGET_FILE:KiteEditorThemeTests>)
    set_tests_properties(EditorThemeTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "ui;cpu" TIMEOUT 30)

    add_executable(KiteEditorWidgetsTests EXCLUDE_FROM_ALL src/Test_EditorWidgetsUnit.cpp)
    target_link_libraries(KiteEditorWidgetsTests PRIVATE Kite::Core Kite::UI)
    if(MSVC)
        target_compile_options(KiteEditorWidgetsTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND KITE_TEST_TARGETS KiteEditorWidgetsTests)
    add_test(NAME EditorWidgetsTests COMMAND $<TARGET_FILE:KiteEditorWidgetsTests>)
    set_tests_properties(EditorWidgetsTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "ui;cpu" TIMEOUT 30)

    add_executable(KiteNodeCanvasUnitTests EXCLUDE_FROM_ALL src/Test_NodeCanvasUnit.cpp)
    target_link_libraries(KiteNodeCanvasUnitTests PRIVATE Kite::Core Kite::Asset Kite::UI)
    if(MSVC)
        target_compile_options(KiteNodeCanvasUnitTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND KITE_TEST_TARGETS KiteNodeCanvasUnitTests)
    add_test(NAME NodeCanvasUnitTests COMMAND $<TARGET_FILE:KiteNodeCanvasUnitTests>)
    set_tests_properties(NodeCanvasUnitTests PROPERTIES LABELS "ui;material;cpu" TIMEOUT 30)

    add_executable(KiteMaterialGraphStudioUnitTests EXCLUDE_FROM_ALL src/Test_MaterialGraphStudioUnit.cpp)
    target_include_directories(KiteMaterialGraphStudioUnitTests PRIVATE src)
    target_link_libraries(KiteMaterialGraphStudioUnitTests PRIVATE Kite::Core Kite::Asset Kite::Scene Kite::UI)
    target_compile_definitions(KiteMaterialGraphStudioUnitTests PRIVATE KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
    if(MSVC)
        target_compile_options(KiteMaterialGraphStudioUnitTests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET KiteMaterialGraphStudioUnitTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphStudioUnitTests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphStudioUnitTests>/dxil.dll")
    endif()
    list(APPEND KITE_TEST_TARGETS KiteMaterialGraphStudioUnitTests)
    add_test(NAME MaterialGraphStudioUnitTests COMMAND $<TARGET_FILE:KiteMaterialGraphStudioUnitTests>)
    set_tests_properties(MaterialGraphStudioUnitTests PROPERTIES LABELS "ui;material;cpu" TIMEOUT 120)

    add_executable(KiteVFXStudioTests EXCLUDE_FROM_ALL src/Test_VFXStudio.cpp)
    target_include_directories(KiteVFXStudioTests PRIVATE src)
    target_link_libraries(KiteVFXStudioTests PRIVATE Kite::Core Kite::Asset Kite::Scene Kite::VFX Kite::UI glad glfw)
    target_compile_definitions(KiteVFXStudioTests PRIVATE KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
    if(MSVC)
        target_compile_options(KiteVFXStudioTests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET KiteVFXStudioTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteVFXStudioTests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteVFXStudioTests>/dxil.dll")
    endif()
    list(APPEND KITE_TEST_TARGETS KiteVFXStudioTests)
    add_test(NAME VFXStudioTests COMMAND $<TARGET_FILE:KiteVFXStudioTests> --headless)
    set_tests_properties(VFXStudioTests PROPERTIES LABELS "vfx;ui;cpu" TIMEOUT 120)

    add_executable(KiteAnimationStudioTests EXCLUDE_FROM_ALL
        src/Test_AnimationStudioB11.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/DocumentGuard.cpp")
    target_include_directories(KiteAnimationStudioTests PRIVATE
        src
        "${CMAKE_SOURCE_DIR}/Editor/src")
    target_link_libraries(KiteAnimationStudioTests PRIVATE
        Kite::Core
        Kite::Asset
        Kite::Animation
        Kite::Project
        Kite::Scene
        Kite::UI
        glad
        glfw)
    target_compile_definitions(KiteAnimationStudioTests PRIVATE
        KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>"
        KITE_ANIMATION_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Animation")
    if(MSVC)
        target_compile_options(KiteAnimationStudioTests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET KiteAnimationStudioTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteAnimationStudioTests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteAnimationStudioTests>/dxil.dll")
    endif()
    list(APPEND KITE_TEST_TARGETS KiteAnimationStudioTests)
    add_test(NAME AnimationStudioUnitTests COMMAND $<TARGET_FILE:KiteAnimationStudioTests> cpu)
    set_tests_properties(AnimationStudioUnitTests PROPERTIES LABELS "animation;ui;cpu" TIMEOUT 120)

    add_executable(KiteAnimationStudioB12Tests EXCLUDE_FROM_ALL
        src/Test_AnimationStudioB12.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/DocumentGuard.cpp")
    target_include_directories(KiteAnimationStudioB12Tests PRIVATE
        src
        "${CMAKE_SOURCE_DIR}/Editor/src")
    target_link_libraries(KiteAnimationStudioB12Tests PRIVATE
        Kite::Core
        Kite::Asset
        Kite::Animation
        Kite::Project
        Kite::Scene
        Kite::UI
        glad
        glfw)
    target_compile_definitions(KiteAnimationStudioB12Tests PRIVATE
        KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>"
        KITE_ANIMATION_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Animation")
    if(MSVC)
        target_compile_options(KiteAnimationStudioB12Tests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET KiteAnimationStudioB12Tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteAnimationStudioB12Tests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteAnimationStudioB12Tests>/dxil.dll")
    endif()
    list(APPEND KITE_TEST_TARGETS KiteAnimationStudioB12Tests)
    add_test(NAME AnimationStudioB12UnitTests COMMAND $<TARGET_FILE:KiteAnimationStudioB12Tests> cpu)
    set_tests_properties(AnimationStudioB12UnitTests PROPERTIES LABELS "animation;ui;cpu" TIMEOUT 120)

    add_executable(KiteAnimationStudioB21Tests EXCLUDE_FROM_ALL
        src/Test_AnimationStudioB21.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/DocumentGuard.cpp")
    target_include_directories(KiteAnimationStudioB21Tests PRIVATE
        src
        "${CMAKE_SOURCE_DIR}/Editor/src")
    target_link_libraries(KiteAnimationStudioB21Tests PRIVATE
        Kite::Core
        Kite::Asset
        Kite::Animation
        Kite::Project
        Kite::Scene
        Kite::UI
        glad
        glfw)
    target_compile_definitions(KiteAnimationStudioB21Tests PRIVATE
        KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>"
        KITE_ANIMATION_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Animation")
    if(MSVC)
        target_compile_options(KiteAnimationStudioB21Tests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET KiteAnimationStudioB21Tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteAnimationStudioB21Tests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteAnimationStudioB21Tests>/dxil.dll")
    endif()
    list(APPEND KITE_TEST_TARGETS KiteAnimationStudioB21Tests)
    add_test(NAME AnimationStudioB21UnitTests COMMAND $<TARGET_FILE:KiteAnimationStudioB21Tests> cpu)
    set_tests_properties(AnimationStudioB21UnitTests PROPERTIES LABELS "animation;ui;cpu" TIMEOUT 120)

    add_executable(KiteAnimationStudioB22Tests EXCLUDE_FROM_ALL
        src/Test_AnimationStudioB22.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/DocumentGuard.cpp")
    target_include_directories(KiteAnimationStudioB22Tests PRIVATE
        src
        "${CMAKE_SOURCE_DIR}/Editor/src")
    target_link_libraries(KiteAnimationStudioB22Tests PRIVATE
        Kite::Core
        Kite::Asset
        Kite::Cooker
        Kite::Animation
        Kite::Project
        Kite::Scene
        Kite::UI
        glad
        glfw)
    target_compile_definitions(KiteAnimationStudioB22Tests PRIVATE
        KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>"
        KITE_ANIMATION_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/Animation")
    if(MSVC)
        target_compile_options(KiteAnimationStudioB22Tests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET KiteAnimationStudioB22Tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteAnimationStudioB22Tests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteAnimationStudioB22Tests>/dxil.dll")
    endif()
    list(APPEND KITE_TEST_TARGETS KiteAnimationStudioB22Tests)
    add_test(NAME AnimationStudioB22UnitTests COMMAND $<TARGET_FILE:KiteAnimationStudioB22Tests> cpu)
    set_tests_properties(AnimationStudioB22UnitTests PROPERTIES LABELS "animation;ui;cpu" TIMEOUT 120)

    add_executable(KiteMaterialGraphStudioGPUTests EXCLUDE_FROM_ALL src/Test_MaterialGraphStudioGPU.cpp)
    target_include_directories(KiteMaterialGraphStudioGPUTests PRIVATE src)
    target_link_libraries(KiteMaterialGraphStudioGPUTests PRIVATE Kite::Core Kite::Asset Kite::Scene Kite::UI glad glfw)
    target_compile_definitions(KiteMaterialGraphStudioGPUTests PRIVATE KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
    if(MSVC)
        target_compile_options(KiteMaterialGraphStudioGPUTests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET KiteMaterialGraphStudioGPUTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphStudioGPUTests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphStudioGPUTests>/dxil.dll")
    endif()
    if(KITE_ENABLE_MATERIAL_GRAPH_GPU_TESTS)
        foreach(backend dx12 vulkan)
            add_test(NAME MaterialGraphStudioGPU_${backend} COMMAND $<TARGET_FILE:KiteMaterialGraphStudioGPUTests> ${backend})
            set_tests_properties(MaterialGraphStudioGPU_${backend} PROPERTIES LABELS "ui;material;gpu" RUN_SERIAL TRUE TIMEOUT 120)
        endforeach()
    endif()

    add_executable(KiteMaterialGraphAcceptanceTests EXCLUDE_FROM_ALL src/Test_MaterialGraphAcceptance.cpp)
    target_include_directories(KiteMaterialGraphAcceptanceTests PRIVATE src)
    target_link_libraries(KiteMaterialGraphAcceptanceTests PRIVATE Kite::Core Kite::Asset Kite::Cooker Kite::Project Kite::Scene Kite::UI glad glfw)
    target_compile_definitions(KiteMaterialGraphAcceptanceTests PRIVATE
        KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>"
        KITE_MATERIAL_GRAPH_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/Fixtures/MaterialGraph")
    if(MSVC)
        target_compile_options(KiteMaterialGraphAcceptanceTests PRIVATE /bigobj /FS)
    endif()
    if(WIN32)
        add_custom_command(TARGET KiteMaterialGraphAcceptanceTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphAcceptanceTests>/dxcompiler.dll"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteMaterialGraphAcceptanceTests>/dxil.dll")
    endif()
    list(APPEND KITE_TEST_TARGETS KiteMaterialGraphAcceptanceTests)
    if(KITE_ENABLE_MATERIAL_GRAPH_GPU_TESTS)
        foreach(backend dx12 vulkan)
            add_test(NAME MaterialGraphAcceptanceGPU_${backend} COMMAND $<TARGET_FILE:KiteMaterialGraphAcceptanceTests> ${backend})
            set_tests_properties(MaterialGraphAcceptanceGPU_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "ui;material;gpu" RUN_SERIAL TRUE TIMEOUT 240)
        endforeach()
    endif()
endif()



# Pure-CPU VFX foundation tests: links ONLY Kite::VFX (and transitively Core + Asset).
add_executable(KiteVFXCoreTests EXCLUDE_FROM_ALL src/VFXCoreTestMain.cpp)
target_include_directories(KiteVFXCoreTests PRIVATE src)
target_compile_definitions(KiteVFXCoreTests PRIVATE KITE_VFX_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(KiteVFXCoreTests PRIVATE Kite::VFX)
if(MSVC)
    target_compile_options(KiteVFXCoreTests PRIVATE /bigobj /FS)
endif()
add_test(NAME VFXCoreTests COMMAND $<TARGET_FILE:KiteVFXCoreTests>)
set_tests_properties(VFXCoreTests PROPERTIES LABELS "vfx;cpu" TIMEOUT 30)

# Permanent AssetInspector D3D12 descriptor/texture retirement regression (isolated from VFX).
add_executable(KiteAssetInspectorGPUTests EXCLUDE_FROM_ALL src/AssetInspectorGPUTestMain.cpp src/Test_AssetInspectorLifetimeGPU.cpp)
target_include_directories(KiteAssetInspectorGPUTests PRIVATE src)
target_link_libraries(KiteAssetInspectorGPUTests PRIVATE Kite::Scene Kite::Asset Kite::UI)
if(MSVC)
    target_compile_options(KiteAssetInspectorGPUTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET KiteAssetInspectorGPUTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll $<TARGET_FILE_DIR:KiteAssetInspectorGPUTests>/dxcompiler.dll
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll $<TARGET_FILE_DIR:KiteAssetInspectorGPUTests>/dxil.dll)
endif()

# Opt-in physical GPU verification. CPU-only environments never silently substitute a mock.
add_executable(KiteVFXGPUTests EXCLUDE_FROM_ALL src/VFXGPUTestMain.cpp src/Test_VFXRendering.cpp src/Test_AssetInspectorLifetimeGPU.cpp)
target_include_directories(KiteVFXGPUTests PRIVATE src)
target_link_libraries(KiteVFXGPUTests PRIVATE Kite::Scene Kite::VFX Kite::Asset Kite::UI)
target_compile_definitions(KiteVFXGPUTests PRIVATE KITE_VFX_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(WIN32)
    add_custom_command(TARGET KiteVFXGPUTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll $<TARGET_FILE_DIR:KiteVFXGPUTests>/dxcompiler.dll
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll $<TARGET_FILE_DIR:KiteVFXGPUTests>/dxil.dll)
endif()

add_executable(KiteRHIIndirectTests EXCLUDE_FROM_ALL src/Test_RHIIndirectFoundation.cpp)
target_link_libraries(KiteRHIIndirectTests PRIVATE Kite::Core Kite::RHI Kite::Renderer)
if(WIN32)
    add_custom_command(TARGET KiteRHIIndirectTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll $<TARGET_FILE_DIR:KiteRHIIndirectTests>/dxcompiler.dll
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll $<TARGET_FILE_DIR:KiteRHIIndirectTests>/dxil.dll)
endif()

option(KITE_ENABLE_VFX_GPU_TESTS "Register physical DX12/Vulkan VFX readback tests" OFF)
if(KITE_ENABLE_VFX_GPU_TESTS)
    foreach(backend D3D12 Vulkan)
        add_test(NAME VFXGPU_${backend} COMMAND $<TARGET_FILE:KiteVFXGPUTests>)
        set_tests_properties(VFXGPU_${backend} PROPERTIES ENVIRONMENT "KITE_VFX_TEST_BACKEND=${backend}" LABELS "gpu;vfx" RUN_SERIAL TRUE)
    endforeach()
endif()
add_test(NAME RHIIndirectFoundation_D3D12 COMMAND $<TARGET_FILE:KiteRHIIndirectTests> dx12)
add_test(NAME RHIIndirectFoundation_Vulkan COMMAND $<TARGET_FILE:KiteRHIIndirectTests> vulkan)
set_tests_properties(RHIIndirectFoundation_D3D12 RHIIndirectFoundation_Vulkan PROPERTIES LABELS "gpu;rhi;indirect;m23" RUN_SERIAL TRUE TIMEOUT 60)

add_executable(KiteDetachedRuntimeVFXTests EXCLUDE_FROM_ALL src/Test_DetachedRuntimeVFX.cpp)
target_link_libraries(KiteDetachedRuntimeVFXTests PRIVATE
    Kite::Core Kite::Asset Kite::Cooker Kite::VFX Kite::Project Kite::RHI Kite::Renderer Kite::Scene)
add_dependencies(KiteDetachedRuntimeVFXTests KiteRuntime KiteRuntimeScripts)
target_compile_definitions(KiteDetachedRuntimeVFXTests PRIVATE
    KITE_DETACHED_RUNTIME_DIR="$<TARGET_FILE_DIR:KiteRuntime>"
    KITE_DETACHED_RUNTIME_EXE="$<TARGET_FILE:KiteRuntime>"
    KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(MSVC)
    target_compile_options(KiteDetachedRuntimeVFXTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET KiteDetachedRuntimeVFXTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteDetachedRuntimeVFXTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteDetachedRuntimeVFXTests>/dxil.dll")
endif()
add_test(NAME DetachedRuntimeVFXTests COMMAND $<TARGET_FILE:KiteDetachedRuntimeVFXTests> cook)
set_tests_properties(DetachedRuntimeVFXTests PROPERTIES LABELS "vfx;asset;cpu" TIMEOUT 180)

add_executable(KiteVFXBenchmarkTests EXCLUDE_FROM_ALL src/Test_VFXBenchmark.cpp)
target_link_libraries(KiteVFXBenchmarkTests PRIVATE
    Kite::Core Kite::Asset Kite::VFX Kite::Physics Kite::Project Kite::RHI Kite::Renderer Kite::Scene Kite::SceneRendering)
target_compile_definitions(KiteVFXBenchmarkTests PRIVATE
    KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders"
    KITE_VFX_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(MSVC)
    target_compile_options(KiteVFXBenchmarkTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET KiteVFXBenchmarkTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteVFXBenchmarkTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteVFXBenchmarkTests>/dxil.dll")
endif()
add_test(NAME VFXBenchmarkTests COMMAND $<TARGET_FILE:KiteVFXBenchmarkTests> cpu)
set_tests_properties(VFXBenchmarkTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "vfx;benchmark;cpu" TIMEOUT 180)

# Pure-CPU Animation foundation tests: links ONLY Kite::Animation (and transitively Core + Asset).
add_executable(KiteAnimationCoreTests EXCLUDE_FROM_ALL src/AnimationCoreTestMain.cpp)
target_include_directories(KiteAnimationCoreTests PRIVATE src)
target_compile_definitions(KiteAnimationCoreTests PRIVATE KITE_ANIMATION_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(KiteAnimationCoreTests PRIVATE Kite::Animation)
if(MSVC)
    target_compile_options(KiteAnimationCoreTests PRIVATE /bigobj /FS)
endif()
add_test(NAME AnimationCoreTests COMMAND $<TARGET_FILE:KiteAnimationCoreTests>)
set_tests_properties(AnimationCoreTests PROPERTIES LABELS "animation;cpu")

# Animation foundations run without application/window/graphics initialization.
add_executable(KiteAnimationUnitTests EXCLUDE_FROM_ALL src/AnimationUnitTestMain.cpp src/Test_AnimationCorrections.cpp src/Test_AnimationAssetCorrections.cpp src/Test_AnimationImporterCorrections.cpp src/Test_AnimationControllerCorrections.cpp src/Test_AnimationSceneCorrections.cpp src/Test_AnimationPackageCorrections.cpp src/Test_AnimationBakeValidation.cpp src/Test_AnimationDocumentUnit.cpp src/Test_AnimationBatch2.cpp src/Test_AnimationBatch3.cpp src/Test_AnimationBatch4.cpp src/Test_AnimationBatch5.cpp)
target_include_directories(KiteAnimationUnitTests PRIVATE src "${CMAKE_SOURCE_DIR}/ThirdParty/ufbx")
target_compile_definitions(KiteAnimationUnitTests PRIVATE KITE_ANIMATION_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(KiteAnimationUnitTests PRIVATE Kite::Animation Kite::SceneRendering Kite::Scene Kite::Physics Kite::Cooker)
if(MSVC)
    target_compile_options(KiteAnimationUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME AnimationUnitTests COMMAND $<TARGET_FILE:KiteAnimationUnitTests>)
add_test(NAME AnimationHarnessFailure COMMAND $<TARGET_FILE:KiteAnimationUnitTests> --self-test-failure)
set_tests_properties(AnimationUnitTests AnimationHarnessFailure PROPERTIES LABELS "animation;cpu")
set_tests_properties(AnimationHarnessFailure PROPERTIES WILL_FAIL TRUE)

add_executable(KiteProjectUnitTests EXCLUDE_FROM_ALL src/Test_ProjectStartup.cpp)
target_include_directories(KiteProjectUnitTests PRIVATE src "${CMAKE_SOURCE_DIR}/Editor/src")
target_link_libraries(KiteProjectUnitTests PRIVATE Kite::Project Kite::Scene Kite::UI)
add_test(NAME ProjectStartupTests COMMAND $<TARGET_FILE:KiteProjectUnitTests>)

add_executable(KitePluginFoundationTests EXCLUDE_FROM_ALL src/Test_PluginFoundation.cpp)
target_link_libraries(KitePluginFoundationTests PRIVATE Kite::Plugin Kite::Project)
add_test(NAME PluginFoundationTests COMMAND $<TARGET_FILE:KitePluginFoundationTests>)
set_tests_properties(PluginFoundationTests PROPERTIES LABELS "plugin;cpu")

add_executable(KitePluginSelectionTests EXCLUDE_FROM_ALL src/Test_PluginSelectionModel.cpp)
target_link_libraries(KitePluginSelectionTests PRIVATE Kite::Plugin)
add_test(NAME PluginSelectionTests COMMAND $<TARGET_FILE:KitePluginSelectionTests>)
set_tests_properties(PluginSelectionTests PROPERTIES LABELS "plugin;cpu")

add_executable(KitePluginsPanelWorkflowTests EXCLUDE_FROM_ALL src/Test_PluginsPanelWorkflow.cpp "${CMAKE_SOURCE_DIR}/Editor/src/PluginsPanel.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/ProjectPluginCreator.cpp")
target_include_directories(KitePluginsPanelWorkflowTests PRIVATE src "${CMAKE_SOURCE_DIR}/Editor/src")
target_link_libraries(KitePluginsPanelWorkflowTests PRIVATE Kite::Plugin Kite::Project Kite::Core Kite::UI)
add_test(NAME PluginsPanelWorkflowTests COMMAND $<TARGET_FILE:KitePluginsPanelWorkflowTests>)
set_tests_properties(PluginsPanelWorkflowTests PROPERTIES LABELS "plugin;cpu")
add_executable(KitePluginDocumentGuardTests EXCLUDE_FROM_ALL src/Test_PluginDocumentGuard.cpp "${CMAKE_SOURCE_DIR}/Editor/src/DocumentGuard.cpp")
target_include_directories(KitePluginDocumentGuardTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src")
add_test(NAME PluginDocumentGuardTests COMMAND $<TARGET_FILE:KitePluginDocumentGuardTests>)
add_executable(KitePluginRestartTests EXCLUDE_FROM_ALL src/Test_PluginRestart.cpp "${CMAKE_SOURCE_DIR}/Editor/src/PluginRestart.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginRestartSnapshot.cpp")
target_include_directories(KitePluginRestartTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src")
target_link_libraries(KitePluginRestartTests PRIVATE Kite::Plugin)
add_test(NAME PluginRestartTests COMMAND $<TARGET_FILE:KitePluginRestartTests>)
set_tests_properties(PluginRestartTests PROPERTIES LABELS "plugin;editor;native" TIMEOUT 30)
set_tests_properties(PluginDocumentGuardTests PROPERTIES LABELS "plugin;editor;cpu")

# Explicit baseline toolchain; failure probes must validate their exact cause.
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# Dedicated CPU-Only Asset Identity and Safe Persistence Test Target (AF-01)
add_executable(KiteAssetUnitTests EXCLUDE_FROM_ALL src/Test_AssetIdentityAndPersistence.cpp)
target_include_directories(KiteAssetUnitTests PRIVATE src)
target_link_libraries(KiteAssetUnitTests PRIVATE Kite::Asset Kite::Project Kite::Scene)
if (MSVC)
    target_compile_options(KiteAssetUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME AssetIdentityAndPersistenceTests COMMAND $<TARGET_FILE:KiteAssetUnitTests>)
set_tests_properties(AssetIdentityAndPersistenceTests PROPERTIES LABELS "asset;cpu" TIMEOUT 45)
add_test(NAME AssetHarnessFailure COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/verify_failure_probe.py" $<TARGET_FILE:KiteAssetUnitTests> --case asset-probe)
set_tests_properties(AssetHarnessFailure PROPERTIES LABELS "asset;cpu" TIMEOUT 15)

# Dedicated Headless Asset Registry and Format Unit Tests (AF-04)
add_executable(KiteAssetFormatUnitTests EXCLUDE_FROM_ALL src/Test_AssetUnit.cpp)
target_include_directories(KiteAssetFormatUnitTests PRIVATE src)
target_link_libraries(KiteAssetFormatUnitTests PRIVATE Kite::Core Kite::Asset Kite::Renderer Kite::Physics)
if (MSVC)
    target_compile_options(KiteAssetFormatUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME AssetFormatUnitTests COMMAND $<TARGET_FILE:KiteAssetFormatUnitTests>)
set_tests_properties(AssetFormatUnitTests PROPERTIES LABELS "asset;cpu" TIMEOUT 30)

# Dedicated Canonical Prefab Format & Serialization Unit Tests (M21-A0.2)
add_executable(KitePrefabUnitTests EXCLUDE_FROM_ALL src/Test_PrefabUnit.cpp)
target_include_directories(KitePrefabUnitTests PRIVATE src)
target_link_libraries(KitePrefabUnitTests PRIVATE Kite::Core Kite::Asset Kite::SceneData Kite::Scene Kite::Physics)
if (MSVC)
    target_compile_options(KitePrefabUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME PrefabUnitTests COMMAND $<TARGET_FILE:KitePrefabUnitTests>)
set_tests_properties(PrefabUnitTests PROPERTIES LABELS "scene;asset;cpu" TIMEOUT 30)

# Dedicated Nested Prefabs, Variants, 3-ID & Scene Delta Unit Tests (M21-A0.3)
add_executable(KitePrefabVariantUnitTests EXCLUDE_FROM_ALL src/Test_PrefabVariantUnit.cpp)
target_include_directories(KitePrefabVariantUnitTests PRIVATE src)
target_link_libraries(KitePrefabVariantUnitTests PRIVATE Kite::Core Kite::Asset Kite::SceneData Kite::Scene Kite::Physics)
if (MSVC)
    target_compile_options(KitePrefabVariantUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME PrefabVariantUnitTests COMMAND $<TARGET_FILE:KitePrefabVariantUnitTests>)
set_tests_properties(PrefabVariantUnitTests PROPERTIES LABELS "scene;asset;cpu" TIMEOUT 30)

# Dedicated CPU-Only Render Contracts & Always-Active Harness (P41-00)
add_executable(KiteRHIFoundationTests EXCLUDE_FROM_ALL rendering/RHIFoundationMain.cpp)
target_include_directories(KiteRHIFoundationTests PRIVATE rendering)
target_link_libraries(KiteRHIFoundationTests PRIVATE Kite::RHI Kite::Renderer Kite::UI glad glfw)
add_test(NAME RHIFoundationPolicy COMMAND $<TARGET_FILE:KiteRHIFoundationTests> policy)
set_tests_properties(RHIFoundationPolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)

add_executable(KiteRHIResourceTests EXCLUDE_FROM_ALL rendering/RHIResourceMain.cpp)
target_include_directories(KiteRHIResourceTests PRIVATE rendering)
target_link_libraries(KiteRHIResourceTests PRIVATE Kite::RHI)
add_test(NAME RHIResourcePolicy COMMAND $<TARGET_FILE:KiteRHIResourceTests> policy)
set_tests_properties(RHIResourcePolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)

add_executable(KiteRenderGraphTests EXCLUDE_FROM_ALL rendering/RenderGraphMain.cpp)
target_include_directories(KiteRenderGraphTests PRIVATE rendering)
target_link_libraries(KiteRenderGraphTests PRIVATE Kite::Renderer)
foreach(backend dx12 vulkan)
    add_test(NAME RenderGraphGPU_${backend} COMMAND $<TARGET_FILE:KiteRenderGraphTests> ${backend})
    set_tests_properties(RenderGraphGPU_${backend} PROPERTIES LABELS "render;gpu" RUN_SERIAL TRUE TIMEOUT 60)
endforeach()

add_executable(KiteBCnRuntimeUploadTests EXCLUDE_FROM_ALL rendering/BCnRuntimeUploadMain.cpp)
target_include_directories(KiteBCnRuntimeUploadTests PRIVATE rendering)
target_link_libraries(KiteBCnRuntimeUploadTests PRIVATE Kite::Renderer Kite::Asset Kite::RHI KiteBCnDecode glad glfw)
target_compile_definitions(KiteBCnRuntimeUploadTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteBCnRuntimeUploadTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteBCnRuntimeUploadTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteBCnRuntimeUploadTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteBCnRuntimeUploadTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteBCnRuntimeUploadTests)
add_test(NAME BCnRuntimeUploadCPU COMMAND $<TARGET_FILE:KiteBCnRuntimeUploadTests> cpu)
set_tests_properties(BCnRuntimeUploadCPU PROPERTIES LABELS "render;bcn;cpu" TIMEOUT 30)
foreach(backend dx12 vulkan opengl)
    add_test(NAME BCnRuntimeUpload_${backend} COMMAND $<TARGET_FILE:KiteBCnRuntimeUploadTests> ${backend})
    set_tests_properties(BCnRuntimeUpload_${backend} PROPERTIES LABELS "render;bcn;gpu;${backend}" RUN_SERIAL TRUE TIMEOUT 60)
endforeach()

# Dedicated M21-B2.2 TextureCooker, .kitetex & CookManifest Unit + GPU Tests
add_executable(KiteTextureCookerUnitTests EXCLUDE_FROM_ALL src/Test_TextureCookerUnit.cpp)
target_include_directories(KiteTextureCookerUnitTests PRIVATE src)
target_link_libraries(KiteTextureCookerUnitTests PRIVATE Kite::Cooker Kite::Asset Kite::Core KiteBCnDecode)
if(MSVC)
    target_compile_options(KiteTextureCookerUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteTextureCookerUnitTests)
add_test(NAME TextureCookerUnitTests COMMAND $<TARGET_FILE:KiteTextureCookerUnitTests>)
set_tests_properties(TextureCookerUnitTests PROPERTIES LABELS "cooker;bcn;cpu" TIMEOUT 60)

add_executable(KiteTextureGPUTests EXCLUDE_FROM_ALL rendering/TextureCookerGPUMain.cpp)
target_include_directories(KiteTextureGPUTests PRIVATE rendering)
target_link_libraries(KiteTextureGPUTests PRIVATE Kite::Cooker Kite::SceneRendering Kite::Scene Kite::Renderer Kite::Asset Kite::RHI KiteBCnDecode glad glfw)
if(WIN32)
    add_custom_command(TARGET KiteTextureGPUTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteTextureGPUTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteTextureGPUTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteTextureGPUTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteTextureGPUTests)
foreach(backend dx12 vulkan opengl)
    add_test(NAME KiteTextureGPU_${backend} COMMAND $<TARGET_FILE:KiteTextureGPUTests> ${backend})
    set_tests_properties(KiteTextureGPU_${backend} PROPERTIES LABELS "render;bcn;cooker;gpu;${backend}" RUN_SERIAL TRUE TIMEOUT 60)
endforeach()

# Dedicated M21-B3.1 Runtime .kiteshader Hook & Zero-DXC Caller Tests
add_executable(KiteShaderPrewarmHookTests EXCLUDE_FROM_ALL rendering/ShaderPrewarmHookMain.cpp)
target_include_directories(KiteShaderPrewarmHookTests PRIVATE rendering "${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src")
target_link_libraries(KiteShaderPrewarmHookTests PRIVATE Kite::SceneRendering Kite::Scene Kite::Renderer Kite::Asset Kite::RHI glad glfw)
target_compile_definitions(KiteShaderPrewarmHookTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteShaderPrewarmHookTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteShaderPrewarmHookTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteShaderPrewarmHookTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteShaderPrewarmHookTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteShaderPrewarmHookTests)
add_test(NAME ShaderPrewarmHookCPU COMMAND $<TARGET_FILE:KiteShaderPrewarmHookTests> cpu)
set_tests_properties(ShaderPrewarmHookCPU PROPERTIES LABELS "render;shader;cpu" TIMEOUT 30)
foreach(backend dx12 vulkan)
    add_test(NAME ShaderPrewarmHook_${backend} COMMAND $<TARGET_FILE:KiteShaderPrewarmHookTests> ${backend})
    set_tests_properties(ShaderPrewarmHook_${backend} PROPERTIES LABELS "render;shader;gpu;${backend}" RUN_SERIAL TRUE TIMEOUT 90)
endforeach()

# Dedicated M21-B3.2 Offline ShaderPrewarmer, Shipping Gate & DXC-Free Launch Tests
add_executable(KiteShaderPrewarmTests EXCLUDE_FROM_ALL rendering/ShaderPrewarmMain.cpp)
target_include_directories(KiteShaderPrewarmTests PRIVATE rendering)
target_link_libraries(KiteShaderPrewarmTests PRIVATE Kite::Cooker Kite::Scene Kite::Renderer Kite::Asset Kite::RHI)
add_dependencies(KiteShaderPrewarmTests KiteRuntime KiteCooker)
target_compile_definitions(KiteShaderPrewarmTests PRIVATE
    KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders"
    KITE_RUNTIME_DIR="$<TARGET_FILE_DIR:KiteRuntime>"
    KITE_COOKER_EXE="$<TARGET_FILE:KiteCooker>")
if(WIN32)
    add_custom_command(TARGET KiteShaderPrewarmTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteShaderPrewarmTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteShaderPrewarmTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteShaderPrewarmTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteShaderPrewarmTests)
add_test(NAME ShaderPrewarmCPU COMMAND $<TARGET_FILE:KiteShaderPrewarmTests> cpu)
set_tests_properties(ShaderPrewarmCPU PROPERTIES LABELS "cooker;shader;cpu" TIMEOUT 600)
foreach(backend dx12 vulkan opengl)
    add_test(NAME ShaderPrewarm_${backend} COMMAND $<TARGET_FILE:KiteShaderPrewarmTests> ${backend})
    set_tests_properties(ShaderPrewarm_${backend} PROPERTIES LABELS "cooker;render;shader;gpu;${backend}" RUN_SERIAL TRUE TIMEOUT 240)
endforeach()

# Dedicated M21-B3.3 External User-Local Driver PSO Cache Tests
add_executable(KitePipelineCacheTests EXCLUDE_FROM_ALL rendering/PipelineCacheMain.cpp)
target_include_directories(KitePipelineCacheTests PRIVATE rendering)
target_link_libraries(KitePipelineCacheTests PRIVATE Kite::Core Kite::RHI)
target_compile_definitions(KitePipelineCacheTests PRIVATE KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
if(WIN32)
    add_custom_command(TARGET KitePipelineCacheTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KitePipelineCacheTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KitePipelineCacheTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KitePipelineCacheTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KitePipelineCacheTests)
add_test(NAME PipelineCacheCPU COMMAND $<TARGET_FILE:KitePipelineCacheTests> cpu)
set_tests_properties(PipelineCacheCPU PROPERTIES LABELS "rhi;pipeline;cpu" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME PipelineCache_${backend} COMMAND $<TARGET_FILE:KitePipelineCacheTests> ${backend})
    set_tests_properties(PipelineCache_${backend} PROPERTIES LABELS "rhi;pipeline;gpu;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

# Dedicated M21-C2.1 Integrated Gameplay Fixture, Loose-vs-Pak Parity & M23 Handoff Tests
add_executable(KitePackagedProductTests EXCLUDE_FROM_ALL rendering/PackagedProductMain.cpp)
target_include_directories(KitePackagedProductTests PRIVATE rendering)
target_link_libraries(KitePackagedProductTests PRIVATE
    Kite::Cooker Kite::Scene Kite::Renderer Kite::Asset Kite::RHI Kite::Animation Kite::VFX Kite::Project)
add_dependencies(KitePackagedProductTests KiteRuntime KiteCooker)
target_compile_definitions(KitePackagedProductTests PRIVATE
    KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders"
    KITE_RUNTIME_DIR="$<TARGET_FILE_DIR:KiteRuntime>"
    KITE_TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    KITE_COOKER_EXE="$<TARGET_FILE:KiteCooker>")
if(WIN32)
    add_custom_command(TARGET KitePackagedProductTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KitePackagedProductTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KitePackagedProductTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KitePackagedProductTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KitePackagedProductTests)
add_test(NAME PackagedProductCPU COMMAND $<TARGET_FILE:KitePackagedProductTests> cook)
set_tests_properties(PackagedProductCPU PROPERTIES LABELS "cooker;packaged;cpu" TIMEOUT 480)
foreach(backend dx12 vulkan opengl)
    add_test(NAME PackagedProduct_${backend} COMMAND $<TARGET_FILE:KitePackagedProductTests> ${backend})
    set_tests_properties(PackagedProduct_${backend} PROPERTIES LABELS "cooker;packaged;render;gpu;${backend}" RUN_SERIAL TRUE TIMEOUT 600)
endforeach()
add_test(NAME M24PackagedProductCPU COMMAND $<TARGET_FILE:KitePackagedProductTests> m24-cook)
set_tests_properties(M24PackagedProductCPU PROPERTIES LABELS "cooker;packaged;cpu;m24" TIMEOUT 600)
foreach(backend dx12 vulkan opengl)
    add_test(NAME M24PackagedProduct_${backend} COMMAND $<TARGET_FILE:KitePackagedProductTests> m24-${backend})
    set_tests_properties(M24PackagedProduct_${backend} PROPERTIES LABELS "cooker;packaged;render;gpu;m24;${backend}" RUN_SERIAL TRUE TIMEOUT 600)
endforeach()

add_executable(KiteRHIResourceViewTests EXCLUDE_FROM_ALL rendering/RHIResourceViewMain.cpp)
target_include_directories(KiteRHIResourceViewTests PRIVATE rendering)
target_link_libraries(KiteRHIResourceViewTests PRIVATE Kite::UI Kite::Scene)

add_executable(KiteRenderServiceTests EXCLUDE_FROM_ALL rendering/RenderServiceMain.cpp)
add_executable(KiteRenderAcceptanceTests EXCLUDE_FROM_ALL rendering/RenderAcceptanceMain.cpp rendering/RenderAcceptanceMeasure.cpp)
target_include_directories(KiteRenderAcceptanceTests PRIVATE rendering)
target_link_libraries(KiteRenderAcceptanceTests PRIVATE Kite::SceneRendering Kite::Scene)
add_test(NAME RenderAcceptancePolicy COMMAND $<TARGET_FILE:KiteRenderAcceptanceTests>)
set_tests_properties(RenderAcceptancePolicy PROPERTIES LABELS "render;cpu;acceptance" TIMEOUT 30)
target_include_directories(KiteRenderServiceTests PRIVATE rendering)
target_link_libraries(KiteRenderServiceTests PRIVATE Kite::UI Kite::Scene glad glfw)
if(KITE_ENABLE_LOCAL_SHADOW_GPU_TESTS)
    add_test(NAME LocalShadowGLPolicy COMMAND $<TARGET_FILE:KiteRenderServiceTests> gl)
    set_tests_properties(LocalShadowGLPolicy PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        LABELS "lighting;gpu;opengl" RUN_SERIAL TRUE TIMEOUT 120)
endif()

add_executable(KiteRuntimeRenderTests EXCLUDE_FROM_ALL rendering/RuntimeProductMain.cpp)
target_include_directories(KiteRuntimeRenderTests PRIVATE rendering)
target_link_libraries(KiteRuntimeRenderTests PRIVATE Kite::RuntimePlayer glad glfw)
target_compile_definitions(KiteRuntimeRenderTests PRIVATE
    KITE_RUNTIME_TEST_RESOURCES="${CMAKE_SOURCE_DIR}/Engine/Resources"
    KITE_RUNTIME_TEST_SCRIPTS="$<TARGET_FILE:KiteRuntimeScripts>")
add_dependencies(KiteRuntimeRenderTests KiteRuntimeScripts)

add_executable(KitePreviewRenderTests EXCLUDE_FROM_ALL rendering/PreviewProductMain.cpp)
target_include_directories(KitePreviewRenderTests PRIVATE rendering)
target_link_libraries(KitePreviewRenderTests PRIVATE Kite::UI Kite::Scene glad glfw)

add_executable(KiteRHIErrorTests EXCLUDE_FROM_ALL rendering/RHIErrorMain.cpp)
target_include_directories(KiteRHIErrorTests PRIVATE rendering)
target_link_libraries(KiteRHIErrorTests PRIVATE Kite::RHI)
add_test(NAME RHIErrorPolicy COMMAND $<TARGET_FILE:KiteRHIErrorTests> policy)
set_tests_properties(RHIErrorPolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)

add_executable(KiteRHIIdentityTests EXCLUDE_FROM_ALL rendering/RHIIdentityMain.cpp)
target_include_directories(KiteRHIIdentityTests PRIVATE rendering)
target_link_libraries(KiteRHIIdentityTests PRIVATE Kite::RHI)
add_test(NAME RHIIdentityPolicy COMMAND $<TARGET_FILE:KiteRHIIdentityTests> policy)
set_tests_properties(RHIIdentityPolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)

add_executable(KiteRHIRetirementTests EXCLUDE_FROM_ALL rendering/RHIRetirementMain.cpp)
target_include_directories(KiteRHIRetirementTests PRIVATE rendering)
target_link_libraries(KiteRHIRetirementTests PRIVATE Kite::RHI)
add_test(NAME RHIRetirementPolicy COMMAND $<TARGET_FILE:KiteRHIRetirementTests> policy)
set_tests_properties(RHIRetirementPolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)

add_executable(KiteRHIStateTests EXCLUDE_FROM_ALL rendering/RHIStateMain.cpp)
target_include_directories(KiteRHIStateTests PRIVATE rendering)
target_link_libraries(KiteRHIStateTests PRIVATE Kite::RHI)
add_test(NAME RHIStatePolicy COMMAND $<TARGET_FILE:KiteRHIStateTests> policy)
set_tests_properties(RHIStatePolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)

add_executable(KiteRHIFrameTests EXCLUDE_FROM_ALL rendering/RHIFrameMain.cpp)
add_executable(KiteRenderLifetimeStressTests EXCLUDE_FROM_ALL rendering/RenderLifetimeStressMain.cpp rendering/RenderWorkerStress.cpp rendering/RenderPluginStress.cpp rendering/RenderTransientStress.cpp)
target_include_directories(KiteRenderLifetimeStressTests PRIVATE rendering)
target_link_libraries(KiteRenderLifetimeStressTests PRIVATE Kite::SceneRendering Kite::Scene Kite::PluginRuntime)
add_executable(KiteM15U10BaselineScorecard EXCLUDE_FROM_ALL rendering/M15U10BaselineScorecardMain.cpp)
target_include_directories(KiteM15U10BaselineScorecard PRIVATE rendering)
target_link_libraries(KiteM15U10BaselineScorecard PRIVATE Kite::UI Kite::Scene glad glfw)
add_test(NAME RenderLifetimeStressCPU COMMAND $<TARGET_FILE:KiteRenderLifetimeStressTests>)
set_tests_properties(RenderLifetimeStressCPU PROPERTIES LABELS "render;cpu;stress" TIMEOUT 60)
add_executable(KiteTransientGraphTests EXCLUDE_FROM_ALL rendering/TransientGraphMain.cpp)
target_include_directories(KiteTransientGraphTests PRIVATE rendering)
target_link_libraries(KiteTransientGraphTests PRIVATE Kite::Renderer Kite::RHI)
add_test(NAME TransientGraphPolicy COMMAND $<TARGET_FILE:KiteTransientGraphTests> policy)
set_tests_properties(TransientGraphPolicy PROPERTIES LABELS "render;cpu" TIMEOUT 30)
target_include_directories(KiteRHIFrameTests PRIVATE rendering)
target_link_libraries(KiteRHIFrameTests PRIVATE Kite::RHI)

add_executable(KiteRHIPresentationTests EXCLUDE_FROM_ALL rendering/RHIPresentationMain.cpp)
target_include_directories(KiteRHIPresentationTests PRIVATE rendering)
target_link_libraries(KiteRHIPresentationTests PRIVATE Kite::RHI)

add_executable(KiteImageSourceTests EXCLUDE_FROM_ALL rendering/ImageSourceMain.cpp)
target_include_directories(KiteImageSourceTests PRIVATE rendering)
target_link_libraries(KiteImageSourceTests PRIVATE Kite::SceneRendering Kite::Scene glad glfw)
add_test(NAME ImageSourcePolicy COMMAND $<TARGET_FILE:KiteImageSourceTests> policy)
set_tests_properties(ImageSourcePolicy PROPERTIES LABELS "render;cpu" TIMEOUT 45)

add_executable(KitePrimitiveTests EXCLUDE_FROM_ALL rendering/PrimitiveMain.cpp)
target_include_directories(KitePrimitiveTests PRIVATE rendering)
target_link_libraries(KitePrimitiveTests PRIVATE Kite::UI Kite::Scene glad glfw)
add_test(NAME PrimitiveIdentityTests COMMAND $<TARGET_FILE:KitePrimitiveTests> policy)
set_tests_properties(PrimitiveIdentityTests PROPERTIES LABELS "render;cpu" TIMEOUT 45)

add_library(KiteRenderContractOracles STATIC EXCLUDE_FROM_ALL
    rendering/RenderContractOracles.cpp
)
target_include_directories(KiteRenderContractOracles PUBLIC rendering)
target_link_libraries(KiteRenderContractOracles PUBLIC Kite::Renderer)
if (MSVC)
    target_compile_options(KiteRenderContractOracles PRIVATE /bigobj /FS)
endif()

add_executable(KiteRenderUnitTests EXCLUDE_FROM_ALL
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
target_include_directories(KiteRenderUnitTests PRIVATE rendering src)
# M15-U1-01.1 & M15-U1-01.4: inspect canonical shader sources for lighting & exposure contracts.
target_compile_definitions(KiteRenderUnitTests PRIVATE
    KITE_FORWARD_PBR_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ForwardPBR.hlsl"
    KITE_SKINNING_COMMON_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SkinningCommon.hlsli"
    KITE_SURFACE_LIGHTING_COMMON_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SurfaceLightingCommon.hlsli"
    KITE_SURFACE_NORMAL_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SurfaceNormal.hlsl"
    KITE_MATERIAL_SURFACE_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/MaterialSurface.hlsl"
    KITE_TONEMAPPING_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ToneMapping.hlsl"
      KITE_LOCAL_SHADOW_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/LocalShadows.hlsli"
      KITE_GTAO_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/GTAO.hlsl"
      KITE_OCCLUSION_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/Occlusion.hlsli"
      KITE_HIZ_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/HiZ.hlsl"
      KITE_CUBEMAP_CAPTURE_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/CubemapCapture.hlsl"
      KITE_CUBEMAP_PREFILTER_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/CubemapPrefilter.hlsl"
      KITE_SSR_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SSR.hlsl"
      KITE_PLANAR_REFLECTION_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/PlanarReflection.hlsl"
      KITE_PLANAR_PASS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/Passes/PlanarReflectionPass.cpp"
      KITE_REFLECTION_PROBE_COMMON_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/ReflectionProbeCommon.hlsli"
      KITE_PBR_COMMON_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/PBRCommon.hlsli"
      KITE_SSS_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/SSS.hlsl"
      KITE_SUBSURFACE_PASS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/Passes/SubsurfaceScatteringPass.cpp"
      KITE_SCENE_PASSES_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/RHISceneRendererPasses.cpp"
      KITE_GTAO_PASS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/Passes/GTAOPass.cpp"
      KITE_RHI_VIEW_TARGETS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/RHI/src/RHIViewTargets.cpp"
      KITE_RHI_VIEWPORT_DESCRIPTOR_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/UI/src/RHIViewportDescriptor.cpp"
      KITE_SCENE_RENDERER_HEADER_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/include/Kite/RHISceneRenderer.hpp"
      KITE_SCENE_RENDERER_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/RHISceneRenderer.cpp"
      KITE_VOLUMETRIC_FOG_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/VolumetricFog.hlsl"
      KITE_FROXEL_FOG_PASS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/Passes/FroxelFogPass.cpp"
      KITE_RENDER_CAPABILITIES_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/Renderer/src/RenderCapabilities.cpp"
      KITE_RENDER_SERVICE_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/RenderService.cpp"
      KITE_RENDER_CONTRACTS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/Renderer/src/RenderContracts.cpp"
      KITE_CUSTOM_SHADER_PICKER_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/UI/src/CustomShaderPicker.cpp"
      KITE_DDGI_POLICY_DOC_PATH="${CMAKE_SOURCE_DIR}/docs/milestones/MILESTONE_15_LIGHTING_MATERIALS/DDGI_ACQUISITION_POLICY.md"
      KITE_ENTITY_INSPECTOR_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/UI/src/EntityInspector.cpp"
      KITE_EDITOR_LAYER_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Editor/src/EditorLayer.cpp"
      KITE_EDITOR_LAYER_HEADER_PATH="${CMAKE_SOURCE_DIR}/Editor/src/EditorLayer.hpp"
      KITE_DDGI_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/DDGI.hlsl"
      KITE_DDGI_COMMON_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/DDGICommon.hlsli"
      KITE_DDGI_PASS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/Passes/DDGIPass.cpp"
      KITE_AUTO_EXPOSURE_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/AutoExposure.hlsl"
      KITE_BLOOM_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/Bloom.hlsl"
      KITE_VELOCITY_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/Velocity.hlsl"
      KITE_TAA_SHADER_PATH="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders/TAA.hlsl"
      KITE_POST_PROCESS_PASS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src/Passes/PostProcessPass.cpp"
      KITE_RUNTIME_LAYER_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Runtime/src/RuntimeLayer.cpp"
      KITE_MATERIAL_INSPECTOR_CONTROLS_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/UI/src/MaterialInspectorControls.cpp"
      KITE_ASSET_PREVIEW_PANEL_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/UI/src/AssetPreviewPanel.cpp"
      KITE_SCENE_HIERARCHY_PANEL_SOURCE_PATH="${CMAKE_SOURCE_DIR}/Engine/UI/src/SceneHierarchyPanel.cpp"
      KITE_REFRACTION_POLICY_DOC_PATH="${CMAKE_SOURCE_DIR}/docs/milestones/MILESTONE_15_LIGHTING_MATERIALS/REFRACTION_ABSORPTION_POLICY.md")
target_link_libraries(KiteRenderUnitTests PRIVATE
    Kite::Core
    Kite::Platform
    Kite::RHI
    Kite::Renderer
    KiteRenderContractOracles
    Kite::Asset
    Kite::Scene
    Kite::SceneRendering
)
if (MSVC)
    target_compile_options(KiteRenderUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME RenderUnitTests COMMAND $<TARGET_FILE:KiteRenderUnitTests>)
add_test(NAME M15BRDFReference COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-brdf-reference)
set_tests_properties(M15BRDFReference PROPERTIES LABELS "render;cpu;m15" TIMEOUT 30)
add_test(NAME M15PrimaryLightingReference COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-primary-lighting-reference)
set_tests_properties(M15PrimaryLightingReference PROPERTIES LABELS "render;lighting;cpu;m15" TIMEOUT 30)
add_test(NAME M15RoughnessSweepReference COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-roughness-sweep-reference)
set_tests_properties(M15RoughnessSweepReference PROPERTIES LABELS "render;lighting;cpu;m15" TIMEOUT 30)
add_test(NAME M15DirectLightEdgeReference COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-direct-light-edge-reference)
set_tests_properties(M15DirectLightEdgeReference PROPERTIES LABELS "render;lighting;cpu;m15" TIMEOUT 30)
add_test(NAME M15DirectLightFallbackReference COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-direct-light-fallback-reference)
set_tests_properties(M15DirectLightFallbackReference PROPERTIES LABELS "render;lighting;cpu;m15" TIMEOUT 30)
add_test(NAME M15EnvironmentContractReference COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-environment-contract-reference)
set_tests_properties(M15EnvironmentContractReference PROPERTIES LABELS "render;environment;lighting;cpu;m15" TIMEOUT 90)
add_test(NAME M15SurfaceMaterialContract COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-surface-material-contract)
set_tests_properties(M15SurfaceMaterialContract PROPERTIES LABELS "render;material;surface;cpu;m15" TIMEOUT 30)
add_test(NAME M15OcclusionContract COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-occlusion-contract)
set_tests_properties(M15OcclusionContract PROPERTIES LABELS "render;occlusion;gtao;cpu;m15" TIMEOUT 30)
add_test(NAME M15HiZContract COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-hiz-contract)
set_tests_properties(M15HiZContract PROPERTIES LABELS "render;hiz;cpu;m15" TIMEOUT 30)
add_test(NAME M15ReflectionCaptureContract COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-reflection-capture-contract)
set_tests_properties(M15ReflectionCaptureContract PROPERTIES LABELS "render;reflection;capture;cpu;m15" TIMEOUT 30)
add_test(NAME M15FroxelFogContract COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-froxel-fog-contract)
set_tests_properties(M15FroxelFogContract PROPERTIES LABELS "render;fog;froxel;cpu;m15" TIMEOUT 30)
add_test(NAME M15DDGIContract COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-ddgi-contract)
set_tests_properties(M15DDGIContract PROPERTIES LABELS "render;gi;ddgi;cpu;m15" TIMEOUT 30)
add_test(NAME M15U8PostTemporalContract COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-u8-contract)
set_tests_properties(M15U8PostTemporalContract PROPERTIES LABELS "render;post;taa;cpu;m15" TIMEOUT 30)
add_test(NAME M15U9AdvancedMaterialContract COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m15-u9-contract)
set_tests_properties(M15U9AdvancedMaterialContract PROPERTIES LABELS "render;material;sheen;cpu;m15" TIMEOUT 240)
add_test(NAME M23A1CapabilityAndGraphContract COMMAND $<TARGET_FILE:KiteRenderUnitTests> --m23-a1-contract)
set_tests_properties(M23A1CapabilityAndGraphContract PROPERTIES LABELS "render;cpu;m23" TIMEOUT 60)
add_test(NAME RenderHarnessFailure COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/verify_failure_probe.py" $<TARGET_FILE:KiteRenderUnitTests> --case render-probe)
set_tests_properties(RenderUnitTests RenderHarnessFailure PROPERTIES LABELS "render;cpu")
set_tests_properties(RenderUnitTests PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" TIMEOUT 300)
set_tests_properties(RenderHarnessFailure PROPERTIES TIMEOUT 30)

option(KITE_ENABLE_RENDER_GPU_TESTS "Register shared physical D3D12/Vulkan render readback tests" OFF)
if(KITE_ENABLE_RENDER_GPU_TESTS)
    foreach(backend D3D12 Vulkan)
        add_test(NAME RenderGPU_${backend} COMMAND $<TARGET_FILE:KiteVFXGPUTests>)
        set_tests_properties(RenderGPU_${backend} PROPERTIES
            ENVIRONMENT "KITE_VFX_TEST_BACKEND=${backend}" LABELS "render;gpu;shared-vfx" RUN_SERIAL TRUE TIMEOUT 120)
    endforeach()
endif()
if(KITE_ENABLE_VFX_GPU_TESTS OR KITE_ENABLE_RENDER_GPU_TESTS)
    add_test(NAME AssetInspectorGPU_D3D12 COMMAND $<TARGET_FILE:KiteAssetInspectorGPUTests>)
    set_tests_properties(AssetInspectorGPU_D3D12 PROPERTIES LABELS "ui;render;gpu" RUN_SERIAL TRUE TIMEOUT 120)
endif()
option(KITE_ENABLE_RENDER_WINDOW_TESTS "Register opt-in real Editor startup/present smoke" OFF)
if(KITE_ENABLE_RENDER_WINDOW_TESTS)
    foreach(backend dx12 vulkan gl)
        add_test(NAME RenderWindow_${backend} COMMAND $<TARGET_FILE:KiteEditor> --verify-empty-startup --rhi=${backend})
        set_tests_properties(RenderWindow_${backend} PROPERTIES
            WORKING_DIRECTORY "$<TARGET_FILE_DIR:KiteEditor>" LABELS "render;gpu;window;product" RUN_SERIAL TRUE TIMEOUT 90)
    endforeach()
endif()

# Dedicated CPU-Only Plugin Baseline & Retirement Harness (PLG-00)
add_executable(KitePluginUnitTests EXCLUDE_FROM_ALL
    plugin/PluginUnitTestMain.cpp
    plugin/Test_PluginBaselineUnit.cpp
)
target_include_directories(KitePluginUnitTests PRIVATE plugin src)
target_link_libraries(KitePluginUnitTests PRIVATE
    Kite::Core
    Kite::Physics
    Kite::Scene
    Kite::UI
    Kite::Spline
    Kite::Terrain
)
if (MSVC)
    target_compile_options(KitePluginUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME PluginUnitTests COMMAND $<TARGET_FILE:KitePluginUnitTests>)
add_test(NAME PluginHarnessFailure COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/verify_failure_probe.py" $<TARGET_FILE:KitePluginUnitTests> --case plugin-probe)
set_tests_properties(PluginUnitTests PluginHarnessFailure PROPERTIES LABELS "plugin;cpu")
set_tests_properties(PluginUnitTests PluginHarnessFailure PROPERTIES TIMEOUT 30)
# PLG-06 native loader/transaction fixture. These are real shared libraries;
# this slice intentionally does not claim PLG-04/05 host/build integration.
add_library(KitePluginRuntimeGood SHARED plugin/PluginRuntimeFixture.cpp)
add_library(KitePluginRuntimeFail SHARED plugin/PluginRuntimeFixture.cpp)
foreach(fixtureTarget KitePluginRuntimeGood KitePluginRuntimeFail)
    target_link_libraries(${fixtureTarget} PRIVATE Kite::PluginSDK)
    target_compile_definitions(${fixtureTarget} PRIVATE KITE_PLUGIN_BUILD_CONFIGURATION="$<CONFIG>")
endforeach()
target_compile_definitions(KitePluginRuntimeFail PRIVATE KITE_FIXTURE_FAIL)
add_dependencies(KiteRenderLifetimeStressTests KitePluginRuntimeGood)
if(WIN32)
    add_test(NAME RenderLifetimeStressPlugin COMMAND $<TARGET_FILE:KiteRenderLifetimeStressTests> plugin $<TARGET_FILE:KitePluginRuntimeGood> "$<CONFIG>")
    set_tests_properties(RenderLifetimeStressPlugin PROPERTIES LABELS "render;plugin;cpu;stress" TIMEOUT 90)
endif()
option(KITE_ENABLE_OPT11_LIFETIME_NATIVE_TESTS "Register physical GPU/window OPT-11 lifetime stress" OFF)
if(KITE_ENABLE_OPT11_LIFETIME_NATIVE_TESTS AND WIN32)
    foreach(backend dx12 vulkan)
        foreach(mode worker exception sync native submit lost plugin)
            add_test(NAME RenderLifetimeStress_${backend}_${mode} COMMAND $<TARGET_FILE:KiteRenderLifetimeStressTests>
                ${backend}_${mode} $<TARGET_FILE:KitePluginRuntimeGood> "$<CONFIG>")
            set_tests_properties(RenderLifetimeStress_${backend}_${mode} PROPERTIES
                WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "render;gpu;stress" RUN_SERIAL TRUE TIMEOUT 180)
        endforeach()
        add_test(NAME RenderLifetimeWindow_${backend} COMMAND $<TARGET_FILE:KiteRHIPresentationTests> ${backend} stress)
        set_tests_properties(RenderLifetimeWindow_${backend} PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "render;gpu;window;stress" RUN_SERIAL TRUE TIMEOUT 180)
    endforeach()
endif()
option(KITE_ENABLE_M15_U10_BASELINE_TESTS "Register physical GPU M15-U10 lifecycle and soak baseline tests" OFF)
if(KITE_ENABLE_M15_U10_BASELINE_TESTS AND WIN32)
    foreach(backend dx12 vulkan)
        add_test(NAME M15U10Lifecycle_${backend} COMMAND $<TARGET_FILE:KiteM15U10BaselineScorecard>
            --mode=lifecycle --backend=${backend} --validate)
        set_tests_properties(M15U10Lifecycle_${backend} PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "render;gpu;stress" RUN_SERIAL TRUE TIMEOUT 180)
        add_test(NAME M15U10Soak_${backend} COMMAND $<TARGET_FILE:KiteM15U10BaselineScorecard>
            --mode=soak --backend=${backend} --res=1080p --preset=High --warmup=120 --frames=1000 --validate)
        set_tests_properties(M15U10Soak_${backend} PROPERTIES
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "render;gpu;soak" RUN_SERIAL TRUE TIMEOUT 300)
    endforeach()
endif()
add_executable(KitePluginRuntimeTests plugin/PluginRuntimeMain.cpp)
target_link_libraries(KitePluginRuntimeTests PRIVATE Kite::PluginRuntime)
add_dependencies(KitePluginRuntimeTests KitePluginRuntimeGood KitePluginRuntimeFail)
add_test(NAME PluginRuntimeTests COMMAND KitePluginRuntimeTests
    $<TARGET_FILE:KitePluginRuntimeGood> $<TARGET_FILE:KitePluginRuntimeFail> "$<CONFIG>")
set_tests_properties(PluginRuntimeTests PROPERTIES LABELS "plugin;cpu" TIMEOUT 30)

# Dedicated Foundation, Application & Services Unit Test Target (AF-02)
add_executable(KiteFoundationUnitTests EXCLUDE_FROM_ALL
    src/Test_CoreFoundationAndServicesUnit.cpp
)
target_include_directories(KiteFoundationUnitTests PRIVATE src)
target_link_libraries(KiteFoundationUnitTests PRIVATE
    Kite::Core
    Kite::Platform
)
if (MSVC)
    target_compile_options(KiteFoundationUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME FoundationUnitTests COMMAND $<TARGET_FILE:KiteFoundationUnitTests>)
set_tests_properties(FoundationUnitTests PROPERTIES LABELS "foundation;cpu" TIMEOUT 30)

# Dedicated Scene Command Buffer & Mutation Boundaries Unit Test Target (EJ-09)
add_executable(KiteSceneMutationUnitTests EXCLUDE_FROM_ALL
    src/Test_SceneCommandAndMutationUnit.cpp
)
target_include_directories(KiteSceneMutationUnitTests PRIVATE src)
target_link_libraries(KiteSceneMutationUnitTests PRIVATE
    Kite::Scene
    Kite::Physics
    Kite::Core
)
if (MSVC)
    target_compile_options(KiteSceneMutationUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME SceneMutationUnitTests COMMAND $<TARGET_FILE:KiteSceneMutationUnitTests>)
set_tests_properties(SceneMutationUnitTests PROPERTIES LABELS "scene;cpu" TIMEOUT 30)

# Dedicated SceneData & System Bridge Boundaries Unit Test Target (AF-03)
add_executable(KiteSceneDataUnitTests EXCLUDE_FROM_ALL
    src/Test_SceneDataUnit.cpp
)
target_include_directories(KiteSceneDataUnitTests PRIVATE src)
target_link_libraries(KiteSceneDataUnitTests PRIVATE
    Kite::Scene
    Kite::Core
)
if (MSVC)
    target_compile_options(KiteSceneDataUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME SceneDataUnitTests COMMAND $<TARGET_FILE:KiteSceneDataUnitTests>)
set_tests_properties(SceneDataUnitTests PROPERTIES LABELS "scene;data;cpu" TIMEOUT 30)

# Dedicated SceneComponentCodec & Unified SceneSerializer Unit Test Target (M21-A0.1)
add_executable(KiteSceneCodecUnitTests EXCLUDE_FROM_ALL
    src/Test_SceneComponentCodecUnit.cpp
)
target_include_directories(KiteSceneCodecUnitTests PRIVATE src)
target_link_libraries(KiteSceneCodecUnitTests PRIVATE
    Kite::Core
    Kite::SceneData
    Kite::Scene
    Kite::Physics
    Kite::Animation
    Kite::VFX
    Kite::UI2D
)
if (MSVC)
    target_compile_options(KiteSceneCodecUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME SceneCodecUnitTests COMMAND $<TARGET_FILE:KiteSceneCodecUnitTests>)
set_tests_properties(SceneCodecUnitTests PROPERTIES LABELS "scene;codec;cpu" TIMEOUT 30)

# Dedicated Shared Runtime Phases and Script API Unit Test Target (EJ-11)
add_executable(KiteSharedRuntimePhasesUnitTests EXCLUDE_FROM_ALL
    src/Test_SharedRuntimePhasesUnit.cpp
)
target_include_directories(KiteSharedRuntimePhasesUnitTests PRIVATE src)
target_link_libraries(KiteSharedRuntimePhasesUnitTests PRIVATE
    Kite::SceneRendering
    Kite::Scene
    Kite::Physics
    Kite::Core
)
if (MSVC)
    target_compile_options(KiteSharedRuntimePhasesUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME SharedRuntimePhasesUnitTests COMMAND $<TARGET_FILE:KiteSharedRuntimePhasesUnitTests>)
set_tests_properties(SharedRuntimePhasesUnitTests PROPERTIES LABELS "scene;sim;cpu" TIMEOUT 30)

# Dedicated Simulation Clock, Inputs and Pause/Step Unit Test Target (EJ-12)
add_executable(KiteSimulationClockUnitTests EXCLUDE_FROM_ALL
    src/Test_SimulationClockAndInputUnit.cpp
)
target_include_directories(KiteSimulationClockUnitTests PRIVATE src)
target_link_libraries(KiteSimulationClockUnitTests PRIVATE
    Kite::Scene
    Kite::Physics
    Kite::Core
    Kite::Platform
)
if (MSVC)
    target_compile_options(KiteSimulationClockUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME SimulationClockUnitTests COMMAND $<TARGET_FILE:KiteSimulationClockUnitTests>)
set_tests_properties(SimulationClockUnitTests PROPERTIES LABELS "scene;sim;clock;cpu" TIMEOUT 30)

add_executable(KiteM22ScaleScorecardTests EXCLUDE_FROM_ALL
    src/Test_M22ScaleScorecard.cpp
)
target_include_directories(KiteM22ScaleScorecardTests PRIVATE src)
target_link_libraries(KiteM22ScaleScorecardTests PRIVATE
    Kite::SceneRendering
    Kite::Scene
    Kite::Physics
    Kite::Animation
    Kite::Asset
    Kite::Core
)
if (MSVC)
    target_compile_options(KiteM22ScaleScorecardTests PRIVATE /bigobj /FS)
endif()
add_test(NAME M22ScaleScorecardTests COMMAND $<TARGET_FILE:KiteM22ScaleScorecardTests>)
set_tests_properties(M22ScaleScorecardTests PROPERTIES LABELS "sim;benchmark;cpu" TIMEOUT 180)

# Dedicated Editor Cutover Unit Test Target (EJ-13)
add_executable(KiteEditorCutoverUnitTests EXCLUDE_FROM_ALL
    src/Test_EditorCutoverUnit.cpp
)
target_include_directories(KiteEditorCutoverUnitTests PRIVATE src)
target_link_libraries(KiteEditorCutoverUnitTests PRIVATE
    Kite::Scene
    Kite::Physics
    Kite::Core
    Kite::Platform
)
if (MSVC)
    target_compile_options(KiteEditorCutoverUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME EditorCutoverUnitTests COMMAND $<TARGET_FILE:KiteEditorCutoverUnitTests>)
set_tests_properties(EditorCutoverUnitTests PROPERTIES LABELS "editor;sim;scene;cpu" TIMEOUT 30)

# Dedicated Runtime Cutover and Product Parity Unit Test Target (EJ-14)
add_executable(KiteRuntimeProductParityUnitTests EXCLUDE_FROM_ALL
    src/Test_RuntimeProductParityUnit.cpp
)
target_include_directories(KiteRuntimeProductParityUnitTests PRIVATE src)
target_link_libraries(KiteRuntimeProductParityUnitTests PRIVATE
    Kite::Scene
    Kite::Physics
    Kite::Core
    Kite::Platform
)
if (MSVC)
    target_compile_options(KiteRuntimeProductParityUnitTests PRIVATE /bigobj /FS)
endif()
add_test(NAME RuntimeProductParityUnitTests COMMAND $<TARGET_FILE:KiteRuntimeProductParityUnitTests>)
set_tests_properties(RuntimeProductParityUnitTests PROPERTIES LABELS "runtime;sim;scene;cpu" TIMEOUT 30)

# Dedicated CPU-Only Jobs and ECS Harness (EJ-00)
add_executable(KiteJobsECSTests EXCLUDE_FROM_ALL
    src/JobsECSTestMain.cpp
)

target_include_directories(KiteJobsECSTests PRIVATE
    src
)

target_link_libraries(KiteJobsECSTests PRIVATE
    Kite::Core
    Kite::Physics
    Kite::Scene
    Kite::ScriptTooling
)

if (MSVC)
    target_compile_options(KiteJobsECSTests PRIVATE /bigobj /FS)
endif()

# Python is part of the explicit baseline test toolchain; missing it must fail configure.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
function(kite_add_jobs_control name scenario)
    add_test(NAME ${name} COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_SOURCE_DIR}/scripts/run_jobs_ecs_harness.py" "$<TARGET_FILE:KiteJobsECSTests>"
        --case "${scenario}" --workspace "${CMAKE_CURRENT_BINARY_DIR}/baseline/$<CONFIG>/workspace"
        --report "${CMAKE_CURRENT_BINARY_DIR}/baseline/$<CONFIG>/${name}.json")
    set_tests_properties(${name} PROPERTIES LABELS "ecs-jobs;cpu" TIMEOUT 25)
endfunction()
kite_add_jobs_control(JobsECS_Control ecsj-03-bridge-control)
kite_add_jobs_control(JobsECS_QueuedDelivery queued-delivery-control)
kite_add_jobs_control(JobsECS_ThreadIdentity ecsj-02-thread-identity)
kite_add_jobs_control(JobsECS_LifecycleAdmission ej01-lifecycle-admission)
kite_add_jobs_control(JobsECS_ReviewFixes ej01-review-fixes)
kite_add_jobs_control(JobsECS_DeferredExecutor ej02-deferred-executor)
kite_add_jobs_control(JobsECS_CompilerThread ecsj-01-compiler-thread)
kite_add_jobs_control(JobsECS_CompilerHandoff ej03-compiler-handoff)
kite_add_jobs_control(JobsECS_ReloadCommit ej04-reload-commit)
kite_add_jobs_control(JobsECS_PhysicsLifetime ej05-physics-lifetime)
kite_add_jobs_control(JobsECS_PhysicsWaits ej06-physics-waits)
kite_add_jobs_control(JobsECS_HandlesShutdown ej07-handles-shutdown)
kite_add_jobs_control(JobsECS_Lifecycle current-format-lifecycle)
kite_add_jobs_control(JobsECS_HarnessFailure deliberate-failure)
kite_add_jobs_control(JobsECS_Watchdog watchdog-hang)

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
add_executable(KiteOpt0203ReviewTests EXCLUDE_FROM_ALL src/Test_Opt0203Review.cpp)
if(WIN32)
    foreach(variant A B BadABI BadBuild BadExports BadMetadata ThrowBind)
        add_library(KiteReviewScript${variant} SHARED EXCLUDE_FROM_ALL src/ReviewScriptModule.cpp)
        target_link_libraries(KiteReviewScript${variant} PRIVATE Kite::Scene Kite::Platform)
        target_include_directories(KiteReviewScript${variant} PRIVATE "${CMAKE_SOURCE_DIR}/Engine/Scene/include")
        target_compile_definitions(KiteReviewScript${variant} PRIVATE KITE_SCRIPT_BUILD_DLL)
    endforeach()
    target_compile_definitions(KiteReviewScriptB PRIVATE REVIEW_GENERATION=2)
    target_compile_definitions(KiteReviewScriptBadABI PRIVATE REVIEW_BAD_ABI)
    target_compile_definitions(KiteReviewScriptBadBuild PRIVATE REVIEW_BAD_BUILD)
    target_compile_definitions(KiteReviewScriptBadExports PRIVATE REVIEW_BAD_EXPORTS)
    target_compile_definitions(KiteReviewScriptBadMetadata PRIVATE REVIEW_BAD_METADATA)
    target_compile_definitions(KiteReviewScriptThrowBind PRIVATE REVIEW_THROW_BIND REVIEW_GENERATION=3)
    add_executable(KiteScriptLifecycleReviewTests EXCLUDE_FROM_ALL src/Test_ScriptLifecycleReview.cpp)
    target_link_libraries(KiteScriptLifecycleReviewTests PRIVATE Kite::Scene)
    add_dependencies(KiteScriptLifecycleReviewTests KiteReviewScriptA KiteReviewScriptB KiteReviewScriptBadABI KiteReviewScriptBadBuild KiteReviewScriptBadExports KiteReviewScriptBadMetadata KiteReviewScriptThrowBind)
    add_test(NAME ScriptLifecycleReviewTests COMMAND $<TARGET_FILE:KiteScriptLifecycleReviewTests>
        $<TARGET_FILE:KiteReviewScriptA> $<TARGET_FILE:KiteReviewScriptB> $<TARGET_FILE:KiteReviewScriptBadABI> $<TARGET_FILE:KiteReviewScriptBadBuild> $<TARGET_FILE:KiteReviewScriptBadExports> $<TARGET_FILE:KiteReviewScriptBadMetadata> $<TARGET_FILE:KiteReviewScriptThrowBind>)
    set_tests_properties(ScriptLifecycleReviewTests PROPERTIES LABELS "script;review;cpu" TIMEOUT 30 RUN_SERIAL TRUE)
endif()
add_executable(KiteSceneDataBoundaryTests EXCLUDE_FROM_ALL src/Test_SceneDataBoundary.cpp)
target_link_libraries(KiteSceneDataBoundaryTests PRIVATE Kite::SceneData)
add_test(NAME SceneDataBoundaryTests COMMAND $<TARGET_FILE:KiteSceneDataBoundaryTests>)
set_tests_properties(SceneDataBoundaryTests PROPERTIES LABELS "scene;data;cpu" TIMEOUT 30)
target_link_libraries(KiteOpt0203ReviewTests PRIVATE Kite::Scene)
if(MSVC)
    target_compile_options(KiteOpt0203ReviewTests PRIVATE /bigobj /FS)
endif()
add_test(NAME Opt0203ReviewRegressions COMMAND $<TARGET_FILE:KiteOpt0203ReviewTests>)
set_tests_properties(Opt0203ReviewRegressions PROPERTIES LABELS "review;ecs-jobs;sim;cpu" TIMEOUT 60)

list(APPEND KITE_TEST_TARGETS KiteStaticPluginLifetimeTests KiteSceneDataBoundaryTests KiteOpt0203ReviewTests KiteFoundationUnitTests KiteSceneMutationUnitTests KiteSimulationClockUnitTests KiteM22ScaleScorecardTests KiteEditorCutoverUnitTests KiteRuntimeProductParityUnitTests KiteProjectUnitTests KiteAssetUnitTests KiteAssetFormatUnitTests KitePrefabUnitTests KitePrefabVariantUnitTests KiteSceneDataUnitTests KiteSceneCodecUnitTests KiteSharedRuntimePhasesUnitTests KiteRenderUnitTests KitePluginUnitTests KiteTests KiteMaterialUnitTests KiteVFXCoreTests KiteVFXUnitTests KiteVFXGPUTests KiteAssetInspectorGPUTests KiteAnimationCoreTests KiteAnimationUnitTests KiteJobsECSTests)
list(APPEND KITE_TEST_TARGETS KitePluginFoundationTests KitePluginSelectionTests KitePluginsPanelWorkflowTests KitePluginRuntimeTests KitePluginDocumentGuardTests KitePluginRestartTests)
list(APPEND KITE_TEST_TARGETS KitePrimitiveTests KiteRHIIdentityTests KiteRHIRetirementTests KiteRHIStateTests KiteRHIFrameTests KiteRHIPresentationTests KiteImageSourceTests)
list(APPEND KITE_TEST_TARGETS KiteTransientGraphTests KiteRHIIndirectTests)
list(APPEND KITE_TEST_TARGETS KiteLocalShadowRenderingTests KiteLocalShadowTests KiteEnvironmentRenderingTests KiteEnvironmentBakeTests KiteMaterialGraphTests KiteCascadedShadowMapTests KiteCascadedShadowRenderingTests KiteSkinnedRenderingTests KiteDetachedRuntimeAnimationTests KiteDetachedRuntimeVFXTests KiteVFXBenchmarkTests KiteAnimationC11ReferenceTests KiteAnimationC12BenchmarkTests)
if(TARGET KiteVFXStudioTests)
    list(APPEND KITE_TEST_TARGETS KiteVFXStudioTests)
endif()
list(APPEND KITE_TEST_TARGETS KiteMaterialGraphCompilerTests KiteMaterialGraphRuntimeTests KiteMaterialGraphResourceTests KiteMaterialGraphSlangTests KiteMaterialGraphOpenGLPolicyTests)
list(APPEND KITE_TEST_TARGETS KiteRenderLifetimeStressTests KiteM15U10BaselineScorecard)
list(APPEND KITE_TEST_TARGETS KiteRenderAcceptanceTests)
if(WIN32)
    add_executable(KiteBuildWorkflowTests EXCLUDE_FROM_ALL src/Test_BuildWorkflow.cpp "${CMAKE_SOURCE_DIR}/Editor/src/RuntimeBuild.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
    target_include_directories(KiteBuildWorkflowTests PRIVATE src "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/Editor/generated/$<CONFIG>")
    target_link_libraries(KiteBuildWorkflowTests PRIVATE Kite::Asset Kite::Cooker Kite::Project Kite::Plugin)
    add_dependencies(KiteBuildWorkflowTests KiteRuntime)
    target_compile_definitions(KiteBuildWorkflowTests PRIVATE KITE_TEST_RUNTIME_EXE="$<TARGET_FILE:KiteRuntime>" KITE_TEST_RUNTIME_HOST="$<TARGET_FILE:KiteRuntimeHost>")
    list(APPEND KITE_TEST_TARGETS KiteBuildWorkflowTests KiteScriptLifecycleReviewTests)
    add_test(NAME BuildWorkflowFixtureConfigure COMMAND "${CMAKE_COMMAND}"
        -G "${CMAKE_GENERATOR}"
        -S "${CMAKE_CURRENT_SOURCE_DIR}/src/BuildWorkflowFixture"
        -B "${CMAKE_CURRENT_BINARY_DIR}/Build Workflow Fixture")
    set_tests_properties(BuildWorkflowFixtureConfigure PROPERTIES FIXTURES_SETUP BuildWorkflow)
    add_test(NAME BuildWorkflowTests COMMAND $<TARGET_FILE:KiteBuildWorkflowTests>
        "${CMAKE_COMMAND}" "${CMAKE_CURRENT_BINARY_DIR}/Build Workflow Fixture" "$<CONFIG>")
    set_tests_properties(BuildWorkflowTests PROPERTIES FIXTURES_REQUIRED BuildWorkflow RUN_SERIAL TRUE TIMEOUT 90)

    add_executable(KitePluginBuildWorkflowTests EXCLUDE_FROM_ALL src/Test_PluginBuildWorkflow.cpp "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
    target_include_directories(KitePluginBuildWorkflowTests PRIVATE src "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
    target_link_libraries(KitePluginBuildWorkflowTests PRIVATE Kite::Plugin Kite::Core Kite::PluginRuntime Kite::RuntimeHost)
    add_dependencies(KitePluginBuildWorkflowTests KitePluginSDKPackage)
    add_custom_command(TARGET KitePluginBuildWorkflowTests POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:KiteRuntimeHost>" "$<TARGET_FILE_DIR:KitePluginBuildWorkflowTests>")
    list(APPEND KITE_TEST_TARGETS KitePluginBuildWorkflowTests)
    add_executable(KiteProjectPluginCreatorTests EXCLUDE_FROM_ALL src/Test_ProjectPluginCreator.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/ProjectPluginCreator.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginsPanel.cpp"
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
    target_include_directories(KiteProjectPluginCreatorTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
    target_link_libraries(KiteProjectPluginCreatorTests PRIVATE Kite::Plugin Kite::Project Kite::UI Kite::RuntimeHost)
    add_dependencies(KiteProjectPluginCreatorTests KitePluginSDKPackage)
    add_custom_command(TARGET KiteProjectPluginCreatorTests POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:KiteRuntimeHost>" "$<TARGET_FILE_DIR:KiteProjectPluginCreatorTests>")
    list(APPEND KITE_TEST_TARGETS KiteProjectPluginCreatorTests)
    add_test(NAME ProjectPluginCreatorTests COMMAND $<TARGET_FILE:KiteProjectPluginCreatorTests> "${CMAKE_COMMAND}" "${CMAKE_SOURCE_DIR}/Templates/ProjectPlugin")
    set_tests_properties(ProjectPluginCreatorTests PROPERTIES LABELS "plugin;editor;native" TIMEOUT 150 RUN_SERIAL TRUE)
    add_test(NAME PluginBuildWorkflowTests COMMAND $<TARGET_FILE:KitePluginBuildWorkflowTests>
        "${CMAKE_COMMAND}" "${CMAKE_CURRENT_SOURCE_DIR}/src/PluginBuildFixture" "$<CONFIG>")
    set_tests_properties(PluginBuildWorkflowTests PROPERTIES RUN_SERIAL TRUE TIMEOUT 180)
    add_executable(KitePluginServicesTests EXCLUDE_FROM_ALL src/Test_PluginServices.cpp "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginEditorServices.cpp")
    target_include_directories(KitePluginServicesTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
    target_link_libraries(KitePluginServicesTests PRIVATE Kite::PluginServices Kite::UI Kite::EditorHost)
    add_dependencies(KitePluginServicesTests KitePluginSDKPackage)
    add_custom_command(TARGET KitePluginServicesTests POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:KiteRuntimeHost>" "$<TARGET_FILE_DIR:KitePluginServicesTests>")
    add_custom_command(TARGET KitePluginServicesTests POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:KiteEditorHost>" "$<TARGET_FILE_DIR:KitePluginServicesTests>")
    list(APPEND KITE_TEST_TARGETS KitePluginServicesTests)
    add_test(NAME PluginServicesTests COMMAND $<TARGET_FILE:KitePluginServicesTests> "${CMAKE_COMMAND}" "${CMAKE_CURRENT_SOURCE_DIR}/src/PluginBuildFixture")
    add_executable(KitePluginSessionTests EXCLUDE_FROM_ALL src/Test_PluginSession.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginRestartSnapshot.cpp"
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginSession.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp"
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginEditorServices.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
    target_include_directories(KitePluginSessionTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
    target_link_libraries(KitePluginSessionTests PRIVATE Kite::PluginServices Kite::Cooker Kite::UI Kite::EditorHost)
    add_dependencies(KitePluginSessionTests KitePluginSDKPackage)
    add_custom_command(TARGET KitePluginSessionTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:KiteRuntimeHost>" "$<TARGET_FILE_DIR:KitePluginSessionTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:KiteEditorHost>" "$<TARGET_FILE_DIR:KitePluginSessionTests>" VERBATIM)
    list(APPEND KITE_TEST_TARGETS KitePluginSessionTests)
    add_executable(KiteOptionalPluginFoundationTests EXCLUDE_FROM_ALL src/Test_OptionalPluginFoundation.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginRestartSnapshot.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginSession.cpp"
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginEditorServices.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
    target_include_directories(KiteOptionalPluginFoundationTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
    target_link_libraries(KiteOptionalPluginFoundationTests PRIVATE Kite::PluginServices Kite::UI Kite::EditorHost)
    add_dependencies(KiteOptionalPluginFoundationTests KitePluginSDKPackage)
    add_custom_command(TARGET KiteOptionalPluginFoundationTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:KiteRuntimeHost>" "$<TARGET_FILE_DIR:KiteOptionalPluginFoundationTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:KiteEditorHost>" "$<TARGET_FILE_DIR:KiteOptionalPluginFoundationTests>" VERBATIM)
    list(APPEND KITE_TEST_TARGETS KiteOptionalPluginFoundationTests)
    add_test(NAME OptionalPluginFoundationTests COMMAND $<TARGET_FILE:KiteOptionalPluginFoundationTests> "${CMAKE_COMMAND}" "${CMAKE_SOURCE_DIR}/Plugins")
    set_tests_properties(OptionalPluginFoundationTests PROPERTIES LABELS "plugin;native;foundation" TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME PluginSessionTests COMMAND $<TARGET_FILE:KitePluginSessionTests> "${CMAKE_COMMAND}" "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/create_project_plugin.py")
    set_tests_properties(PluginSessionTests PROPERTIES TIMEOUT 150 LABELS "plugin;editor;native")
    add_executable(KitePluginSubmissionTests EXCLUDE_FROM_ALL src/Test_PluginSubmission.cpp
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginRestartSnapshot.cpp"
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginSession.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp"
        "${CMAKE_SOURCE_DIR}/Editor/src/PluginEditorServices.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
    target_include_directories(KitePluginSubmissionTests PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src" "${CMAKE_BINARY_DIR}/PluginSDK/$<CONFIG>")
    target_link_libraries(KitePluginSubmissionTests PRIVATE Kite::PluginServices Kite::UI Kite::EditorHost)
    add_dependencies(KitePluginSubmissionTests KitePluginSDKPackage)
    add_custom_command(TARGET KitePluginSubmissionTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:KiteRuntimeHost>" "$<TARGET_FILE_DIR:KitePluginSubmissionTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:KiteEditorHost>" "$<TARGET_FILE_DIR:KitePluginSubmissionTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KitePluginSubmissionTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KitePluginSubmissionTests>" VERBATIM)
    list(APPEND KITE_TEST_TARGETS KitePluginSubmissionTests)
    set_tests_properties(PluginServicesTests PROPERTIES RUN_SERIAL TRUE LABELS "plugin;scene;cpu" TIMEOUT 180)

    add_executable(KiteVehiclePluginDataTests EXCLUDE_FROM_ALL
        src/Test_VehiclePluginData.cpp
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehicleComponents.cpp")
    target_include_directories(KiteVehiclePluginDataTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include")
    target_link_libraries(KiteVehiclePluginDataTests PRIVATE Kite::Plugin Kite::Core)
    list(APPEND KITE_TEST_TARGETS KiteVehiclePluginDataTests)
    add_test(NAME VehiclePluginDataTests COMMAND $<TARGET_FILE:KiteVehiclePluginDataTests> "${CMAKE_SOURCE_DIR}")
    set_tests_properties(VehiclePluginDataTests PROPERTIES LABELS "plugin;cpu;vehicle")

    add_executable(KiteVehiclePhysicsTests EXCLUDE_FROM_ALL
        src/Test_VehiclePhysics.cpp
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehicleComponents.cpp"
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehiclePhysics.cpp")
    target_include_directories(KiteVehiclePhysicsTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include"
        "${CMAKE_SOURCE_DIR}/Engine/Physics/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics"
        "${CMAKE_SOURCE_DIR}/ThirdParty/glm")
    target_link_libraries(KiteVehiclePhysicsTests PRIVATE Kite::Physics Kite::Core Kite::Plugin)
    list(APPEND KITE_TEST_TARGETS KiteVehiclePhysicsTests)
    add_test(NAME VehiclePhysicsTests COMMAND $<TARGET_FILE:KiteVehiclePhysicsTests> "${CMAKE_SOURCE_DIR}")
    set_tests_properties(VehiclePhysicsTests PROPERTIES LABELS "plugin;physics;vehicle;cpu")

    add_executable(KiteVehicleEditorTests EXCLUDE_FROM_ALL
        src/Test_VehicleEditorAuthoring.cpp
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehicleComponents.cpp"
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehiclePhysics.cpp"
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehiclePluginRuntime.cpp")
    target_include_directories(KiteVehicleEditorTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Editor/include"
        "${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include"
        "${CMAKE_SOURCE_DIR}/Engine/Physics/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics"
        "${CMAKE_SOURCE_DIR}/ThirdParty/glm")
    target_link_libraries(KiteVehicleEditorTests PRIVATE Kite::Scene Kite::Physics Kite::Core Kite::Plugin Kite::RuntimeHost)
    add_custom_command(TARGET KiteVehicleEditorTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:KiteRuntimeHost>" "$<TARGET_FILE_DIR:KiteVehicleEditorTests>")
    list(APPEND KITE_TEST_TARGETS KiteVehicleEditorTests)
    add_test(NAME VehicleEditorTests COMMAND $<TARGET_FILE:KiteVehicleEditorTests> "${CMAKE_SOURCE_DIR}")
    set_tests_properties(VehicleEditorTests PROPERTIES LABELS "plugin;editor;vehicle;cpu")

    add_executable(KiteVehicleAudioVFXTests EXCLUDE_FROM_ALL
        src/Test_VehicleAudioVFX.cpp
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/src/VehicleComponents.cpp")
    target_include_directories(KiteVehicleAudioVFXTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Vehicle/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/glm")
    target_link_libraries(KiteVehicleAudioVFXTests PRIVATE Kite::Core Kite::Plugin)
    list(APPEND KITE_TEST_TARGETS KiteVehicleAudioVFXTests)
    add_test(NAME VehicleAudioVFXTests COMMAND $<TARGET_FILE:KiteVehicleAudioVFXTests> "${CMAKE_SOURCE_DIR}")
    set_tests_properties(VehicleAudioVFXTests PROPERTIES LABELS "plugin;audio;vfx;vehicle;cpu")

    add_executable(KiteSplinePluginTests EXCLUDE_FROM_ALL
        src/Test_SplinePlugin.cpp)
    target_include_directories(KiteSplinePluginTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/glm"
        "${CMAKE_SOURCE_DIR}/ThirdParty/entt/src"
        "${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics")
    target_link_libraries(KiteSplinePluginTests PRIVATE Kite::SplineRuntime Kite::Physics Kite::Scene Kite::Core Kite::Plugin)
    list(APPEND KITE_TEST_TARGETS KiteSplinePluginTests)
    add_test(NAME SplinePluginTests COMMAND $<TARGET_FILE:KiteSplinePluginTests> "${CMAKE_SOURCE_DIR}")
    set_tests_properties(SplinePluginTests PROPERTIES LABELS "plugin;spline;physics;cpu")
endif()
if (TARGET KiteTerrainRuntime)
    add_executable(KiteTerrainPluginTests src/Test_TerrainPlugin.cpp)
    target_include_directories(KiteTerrainPluginTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Editor/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Spline/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include"
        "${CMAKE_SOURCE_DIR}/ThirdParty/glm"
        "${CMAKE_SOURCE_DIR}/ThirdParty/entt/src"
        "${CMAKE_SOURCE_DIR}/ThirdParty/JoltPhysics")
    target_link_libraries(KiteTerrainPluginTests PRIVATE Kite::TerrainRuntime Kite::TerrainEditor Kite::SplineRuntime Kite::Physics Kite::Scene Kite::Core Kite::Plugin)
    list(APPEND KITE_TEST_TARGETS KiteTerrainPluginTests)
    add_test(NAME TerrainPluginTests COMMAND $<TARGET_FILE:KiteTerrainPluginTests> "${CMAKE_SOURCE_DIR}")
    set_tests_properties(TerrainPluginTests PROPERTIES LABELS "plugin;terrain;physics;cpu")
endif()
add_executable(KiteProjectScriptBoundaryTests EXCLUDE_FROM_ALL src/Test_ProjectScriptBoundary.cpp)
target_include_directories(KiteProjectScriptBoundaryTests PRIVATE src "${CMAKE_SOURCE_DIR}/Runtime/src" "${CMAKE_BINARY_DIR}/Editor/generated/$<CONFIG>")
target_link_libraries(KiteProjectScriptBoundaryTests PRIVATE
    Kite::RuntimePlayer
    Kite::Project
    Kite::Scene
    Kite::ScriptTooling
    Kite::UI
    Kite::Physics
    Kite::Core
    Kite::Platform
)
if (MSVC)
    target_compile_options(KiteProjectScriptBoundaryTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteProjectScriptBoundaryTests)
add_dependencies(KiteProjectScriptBoundaryTests KiteRuntimeScripts)
add_custom_command(TARGET KiteProjectScriptBoundaryTests POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:KiteRuntimeHost>" "$<TARGET_FILE_DIR:KiteProjectScriptBoundaryTests>" VERBATIM)
add_test(NAME ProjectScriptBoundaryTests COMMAND $<TARGET_FILE:KiteProjectScriptBoundaryTests> $<TARGET_FILE:KiteRuntimeScripts>)
set_tests_properties(ProjectScriptBoundaryTests PROPERTIES LABELS "script;scene;cpu" TIMEOUT 120)

add_executable(KiteCanvas2DDocumentUnitTests EXCLUDE_FROM_ALL src/Test_Canvas2DDocumentUnit.cpp)
target_link_libraries(KiteCanvas2DDocumentUnitTests PRIVATE Kite::Core Kite::Asset Kite::Scene Kite::UI2D)
if(MSVC)
    target_compile_options(KiteCanvas2DDocumentUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteCanvas2DDocumentUnitTests)
add_test(NAME Canvas2DDocumentUnitTests COMMAND $<TARGET_FILE:KiteCanvas2DDocumentUnitTests>)
set_tests_properties(Canvas2DDocumentUnitTests PROPERTIES LABELS "ui;scene;cpu" TIMEOUT 30)

add_executable(KiteCanvas2DLayoutUnitTests EXCLUDE_FROM_ALL src/Test_Canvas2DLayoutUnit.cpp)
target_link_libraries(KiteCanvas2DLayoutUnitTests PRIVATE Kite::Core Kite::UI2D)
if(MSVC)
    target_compile_options(KiteCanvas2DLayoutUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteCanvas2DLayoutUnitTests)
add_test(NAME Canvas2DLayoutUnitTests COMMAND $<TARGET_FILE:KiteCanvas2DLayoutUnitTests>)
set_tests_properties(Canvas2DLayoutUnitTests PROPERTIES LABELS "ui;cpu" TIMEOUT 30)

add_executable(KiteCanvas2DInputAndBindingTests EXCLUDE_FROM_ALL src/Test_Canvas2DInputAndBindingUnit.cpp)
target_link_libraries(KiteCanvas2DInputAndBindingTests PRIVATE Kite::Core Kite::Scene Kite::UI2D)
if(MSVC)
    target_compile_options(KiteCanvas2DInputAndBindingTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteCanvas2DInputAndBindingTests)
add_test(NAME Canvas2DInputAndBindingUnitTests COMMAND $<TARGET_FILE:KiteCanvas2DInputAndBindingTests>)
set_tests_properties(Canvas2DInputAndBindingUnitTests PROPERTIES LABELS "ui;scene;cpu" TIMEOUT 30)

add_executable(KiteCanvas2DFontAndPacketTests EXCLUDE_FROM_ALL src/Test_Canvas2DFontAndPacketUnit.cpp)
target_link_libraries(KiteCanvas2DFontAndPacketTests PRIVATE Kite::Core Kite::Platform Kite::Renderer Kite::UI2D Kite::Scene)
if(MSVC)
    target_compile_options(KiteCanvas2DFontAndPacketTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteCanvas2DFontAndPacketTests)
add_test(NAME Canvas2DFontAndPacketUnitTests COMMAND $<TARGET_FILE:KiteCanvas2DFontAndPacketTests>)
set_tests_properties(Canvas2DFontAndPacketUnitTests PROPERTIES LABELS "ui;renderer;cpu" TIMEOUT 30)

add_executable(KiteCanvas2DExportValidationTests EXCLUDE_FROM_ALL src/Test_Canvas2DExportValidationUnit.cpp)
target_link_libraries(KiteCanvas2DExportValidationTests PRIVATE Kite::Core Kite::Asset Kite::Cooker Kite::Scene Kite::UI2D)
if(MSVC)
    target_compile_options(KiteCanvas2DExportValidationTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteCanvas2DExportValidationTests)
add_test(NAME Canvas2DExportValidationUnitTests COMMAND $<TARGET_FILE:KiteCanvas2DExportValidationTests>)
set_tests_properties(Canvas2DExportValidationUnitTests PROPERTIES LABELS "ui;asset;scene;cpu" TIMEOUT 30)

if(TARGET Kite::UI)
    add_executable(KiteCanvas2DAndUIBridgeTests EXCLUDE_FROM_ALL src/Test_Canvas2DAndUIBridgeUnit.cpp)
    target_link_libraries(KiteCanvas2DAndUIBridgeTests PRIVATE Kite::Core Kite::Scene Kite::UI2D Kite::UI)
    if(MSVC)
        target_compile_options(KiteCanvas2DAndUIBridgeTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND KITE_TEST_TARGETS KiteCanvas2DAndUIBridgeTests)
    add_test(NAME Canvas2DAndUIBridgeUnitTests COMMAND $<TARGET_FILE:KiteCanvas2DAndUIBridgeTests>)
    set_tests_properties(Canvas2DAndUIBridgeUnitTests PROPERTIES LABELS "ui;scene;cpu" TIMEOUT 30)

    add_executable(KiteCanvasDesignerUnitTests EXCLUDE_FROM_ALL src/Test_CanvasDesignerUnit.cpp)
    target_link_libraries(KiteCanvasDesignerUnitTests PRIVATE Kite::Core Kite::Scene Kite::UI2D Kite::UI)
    if(MSVC)
        target_compile_options(KiteCanvasDesignerUnitTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND KITE_TEST_TARGETS KiteCanvasDesignerUnitTests)
    add_test(NAME CanvasDesignerUnitTests COMMAND $<TARGET_FILE:KiteCanvasDesignerUnitTests>)
    set_tests_properties(CanvasDesignerUnitTests PROPERTIES LABELS "ui;editor;cpu" TIMEOUT 30)

    # Dedicated Prefab Studio & EntityInspector Variant UI Headless Tests (M21-A0.4)
    add_executable(KitePrefabStudioUnitTests EXCLUDE_FROM_ALL src/Test_PrefabStudioUnit.cpp)
    target_include_directories(KitePrefabStudioUnitTests PRIVATE src)
    target_link_libraries(KitePrefabStudioUnitTests PRIVATE Kite::Core Kite::Asset Kite::SceneData Kite::Scene Kite::Physics Kite::UI)
    if(MSVC)
        target_compile_options(KitePrefabStudioUnitTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND KITE_TEST_TARGETS KitePrefabStudioUnitTests)
    add_test(NAME PrefabStudioUnitTests COMMAND $<TARGET_FILE:KitePrefabStudioUnitTests>)
    set_tests_properties(PrefabStudioUnitTests PROPERTIES LABELS "scene;ui;editor;cpu" TIMEOUT 30)

    # Dedicated Editor Scene Undo/Redo & Panel Integration Tests (M21-A0.5)
    add_executable(KiteEditorSceneUndoTests EXCLUDE_FROM_ALL src/Test_EditorSceneUndo.cpp)
    target_include_directories(KiteEditorSceneUndoTests PRIVATE src)
    target_link_libraries(KiteEditorSceneUndoTests PRIVATE Kite::Core Kite::Asset Kite::SceneData Kite::Scene Kite::Physics Kite::UI)
    if(MSVC)
        target_compile_options(KiteEditorSceneUndoTests PRIVATE /bigobj /FS)
    endif()
    list(APPEND KITE_TEST_TARGETS KiteEditorSceneUndoTests)
    add_test(NAME EditorSceneUndoTests COMMAND $<TARGET_FILE:KiteEditorSceneUndoTests>)
    set_tests_properties(EditorSceneUndoTests PROPERTIES LABELS "scene;ui;editor;cpu" TIMEOUT 30)
endif()

# Dedicated Pure-CPU SceneTransactionHistory Zero-Disk Undo/Redo Unit Tests (M21-A0.5)
add_executable(KiteSceneUndoUnitTests EXCLUDE_FROM_ALL src/Test_SceneUndoUnit.cpp)
target_include_directories(KiteSceneUndoUnitTests PRIVATE src)
target_link_libraries(KiteSceneUndoUnitTests PRIVATE Kite::Core Kite::Asset Kite::SceneData Kite::Scene Kite::Physics)
if(MSVC)
    target_compile_options(KiteSceneUndoUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteSceneUndoUnitTests)
add_test(NAME SceneUndoUnitTests COMMAND $<TARGET_FILE:KiteSceneUndoUnitTests>)
set_tests_properties(SceneUndoUnitTests PROPERTIES LABELS "scene;cpu" TIMEOUT 30)

add_executable(KiteScriptPersistenceAndReflectionTests EXCLUDE_FROM_ALL src/Test_ScriptPersistenceAndReflectionUnit.cpp)
target_link_libraries(KiteScriptPersistenceAndReflectionTests PRIVATE Kite::Core Kite::SceneData Kite::Scene Kite::Physics)
if(MSVC)
    target_compile_options(KiteScriptPersistenceAndReflectionTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteScriptPersistenceAndReflectionTests)
add_test(NAME ScriptPersistenceAndReflectionUnitTests COMMAND $<TARGET_FILE:KiteScriptPersistenceAndReflectionTests>)
set_tests_properties(ScriptPersistenceAndReflectionUnitTests PROPERTIES LABELS "script;scene;cpu" TIMEOUT 30)

add_executable(KiteActorGameplayTests EXCLUDE_FROM_ALL src/Test_ActorGameplayUnit.cpp)
target_link_libraries(KiteActorGameplayTests PRIVATE Kite::Core Kite::SceneData Kite::SceneRendering Kite::Scene Kite::Physics Kite::Project)
if(MSVC)
    target_compile_options(KiteActorGameplayTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteActorGameplayTests)
add_test(NAME ActorGameplayUnitTests COMMAND $<TARGET_FILE:KiteActorGameplayTests>)
set_tests_properties(ActorGameplayUnitTests PROPERTIES LABELS "scene;physics;cpu" TIMEOUT 30)

add_executable(KiteCameraFoundationTests EXCLUDE_FROM_ALL src/Test_CameraFoundationUnit.cpp)
target_include_directories(KiteCameraFoundationTests PRIVATE rendering)
target_link_libraries(KiteCameraFoundationTests PRIVATE Kite::Core Kite::SceneData Kite::Renderer Kite::RHI Kite::SceneRendering Kite::Scene)
if(MSVC)
    target_compile_options(KiteCameraFoundationTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET KiteCameraFoundationTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteCameraFoundationTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteCameraFoundationTests>/dxil.dll")
endif()
list(APPEND KITE_TEST_TARGETS KiteCameraFoundationTests)
add_test(NAME CameraFoundationUnitTests COMMAND $<TARGET_FILE:KiteCameraFoundationTests>)
set_tests_properties(CameraFoundationUnitTests PROPERTIES LABELS "renderer;scene;cpu" TIMEOUT 30)

add_executable(KiteCameraDirectorTests EXCLUDE_FROM_ALL src/Test_CameraDirectorUnit.cpp)
target_include_directories(KiteCameraDirectorTests PRIVATE rendering)
target_link_libraries(KiteCameraDirectorTests PRIVATE Kite::Core Kite::SceneData Kite::Renderer Kite::RHI Kite::Physics Kite::Audio Kite::SceneRendering Kite::Scene)
if(MSVC)
    target_compile_options(KiteCameraDirectorTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET KiteCameraDirectorTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteCameraDirectorTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteCameraDirectorTests>/dxil.dll")
endif()
list(APPEND KITE_TEST_TARGETS KiteCameraDirectorTests)
add_test(NAME CameraDirectorUnitTests COMMAND $<TARGET_FILE:KiteCameraDirectorTests>)
set_tests_properties(CameraDirectorUnitTests PROPERTIES LABELS "scene;physics;renderer;cpu" TIMEOUT 30)

add_executable(KiteEditorCameraUXTests EXCLUDE_FROM_ALL src/Test_EditorCameraUXUnit.cpp)
target_include_directories(KiteEditorCameraUXTests PRIVATE rendering)
target_link_libraries(KiteEditorCameraUXTests PRIVATE Kite::Core Kite::SceneData Kite::Renderer Kite::RHI Kite::SceneRendering Kite::Scene)
if(MSVC)
    target_compile_options(KiteEditorCameraUXTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET KiteEditorCameraUXTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteEditorCameraUXTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteEditorCameraUXTests>/dxil.dll")
endif()
list(APPEND KITE_TEST_TARGETS KiteEditorCameraUXTests)
add_test(NAME EditorCameraUXUnitTests COMMAND $<TARGET_FILE:KiteEditorCameraUXTests>)
set_tests_properties(EditorCameraUXUnitTests PROPERTIES LABELS "renderer;scene;cpu" TIMEOUT 30)

set(KITE_VFX_REGRESSION_TARGETS
    KiteVFXCoreTests
    KiteVFXUnitTests
    KiteRenderUnitTests
    KiteAnimationUnitTests
    KiteVehicleAudioVFXTests
    KiteMaterialGraphTests
    KiteMaterialGraphCompilerTests
    KiteMaterialUnitTests
)
if(TARGET KiteMaterialGraphStudioUnitTests)
    list(APPEND KITE_VFX_REGRESSION_TARGETS KiteMaterialGraphStudioUnitTests)
endif()
if(TARGET KiteVFXStudioTests)
    list(APPEND KITE_VFX_REGRESSION_TARGETS KiteVFXStudioTests)
endif()
if(TARGET KiteVFXGPUTests)
    list(APPEND KITE_VFX_REGRESSION_TARGETS KiteVFXGPUTests)
endif()
if(TARGET KiteDetachedRuntimeVFXTests)
    list(APPEND KITE_VFX_REGRESSION_TARGETS KiteDetachedRuntimeVFXTests)
endif()
if(TARGET KiteRHIIndirectTests)
    list(APPEND KITE_VFX_REGRESSION_TARGETS KiteRHIIndirectTests)
endif()
if(TARGET KiteVFXBenchmarkTests)
    list(APPEND KITE_VFX_REGRESSION_TARGETS KiteVFXBenchmarkTests)
endif()
add_custom_target(KiteVFXRegressionTests DEPENDS ${KITE_VFX_REGRESSION_TARGETS})

add_executable(KiteCookerCLIUnitTests EXCLUDE_FROM_ALL src/Test_CookerCLIUnit.cpp)
target_link_libraries(KiteCookerCLIUnitTests PRIVATE Kite::Cooker Kite::Core Kite::Asset Kite::Project)
add_dependencies(KiteCookerCLIUnitTests KiteCooker)
target_compile_definitions(KiteCookerCLIUnitTests PRIVATE KITE_COOKER_EXE="$<TARGET_FILE:KiteCooker>")
if(MSVC)
    target_compile_options(KiteCookerCLIUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteCookerCLIUnitTests)
add_test(NAME CookerCLIUnitTests COMMAND $<TARGET_FILE:KiteCookerCLIUnitTests>)
set_tests_properties(CookerCLIUnitTests PROPERTIES LABELS "cooker;cli;cpu" TIMEOUT 60)

add_executable(KiteCookerGraphUnitTests EXCLUDE_FROM_ALL src/Test_CookGraphUnit.cpp)
target_link_libraries(KiteCookerGraphUnitTests PRIVATE
    Kite::Cooker Kite::Core Kite::Asset Kite::Animation Kite::VFX Kite::Project Kite::Plugin)
if(MSVC)
    target_compile_options(KiteCookerGraphUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteCookerGraphUnitTests)
add_test(NAME CookGraphUnitTests COMMAND $<TARGET_FILE:KiteCookerGraphUnitTests>)
set_tests_properties(CookGraphUnitTests PROPERTIES LABELS "cooker;graph;cpu" TIMEOUT 60)

add_executable(KiteCookerLintTests EXCLUDE_FROM_ALL src/Test_CookerLintUnit.cpp)
target_link_libraries(KiteCookerLintTests PRIVATE
    Kite::Cooker Kite::Core Kite::Asset Kite::Animation Kite::VFX Kite::Project Kite::Plugin Kite::SceneData)
add_dependencies(KiteCookerLintTests KiteCooker)
target_compile_definitions(KiteCookerLintTests PRIVATE KITE_COOKER_EXE="$<TARGET_FILE:KiteCooker>")
if(MSVC)
    target_compile_options(KiteCookerLintTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteCookerLintTests)
add_test(NAME KiteCookerLintTests COMMAND $<TARGET_FILE:KiteCookerLintTests>)
set_tests_properties(KiteCookerLintTests PROPERTIES LABELS "cooker;lint;cpu" TIMEOUT 60)

add_executable(KiteDerivedCacheUnitTests EXCLUDE_FROM_ALL src/Test_DerivedCacheUnit.cpp)
target_link_libraries(KiteDerivedCacheUnitTests PRIVATE
    Kite::Cooker Kite::Core Kite::Asset Kite::Project)
if(MSVC)
    target_compile_options(KiteDerivedCacheUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteDerivedCacheUnitTests)
add_test(NAME DerivedCacheUnitTests COMMAND $<TARGET_FILE:KiteDerivedCacheUnitTests>)
set_tests_properties(DerivedCacheUnitTests PROPERTIES LABELS "cooker;cache;cpu" TIMEOUT 60)

add_executable(KitePhysicsCookerUnitTests EXCLUDE_FROM_ALL src/Test_PhysicsCookerUnit.cpp)
target_link_libraries(KitePhysicsCookerUnitTests PRIVATE
    Kite::Cooker Kite::Core Kite::Asset Kite::Physics Kite::SceneData Kite::Scene Kite::Project)
if(MSVC)
    target_compile_options(KitePhysicsCookerUnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KitePhysicsCookerUnitTests)
add_test(NAME PhysicsCookerUnitTests COMMAND $<TARGET_FILE:KitePhysicsCookerUnitTests>)
set_tests_properties(PhysicsCookerUnitTests PROPERTIES LABELS "cooker;physics;cpu;m27" TIMEOUT 60)

add_executable(KitePackageV2UnitTests EXCLUDE_FROM_ALL src/Test_PackageV2Unit.cpp)
target_link_libraries(KitePackageV2UnitTests PRIVATE Kite::Core)
target_compile_definitions(KitePackageV2UnitTests PRIVATE KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
if(MSVC)
    target_compile_options(KitePackageV2UnitTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KitePackageV2UnitTests)
add_test(NAME PackageV2UnitTests COMMAND $<TARGET_FILE:KitePackageV2UnitTests>)
set_tests_properties(PackageV2UnitTests PROPERTIES LABELS "core;package;cpu" TIMEOUT 90)

add_executable(KiteStrictVFSAndAudioTests EXCLUDE_FROM_ALL src/Test_StrictVFSAndAudio.cpp)
target_include_directories(KiteStrictVFSAndAudioTests PRIVATE "${CMAKE_SOURCE_DIR}/Engine/SceneRendering/src")
target_link_libraries(KiteStrictVFSAndAudioTests PRIVATE
    Kite::Core Kite::Audio Kite::Asset Kite::Cooker Kite::RHI Kite::Scene Kite::SceneRendering Kite::UI2D)
target_compile_definitions(KiteStrictVFSAndAudioTests PRIVATE KITE_TEST_WORKSPACE_DIR="${CMAKE_CURRENT_BINARY_DIR}/Work/$<CONFIG>")
if(MSVC)
    target_compile_options(KiteStrictVFSAndAudioTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteStrictVFSAndAudioTests)
add_test(NAME StrictVFSAndAudioTests COMMAND $<TARGET_FILE:KiteStrictVFSAndAudioTests>)
set_tests_properties(StrictVFSAndAudioTests PROPERTIES LABELS "core;vfs;audio;cooker;cpu" TIMEOUT 90)

add_executable(KiteCookerFaultAndDeterminismTests EXCLUDE_FROM_ALL src/Test_CookerFaultAndDeterminism.cpp)
target_link_libraries(KiteCookerFaultAndDeterminismTests PRIVATE
    Kite::Cooker Kite::Core Kite::Asset Kite::Project Kite::Scene Kite::Animation Kite::VFX)
add_dependencies(KiteCookerFaultAndDeterminismTests KiteCooker KiteRuntime)
target_compile_definitions(KiteCookerFaultAndDeterminismTests PRIVATE
    KITE_COOKER_EXE="$<TARGET_FILE:KiteCooker>"
    KITE_RUNTIME_EXE="$<TARGET_FILE:KiteRuntime>"
    KITE_RUNTIME_DIR="$<TARGET_FILE_DIR:KiteRuntime>"
    KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(MSVC)
    target_compile_options(KiteCookerFaultAndDeterminismTests PRIVATE /bigobj /FS)
endif()
if(WIN32)
    add_custom_command(TARGET KiteCookerFaultAndDeterminismTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteCookerFaultAndDeterminismTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteCookerFaultAndDeterminismTests>/dxil.dll")
endif()
list(APPEND KITE_TEST_TARGETS KiteCookerFaultAndDeterminismTests)
add_test(NAME CookerFaultAndDeterminismTests COMMAND $<TARGET_FILE:KiteCookerFaultAndDeterminismTests>)
set_tests_properties(CookerFaultAndDeterminismTests PROPERTIES LABELS "cooker;fault;determinism;cpu" RUN_SERIAL TRUE TIMEOUT 240)

add_executable(KiteStaticMeshLODTests EXCLUDE_FROM_ALL src/Test_StaticMeshLODUnit.cpp)
target_link_libraries(KiteStaticMeshLODTests PRIVATE Kite::Core Kite::Asset Kite::Cooker)
if(MSVC)
    target_compile_options(KiteStaticMeshLODTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteStaticMeshLODTests)
add_test(NAME StaticMeshLODUnitTests COMMAND $<TARGET_FILE:KiteStaticMeshLODTests>)
set_tests_properties(StaticMeshLODUnitTests PROPERTIES LABELS "asset;cooker;cpu;m23" TIMEOUT 60)

add_executable(KiteSkeletalMeshLODTests EXCLUDE_FROM_ALL src/Test_SkeletalMeshLODUnit.cpp)
target_link_libraries(KiteSkeletalMeshLODTests PRIVATE Kite::Core Kite::Asset Kite::Animation Kite::Cooker Kite::Scene Kite::SceneRendering)
if(MSVC)
    target_compile_options(KiteSkeletalMeshLODTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteSkeletalMeshLODTests)
add_test(NAME SkeletalMeshLODUnitTests COMMAND $<TARGET_FILE:KiteSkeletalMeshLODTests>)
set_tests_properties(SkeletalMeshLODUnitTests PROPERTIES LABELS "animation;asset;cooker;cpu;m23" TIMEOUT 60)

add_executable(KiteLODSelectionTests EXCLUDE_FROM_ALL src/Test_LODSelectionUnit.cpp)
target_link_libraries(KiteLODSelectionTests PRIVATE Kite::Core Kite::Renderer Kite::Asset Kite::Cooker)
if(MSVC)
    target_compile_options(KiteLODSelectionTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteLODSelectionTests)
add_test(NAME LODSelectionUnitTests COMMAND $<TARGET_FILE:KiteLODSelectionTests>)
set_tests_properties(LODSelectionUnitTests PROPERTIES LABELS "renderer;lod;cpu;m23" TIMEOUT 60)

add_executable(KiteLODRenderingGPUTests EXCLUDE_FROM_ALL src/Test_LODRenderingGPU.cpp)
target_link_libraries(KiteLODRenderingGPUTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::Renderer Kite::Asset Kite::Animation Kite::Cooker Kite::RHI Kite::Core)
if(WIN32)
    add_custom_command(TARGET KiteLODRenderingGPUTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteLODRenderingGPUTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteLODRenderingGPUTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteLODRenderingGPUTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteLODRenderingGPUTests)
foreach(backend dx12 vulkan)
    add_test(NAME LODRenderingGPU_${backend} COMMAND $<TARGET_FILE:KiteLODRenderingGPUTests> ${backend})
    set_tests_properties(LODRenderingGPU_${backend} PROPERTIES LABELS "renderer;lod;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

add_executable(KiteGPUInstanceStreamTests EXCLUDE_FROM_ALL src/Test_GPUInstanceStream.cpp)
target_link_libraries(KiteGPUInstanceStreamTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::Renderer Kite::Asset Kite::Animation Kite::RHI Kite::Core)
target_compile_definitions(KiteGPUInstanceStreamTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteGPUInstanceStreamTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteGPUInstanceStreamTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteGPUInstanceStreamTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteGPUInstanceStreamTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteGPUInstanceStreamTests)
add_test(NAME GPUInstanceStreamCPU COMMAND $<TARGET_FILE:KiteGPUInstanceStreamTests> cpu)
set_tests_properties(GPUInstanceStreamCPU PROPERTIES LABELS "renderer;scene;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME GPUInstanceStream_${backend} COMMAND $<TARGET_FILE:KiteGPUInstanceStreamTests> ${backend})
    set_tests_properties(GPUInstanceStream_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

# Dedicated GPU Indirect Frustum + Discrete-LOD Culling & ShadowPass Indirect Test Target (M23-D2.1 / M23-D2.2)
add_executable(KiteGPUIndirectCullingTests EXCLUDE_FROM_ALL src/Test_GPUIndirectCulling.cpp)
target_link_libraries(KiteGPUIndirectCullingTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::Renderer Kite::RHI Kite::Core)
target_compile_definitions(KiteGPUIndirectCullingTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteGPUIndirectCullingTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteGPUIndirectCullingTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteGPUIndirectCullingTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteGPUIndirectCullingTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteGPUIndirectCullingTests)
add_test(NAME GPUIndirectCullingCPU COMMAND $<TARGET_FILE:KiteGPUIndirectCullingTests> cpu)
set_tests_properties(GPUIndirectCullingCPU PROPERTIES LABELS "renderer;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME GPUIndirectCulling_${backend} COMMAND $<TARGET_FILE:KiteGPUIndirectCullingTests> ${backend})
    set_tests_properties(GPUIndirectCulling_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

add_executable(KiteFlatMeshletAndAdmissionTests EXCLUDE_FROM_ALL src/Test_FlatMeshletAndAdmission.cpp)
target_link_libraries(KiteFlatMeshletAndAdmissionTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::Cooker Kite::Asset Kite::Renderer Kite::RHI Kite::Core)
target_compile_definitions(KiteFlatMeshletAndAdmissionTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteFlatMeshletAndAdmissionTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteFlatMeshletAndAdmissionTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteFlatMeshletAndAdmissionTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteFlatMeshletAndAdmissionTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteFlatMeshletAndAdmissionTests)
add_test(NAME FlatMeshletAdmissionCPU COMMAND $<TARGET_FILE:KiteFlatMeshletAndAdmissionTests> cpu)
set_tests_properties(FlatMeshletAdmissionCPU PROPERTIES LABELS "asset;cooker;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME FlatMeshletAdmission_${backend} COMMAND $<TARGET_FILE:KiteFlatMeshletAndAdmissionTests> ${backend})
    set_tests_properties(FlatMeshletAdmission_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

add_executable(KiteClusterConeAndHiZTests EXCLUDE_FROM_ALL src/Test_ClusterConeAndHiZCulling.cpp)
target_link_libraries(KiteClusterConeAndHiZTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::Cooker Kite::Asset Kite::Renderer Kite::RHI Kite::Core)
target_compile_definitions(KiteClusterConeAndHiZTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteClusterConeAndHiZTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteClusterConeAndHiZTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteClusterConeAndHiZTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteClusterConeAndHiZTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteClusterConeAndHiZTests)
add_test(NAME ClusterConeAndHiZCPU COMMAND $<TARGET_FILE:KiteClusterConeAndHiZTests> cpu)
set_tests_properties(ClusterConeAndHiZCPU PROPERTIES LABELS "renderer;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME ClusterConeAndHiZ_${backend} COMMAND $<TARGET_FILE:KiteClusterConeAndHiZTests> ${backend})
    set_tests_properties(ClusterConeAndHiZ_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

add_executable(KiteClusteredForwardPlusTests EXCLUDE_FROM_ALL src/Test_ClusteredForwardPlus.cpp)
target_link_libraries(KiteClusteredForwardPlusTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::MaterialGraphCompiler Kite::Renderer Kite::RHI Kite::Core)
target_compile_definitions(KiteClusteredForwardPlusTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteClusteredForwardPlusTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteClusteredForwardPlusTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteClusteredForwardPlusTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteClusteredForwardPlusTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteClusteredForwardPlusTests)
add_test(NAME ClusteredForwardPlusCPU COMMAND $<TARGET_FILE:KiteClusteredForwardPlusTests> cpu)
set_tests_properties(ClusteredForwardPlusCPU PROPERTIES LABELS "renderer;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME ClusteredForwardPlus_${backend} COMMAND $<TARGET_FILE:KiteClusteredForwardPlusTests> ${backend})
    set_tests_properties(ClusteredForwardPlus_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(KiteVisibilityBufferBindlessTests EXCLUDE_FROM_ALL src/Test_VisibilityBufferAndBindless.cpp)
target_link_libraries(KiteVisibilityBufferBindlessTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::Renderer Kite::RHI Kite::Core)
target_compile_definitions(KiteVisibilityBufferBindlessTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteVisibilityBufferBindlessTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteVisibilityBufferBindlessTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteVisibilityBufferBindlessTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteVisibilityBufferBindlessTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteVisibilityBufferBindlessTests)
add_test(NAME VisibilityBufferBindlessCPU COMMAND $<TARGET_FILE:KiteVisibilityBufferBindlessTests> cpu)
set_tests_properties(VisibilityBufferBindlessCPU PROPERTIES LABELS "renderer;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME VisibilityBufferBindless_${backend} COMMAND $<TARGET_FILE:KiteVisibilityBufferBindlessTests> ${backend})
    set_tests_properties(VisibilityBufferBindless_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(KiteClusterDAGTests EXCLUDE_FROM_ALL src/Test_ClusterDAG.cpp)
target_link_libraries(KiteClusterDAGTests PRIVATE
    Kite::Cooker Kite::SceneRendering Kite::Scene Kite::Asset Kite::Renderer Kite::RHI Kite::Core)
target_compile_definitions(KiteClusterDAGTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteClusterDAGTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteClusterDAGTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteClusterDAGTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteClusterDAGTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteClusterDAGTests)
add_test(NAME ClusterDAGCPU COMMAND $<TARGET_FILE:KiteClusterDAGTests> cpu)
set_tests_properties(ClusterDAGCPU PROPERTIES LABELS "renderer;asset;cooker;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME ClusterDAG_${backend} COMMAND $<TARGET_FILE:KiteClusterDAGTests> ${backend})
    set_tests_properties(ClusterDAG_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(KiteM23HybridVisibilityIntegrationTests EXCLUDE_FROM_ALL src/Test_M23HybridVisibilityIntegration.cpp)
target_link_libraries(KiteM23HybridVisibilityIntegrationTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::MaterialGraphCompiler Kite::Asset Kite::Renderer Kite::RHI Kite::Core)
target_compile_definitions(KiteM23HybridVisibilityIntegrationTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteM23HybridVisibilityIntegrationTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteM23HybridVisibilityIntegrationTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteM23HybridVisibilityIntegrationTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteM23HybridVisibilityIntegrationTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteM23HybridVisibilityIntegrationTests)
add_test(NAME M23HybridVisibilityIntegrationCPU COMMAND $<TARGET_FILE:KiteM23HybridVisibilityIntegrationTests> cpu)
set_tests_properties(M23HybridVisibilityIntegrationCPU PROPERTIES LABELS "renderer;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME M23HybridVisibilityIntegration_${backend} COMMAND $<TARGET_FILE:KiteM23HybridVisibilityIntegrationTests> ${backend})
    set_tests_properties(M23HybridVisibilityIntegration_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 300)
endforeach()

add_executable(KiteMeshShaderVisibilityTests EXCLUDE_FROM_ALL src/Test_MeshShaderVisibility.cpp)
target_link_libraries(KiteMeshShaderVisibilityTests PRIVATE
    Kite::Cooker Kite::SceneRendering Kite::Scene Kite::Asset Kite::Renderer Kite::RHI Kite::Core)
target_compile_definitions(KiteMeshShaderVisibilityTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteMeshShaderVisibilityTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteMeshShaderVisibilityTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteMeshShaderVisibilityTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteMeshShaderVisibilityTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteMeshShaderVisibilityTests)
add_test(NAME MeshShaderVisibilityCPU COMMAND $<TARGET_FILE:KiteMeshShaderVisibilityTests> cpu)
set_tests_properties(MeshShaderVisibilityCPU PROPERTIES LABELS "renderer;rhi;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME MeshShaderVisibility_${backend} COMMAND $<TARGET_FILE:KiteMeshShaderVisibilityTests> ${backend})
    set_tests_properties(MeshShaderVisibility_${backend} PROPERTIES LABELS "renderer;rhi;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(KiteVisBufferBinningTests EXCLUDE_FROM_ALL src/Test_VisBufferBinning.cpp)
target_link_libraries(KiteVisBufferBinningTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::Asset Kite::Renderer Kite::RHI Kite::Core)
target_compile_definitions(KiteVisBufferBinningTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteVisBufferBinningTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteVisBufferBinningTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteVisBufferBinningTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteVisBufferBinningTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteVisBufferBinningTests)
add_test(NAME VisBufferBinningCPU COMMAND $<TARGET_FILE:KiteVisBufferBinningTests> cpu)
set_tests_properties(VisBufferBinningCPU PROPERTIES LABELS "renderer;rhi;cpu;m23" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME VisBufferBinning_${backend} COMMAND $<TARGET_FILE:KiteVisBufferBinningTests> ${backend})
    set_tests_properties(VisBufferBinning_${backend} PROPERTIES LABELS "renderer;rhi;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(KiteM23AcceptanceAndScorecardTests EXCLUDE_FROM_ALL src/Test_M23AcceptanceAndScorecard.cpp)
target_link_libraries(KiteM23AcceptanceAndScorecardTests PRIVATE
    Kite::Cooker Kite::SceneRendering Kite::Scene Kite::Asset Kite::Renderer Kite::RHI Kite::Core glad glfw)
if(WIN32)
    target_link_libraries(KiteM23AcceptanceAndScorecardTests PRIVATE psapi)
    add_custom_command(TARGET KiteM23AcceptanceAndScorecardTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteM23AcceptanceAndScorecardTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteM23AcceptanceAndScorecardTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteM23AcceptanceAndScorecardTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteM23AcceptanceAndScorecardTests)
add_test(NAME M23AcceptanceCPU COMMAND $<TARGET_FILE:KiteM23AcceptanceAndScorecardTests> cpu)
set_tests_properties(M23AcceptanceCPU PROPERTIES LABELS "renderer;cooker;cpu;m23" TIMEOUT 90)
foreach(backend dx12 vulkan gl)
    add_test(NAME M23Acceptance_${backend} COMMAND $<TARGET_FILE:KiteM23AcceptanceAndScorecardTests> ${backend})
    set_tests_properties(M23Acceptance_${backend} PROPERTIES LABELS "renderer;gpu;m23;${backend}" RUN_SERIAL TRUE TIMEOUT 600)
endforeach()

add_executable(KiteM24ContractAndPolicyTests EXCLUDE_FROM_ALL src/Test_M24ContractAndPolicy.cpp)
target_link_libraries(KiteM24ContractAndPolicyTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::Asset Kite::Renderer Kite::RHI Kite::Core)
target_compile_definitions(KiteM24ContractAndPolicyTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteM24ContractAndPolicyTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteM24ContractAndPolicyTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteM24ContractAndPolicyTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteM24ContractAndPolicyTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteM24ContractAndPolicyTests)
add_test(NAME M24ContractPolicyCPU COMMAND $<TARGET_FILE:KiteM24ContractAndPolicyTests> cpu)
set_tests_properties(M24ContractPolicyCPU PROPERTIES LABELS "renderer;rhi;cpu;m24" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME M24ContractPolicy_${backend} COMMAND $<TARGET_FILE:KiteM24ContractAndPolicyTests> ${backend})
    set_tests_properties(M24ContractPolicy_${backend} PROPERTIES LABELS "renderer;rhi;gpu;m24;${backend}" RUN_SERIAL TRUE TIMEOUT 180)
endforeach()

add_executable(KiteM24ReflectionProbeTests EXCLUDE_FROM_ALL rendering/Test_M24ReflectionProbeTests.cpp)
target_include_directories(KiteM24ReflectionProbeTests PRIVATE rendering)
target_link_libraries(KiteM24ReflectionProbeTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::Asset Kite::Renderer Kite::RHI Kite::Core KiteRenderContractOracles glad glfw)
target_compile_definitions(KiteM24ReflectionProbeTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteM24ReflectionProbeTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteM24ReflectionProbeTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteM24ReflectionProbeTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteM24ReflectionProbeTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteM24ReflectionProbeTests)
add_test(NAME M24ReflectionProbeCPU COMMAND $<TARGET_FILE:KiteM24ReflectionProbeTests> cpu)
set_tests_properties(M24ReflectionProbeCPU PROPERTIES LABELS "renderer;rhi;cpu;m24" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME M24ReflectionProbe_${backend} COMMAND $<TARGET_FILE:KiteM24ReflectionProbeTests> ${backend} "${CMAKE_CURRENT_BINARY_DIR}/M24ReflectionProbe/$<CONFIG>/${backend}")
    set_tests_properties(M24ReflectionProbe_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "renderer;rhi;gpu;m24;${backend}" RUN_SERIAL TRUE TIMEOUT 240)
endforeach()

add_executable(KiteM24OctahedralEvalTests EXCLUDE_FROM_ALL rendering/Test_M24OctahedralEvalTests.cpp)
target_include_directories(KiteM24OctahedralEvalTests PRIVATE rendering)
target_link_libraries(KiteM24OctahedralEvalTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::Asset Kite::Renderer Kite::RHI Kite::Core KiteRenderContractOracles glad glfw)
target_compile_definitions(KiteM24OctahedralEvalTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteM24OctahedralEvalTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteM24OctahedralEvalTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteM24OctahedralEvalTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteM24OctahedralEvalTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteM24OctahedralEvalTests)
foreach(backend dx12 vulkan)
    add_test(NAME M24OctahedralEval_${backend} COMMAND $<TARGET_FILE:KiteM24OctahedralEvalTests> ${backend} "${CMAKE_CURRENT_BINARY_DIR}/M24OctahedralEval/$<CONFIG>/${backend}")
    set_tests_properties(M24OctahedralEval_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "renderer;rhi;gpu;m24;${backend}" RUN_SERIAL TRUE TIMEOUT 300)
endforeach()

add_executable(KiteM24DecalBufferTests EXCLUDE_FROM_ALL rendering/Test_M24DecalBufferTests.cpp)
target_include_directories(KiteM24DecalBufferTests PRIVATE rendering)
target_link_libraries(KiteM24DecalBufferTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::MaterialGraphCompiler Kite::Asset Kite::Renderer Kite::RHI Kite::Core KiteRenderContractOracles glad glfw)
target_compile_definitions(KiteM24DecalBufferTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteM24DecalBufferTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteM24DecalBufferTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteM24DecalBufferTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteM24DecalBufferTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteM24DecalBufferTests)
foreach(backend dx12 vulkan)
    add_test(NAME M24DecalBuffer_${backend} COMMAND $<TARGET_FILE:KiteM24DecalBufferTests> ${backend} "${CMAKE_CURRENT_BINARY_DIR}/M24DecalBuffer/$<CONFIG>/${backend}")
    set_tests_properties(M24DecalBuffer_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "renderer;rhi;gpu;m24;${backend}" RUN_SERIAL TRUE TIMEOUT 300)
endforeach()

add_executable(KiteM24RouteUnificationTests EXCLUDE_FROM_ALL rendering/Test_M24RouteUnificationTests.cpp)
target_include_directories(KiteM24RouteUnificationTests PRIVATE rendering)
target_link_libraries(KiteM24RouteUnificationTests PRIVATE
    Kite::SceneRendering Kite::Scene Kite::MaterialGraphCompiler Kite::Asset Kite::Renderer Kite::RHI Kite::Core KiteRenderContractOracles glad glfw)
target_compile_definitions(KiteM24RouteUnificationTests PRIVATE KITE_SHADER_DIR="${CMAKE_SOURCE_DIR}/Engine/Resources/Shaders")
if(WIN32)
    add_custom_command(TARGET KiteM24RouteUnificationTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxcompiler.dll" "$<TARGET_FILE_DIR:KiteM24RouteUnificationTests>/dxcompiler.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/ThirdParty/dxc/bin/x64/dxil.dll" "$<TARGET_FILE_DIR:KiteM24RouteUnificationTests>/dxil.dll")
endif()
if(MSVC)
    target_compile_options(KiteM24RouteUnificationTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KiteM24RouteUnificationTests)
add_test(NAME M24RouteUnificationCPU COMMAND $<TARGET_FILE:KiteM24RouteUnificationTests> cpu)
set_tests_properties(M24RouteUnificationCPU PROPERTIES LABELS "renderer;rhi;cpu;m24" TIMEOUT 60)
foreach(backend dx12 vulkan)
    add_test(NAME M24RouteUnification_${backend} COMMAND $<TARGET_FILE:KiteM24RouteUnificationTests> ${backend})
    set_tests_properties(M24RouteUnification_${backend} PROPERTIES WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" LABELS "renderer;rhi;gpu;m24;${backend}" RUN_SERIAL TRUE TIMEOUT 600)
endforeach()

add_executable(KitePhysicsParityAndLifecycleTests EXCLUDE_FROM_ALL src/Test_PhysicsParityAndLifecycle.cpp)
target_link_libraries(KitePhysicsParityAndLifecycleTests PRIVATE
    Kite::Core Kite::Project Kite::Asset Kite::SceneData Kite::Scene Kite::Physics)
if(TARGET Kite::UI)
    target_link_libraries(KitePhysicsParityAndLifecycleTests PRIVATE Kite::UI)
    target_compile_definitions(KitePhysicsParityAndLifecycleTests PRIVATE KITE_PHYSICS_TEST_HAS_UI=1)
endif()
if(TARGET Kite::PhysicsDebug)
    target_link_libraries(KitePhysicsParityAndLifecycleTests PRIVATE Kite::PhysicsDebug)
    target_compile_definitions(KitePhysicsParityAndLifecycleTests PRIVATE KITE_PHYSICS_TEST_HAS_DEBUG=1)
endif()
if(MSVC)
    target_compile_options(KitePhysicsParityAndLifecycleTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KitePhysicsParityAndLifecycleTests)
add_test(NAME PhysicsParityAndLifecycleTests COMMAND $<TARGET_FILE:KitePhysicsParityAndLifecycleTests>)
set_tests_properties(PhysicsParityAndLifecycleTests PROPERTIES LABELS "physics;scene;cpu;m27" TIMEOUT 60)

add_executable(KitePhysicsSimulationCorrectnessTests EXCLUDE_FROM_ALL src/Test_PhysicsSimulationCorrectness.cpp)
target_link_libraries(KitePhysicsSimulationCorrectnessTests PRIVATE
    Kite::Core Kite::SceneData Kite::Scene Kite::Physics)
if(MSVC)
    target_compile_options(KitePhysicsSimulationCorrectnessTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KitePhysicsSimulationCorrectnessTests)
add_test(NAME PhysicsSimulationCorrectnessTests COMMAND $<TARGET_FILE:KitePhysicsSimulationCorrectnessTests>)
set_tests_properties(PhysicsSimulationCorrectnessTests PROPERTIES LABELS "physics;scene;cpu;m27" TIMEOUT 60)

add_executable(KitePhysicsJointsAndQueriesTests EXCLUDE_FROM_ALL src/Test_PhysicsJointsAndQueries.cpp)
target_link_libraries(KitePhysicsJointsAndQueriesTests PRIVATE
    Kite::Core Kite::SceneData Kite::Scene Kite::Physics)
if(MSVC)
    target_compile_options(KitePhysicsJointsAndQueriesTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KitePhysicsJointsAndQueriesTests)
add_test(NAME PhysicsJointsAndQueriesTests COMMAND $<TARGET_FILE:KitePhysicsJointsAndQueriesTests>)
set_tests_properties(PhysicsJointsAndQueriesTests PROPERTIES LABELS "physics;scene;cpu;m27" TIMEOUT 60)

add_executable(KitePhysicsCharactersVehiclesAndRagdollTests EXCLUDE_FROM_ALL src/Test_PhysicsCharactersVehiclesAndRagdoll.cpp)
target_link_libraries(KitePhysicsCharactersVehiclesAndRagdollTests PRIVATE
    Kite::Core Kite::Asset Kite::SceneData Kite::Scene Kite::Physics Kite::Animation Kite::Audio)
if(MSVC)
    target_compile_options(KitePhysicsCharactersVehiclesAndRagdollTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KitePhysicsCharactersVehiclesAndRagdollTests)
add_test(NAME PhysicsCharactersVehiclesAndRagdollTests COMMAND $<TARGET_FILE:KitePhysicsCharactersVehiclesAndRagdollTests>)
set_tests_properties(PhysicsCharactersVehiclesAndRagdollTests PROPERTIES LABELS "physics;scene;cpu;m27" TIMEOUT 60)

add_executable(KitePhysicsShapesAndMaterialsTests EXCLUDE_FROM_ALL src/Test_PhysicsShapesAndMaterials.cpp)
target_include_directories(KitePhysicsShapesAndMaterialsTests PRIVATE
    "${CMAKE_SOURCE_DIR}/Plugins/Terrain/include"
    "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include")
target_link_libraries(KitePhysicsShapesAndMaterialsTests PRIVATE
    Kite::Core Kite::Project Kite::Asset Kite::Cooker Kite::SceneData Kite::Scene Kite::Physics Kite::Animation)
if(TARGET Kite::TerrainRuntime)
    target_link_libraries(KitePhysicsShapesAndMaterialsTests PRIVATE Kite::TerrainRuntime)
    target_compile_definitions(KitePhysicsShapesAndMaterialsTests PRIVATE KITE_PHYSICS_TEST_HAS_TERRAIN=1)
endif()
if(MSVC)
    target_compile_options(KitePhysicsShapesAndMaterialsTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KitePhysicsShapesAndMaterialsTests)
add_test(NAME PhysicsShapesAndMaterialsTests COMMAND $<TARGET_FILE:KitePhysicsShapesAndMaterialsTests>)
set_tests_properties(PhysicsShapesAndMaterialsTests PROPERTIES LABELS "physics;shapes;materials;cooker;scene;cpu;m27" TIMEOUT 90)

add_executable(KitePhysicsStressAndDeterminismTests EXCLUDE_FROM_ALL src/Test_PhysicsStressAndDeterminism.cpp)
target_link_libraries(KitePhysicsStressAndDeterminismTests PRIVATE
    Kite::Core Kite::SceneData Kite::Scene Kite::Physics)
if(MSVC)
    target_compile_options(KitePhysicsStressAndDeterminismTests PRIVATE /bigobj /FS)
endif()
list(APPEND KITE_TEST_TARGETS KitePhysicsStressAndDeterminismTests)
add_test(NAME PhysicsStressAndDeterminismTests COMMAND $<TARGET_FILE:KitePhysicsStressAndDeterminismTests>)
set_tests_properties(PhysicsStressAndDeterminismTests PROPERTIES LABELS "physics;stress;determinism;cpu;m27" TIMEOUT 120)

list(REMOVE_DUPLICATES KITE_TEST_TARGETS)
add_custom_target(KiteAllTests DEPENDS ${KITE_TEST_TARGETS} KiteRHIFoundationTests KiteRHIResourceTests KiteRHIResourceViewTests KiteRHIErrorTests KiteRHIIndirectTests KiteRenderServiceTests KiteRuntimeRenderTests KitePreviewRenderTests KiteArchitectureStressTests)

# Explicit review gate for known OPT-06 contract failures. Keep out of the
# routine regression suite until the incomplete plugin candidate is repaired.
add_executable(KiteOpt06ReviewProbes EXCLUDE_FROM_ALL
    plugin/Opt06ReviewProbes.cpp "${CMAKE_SOURCE_DIR}/Editor/src/PluginBuild.cpp" "${CMAKE_SOURCE_DIR}/Editor/src/OwnedProcess.cpp")
target_include_directories(KiteOpt06ReviewProbes PRIVATE "${CMAKE_SOURCE_DIR}/Editor/src")
target_link_libraries(KiteOpt06ReviewProbes PRIVATE Kite::Plugin Kite::PluginRuntime Kite::Scene)
add_dependencies(KiteOpt06ReviewProbes KitePluginRuntimeGood)
if(MSVC)
    target_compile_options(KiteOpt06ReviewProbes PRIVATE /bigobj /FS)
endif()

foreach(testTarget IN LISTS KITE_TEST_TARGETS)
    target_include_directories(${testTarget} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(${testTarget} PRIVATE
        KITE_TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        KITE_TEST_WORKSPACE_DIR="${KITE_TEST_WORKSPACE}"
        KITE_TEST_CMAKE_GENERATOR="${CMAKE_GENERATOR}")
    add_dependencies(${testTarget} KiteTestResources)
    if(KITE_USE_PCH)
        get_target_property(_kite_test_srcs ${testTarget} SOURCES)
        set(_kite_test_cpp_count 0)
        foreach(_src IN LISTS _kite_test_srcs)
            if(_src MATCHES "\\.cpp$")
                math(EXPR _kite_test_cpp_count "${_kite_test_cpp_count} + 1")
            endif()
        endforeach()
        if(_kite_test_cpp_count GREATER_EQUAL 3)
            kite_target_pch(${testTarget} CORE)
        endif()
    endif()
endforeach()
