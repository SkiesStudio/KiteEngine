# ==============================================================================
# KiteEngine Clean-Slate Test Suite (M24+ Public Kite::Engine Boundary)
# ==============================================================================
find_package(Python3 COMPONENTS Interpreter REQUIRED)

add_test(
    NAME ArchitectureBoundaryChecks
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/check_architecture.py" --root "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(ArchitectureBoundaryChecks PROPERTIES LABELS "architecture;cpu" TIMEOUT 60)

if(KITE_BUILD_SHARED_ENGINE)
    add_library(KiteTestScriptsValid SHARED
        src/Test_EngineHostBoundary_ValidScriptDll.cpp
    )
    target_compile_definitions(KiteTestScriptsValid PRIVATE
        KITE_SCRIPTS_DLL
        KITE_SCRIPT_BUILD_DLL
    )
    target_link_libraries(KiteTestScriptsValid PRIVATE
        Kite::Engine
    )
    if(MSVC)
        target_compile_options(KiteTestScriptsValid PRIVATE /FS)
    endif()

    add_library(KiteTestScriptsBadBuildId SHARED
        src/Test_EngineHostBoundary_BadBuildIdDll.cpp
    )
    target_compile_definitions(KiteTestScriptsBadBuildId PRIVATE
        KITE_SCRIPTS_DLL
        KITE_SCRIPT_BUILD_DLL
    )
    target_link_libraries(KiteTestScriptsBadBuildId PRIVATE
        Kite::Engine
    )
    if(MSVC)
        target_compile_options(KiteTestScriptsBadBuildId PRIVATE /FS)
    endif()

    add_executable(KiteEngineHostBoundaryTests
        src/Test_EngineHostBoundary.cpp
    )
    target_link_libraries(KiteEngineHostBoundaryTests PRIVATE
        Kite::Engine
    )
    target_compile_definitions(KiteEngineHostBoundaryTests PRIVATE
        KITE_TEST_VALID_SCRIPTS_DLL="$<TARGET_FILE:KiteTestScriptsValid>"
        KITE_TEST_BAD_BUILD_ID_SCRIPTS_DLL="$<TARGET_FILE:KiteTestScriptsBadBuildId>"
    )
    add_dependencies(KiteEngineHostBoundaryTests
        KiteTestScriptsValid
        KiteTestScriptsBadBuildId
    )
    kite_stage_runtime_dlls(KiteEngineHostBoundaryTests)
    if(MSVC)
        target_compile_options(KiteEngineHostBoundaryTests PRIVATE /FS)
    endif()

    add_test(
        NAME KiteEngineHostBoundaryTests
        COMMAND KiteEngineHostBoundaryTests
    )
    set_tests_properties(KiteEngineHostBoundaryTests PROPERTIES LABELS "boundary;cpu" TIMEOUT 120)
endif()

add_executable(KiteRenderDiagnosticsTests
    src/Test_RenderDiagnostics.cpp
    src/Test_ProfilerPanelHeaderGuard.cpp
)
target_include_directories(KiteRenderDiagnosticsTests PRIVATE
    ${CMAKE_SOURCE_DIR}/Engine/UI/include
)
target_link_libraries(KiteRenderDiagnosticsTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteRenderDiagnosticsTests)
endif()
if(MSVC)
    target_compile_options(KiteRenderDiagnosticsTests PRIVATE /FS)
endif()

add_test(
    NAME KiteRenderDiagnosticsTests
    COMMAND KiteRenderDiagnosticsTests
)
set_tests_properties(KiteRenderDiagnosticsTests PROPERTIES LABELS "diagnostics;cpu" TIMEOUT 120)

add_executable(KiteProfilerCoreTests
    src/Test_ProfilerCore.cpp
    src/Test_ProfilerDisabledTU.cpp
)
set_source_files_properties(src/Test_ProfilerDisabledTU.cpp PROPERTIES
    COMPILE_DEFINITIONS "KITE_ENABLE_PROFILER=0"
)
target_link_libraries(KiteProfilerCoreTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteProfilerCoreTests)
endif()
if(MSVC)
    target_compile_options(KiteProfilerCoreTests PRIVATE /FS)
endif()

add_test(
    NAME KiteProfilerCoreTests
    COMMAND KiteProfilerCoreTests
)
set_tests_properties(KiteProfilerCoreTests PROPERTIES LABELS "profiler;cpu" TIMEOUT 120)

add_executable(KiteReflectionAndSerializationTests
    src/Test_PropertyReflection.cpp
)
target_link_libraries(KiteReflectionAndSerializationTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteReflectionAndSerializationTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteReflectionAndSerializationTests)
endif()
if(MSVC)
    target_compile_options(KiteReflectionAndSerializationTests PRIVATE /FS)
endif()

add_test(
    NAME ReflectionAndSerializationTests
    COMMAND KiteReflectionAndSerializationTests
)
set_tests_properties(ReflectionAndSerializationTests PROPERTIES LABELS "reflection;serialization;cpu" TIMEOUT 120)

add_executable(KitePluginBatchTests
    src/Test_PluginBatchPerformance.cpp
)
target_link_libraries(KitePluginBatchTests PRIVATE
    Kite::Engine
    Kite::PluginServices
    Kite::RuntimeHost
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KitePluginBatchTests)
    add_custom_command(TARGET KitePluginBatchTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KitePluginBatchTests>"
        VERBATIM
    )
endif()
if(MSVC)
    target_compile_options(KitePluginBatchTests PRIVATE /FS)
endif()

add_test(
    NAME PluginBatchPerformanceTests
    COMMAND KitePluginBatchTests
)
set_tests_properties(PluginBatchPerformanceTests PROPERTIES LABELS "plugins;performance;cpu" TIMEOUT 180)

add_executable(KiteM26ContractAndPolicyTests
    src/Test_M26ContractAndPolicy.cpp
)
target_link_libraries(KiteM26ContractAndPolicyTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM26ContractAndPolicyTests)
endif()
if(MSVC)
    target_compile_options(KiteM26ContractAndPolicyTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM26ContractAndPolicyTests
    COMMAND KiteM26ContractAndPolicyTests
)
set_tests_properties(KiteM26ContractAndPolicyTests PROPERTIES LABELS "m26;nanite;gpu" TIMEOUT 300)

add_executable(KiteM26Int64AtomicProbesTests
    src/Test_M26Int64AtomicProbes.cpp
)
target_link_libraries(KiteM26Int64AtomicProbesTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM26Int64AtomicProbesTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM26Int64AtomicProbesTests)
endif()
if(MSVC)
    target_compile_options(KiteM26Int64AtomicProbesTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM26Int64AtomicProbesTests
    COMMAND KiteM26Int64AtomicProbesTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM26Int64AtomicProbesTests PROPERTIES LABELS "m26;nanite;gpu;validation" TIMEOUT 180)

add_executable(KiteM26MeshShaderAndVisIDTests
    src/Test_M26MeshShaderAndVisID.cpp
)
target_link_libraries(KiteM26MeshShaderAndVisIDTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM26MeshShaderAndVisIDTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM26MeshShaderAndVisIDTests)
endif()
if(MSVC)
    target_compile_options(KiteM26MeshShaderAndVisIDTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM26MeshShaderAndVisIDTests
    COMMAND KiteM26MeshShaderAndVisIDTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM26MeshShaderAndVisIDTests PROPERTIES LABELS "m26;nanite;gpu;validation" TIMEOUT 180)

add_executable(KiteM26ResolveAndMaterialsTests
    src/Test_M26ResolveAndMaterials.cpp
)
target_link_libraries(KiteM26ResolveAndMaterialsTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM26ResolveAndMaterialsTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM26ResolveAndMaterialsTests)
endif()
if(MSVC)
    target_compile_options(KiteM26ResolveAndMaterialsTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM26ResolveAndMaterialsTests
    COMMAND KiteM26ResolveAndMaterialsTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM26ResolveAndMaterialsTests PROPERTIES LABELS "m26;nanite;gpu;validation" TIMEOUT 420)

add_executable(KiteM26ClusterCookerTests
    src/Test_M26ClusterCooker.cpp
)
target_link_libraries(KiteM26ClusterCookerTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM26ClusterCookerTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM26ClusterCookerTests)
endif()
if(MSVC)
    target_compile_options(KiteM26ClusterCookerTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM26ClusterCookerTests
    COMMAND KiteM26ClusterCookerTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM26ClusterCookerTests PROPERTIES LABELS "m26;nanite;cooker;cpu" TIMEOUT 180)

add_executable(KiteM26RasterAndCullTests
    src/Test_M26RasterAndCull.cpp
)
target_link_libraries(KiteM26RasterAndCullTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM26RasterAndCullTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM26RasterAndCullTests)
endif()
if(MSVC)
    target_compile_options(KiteM26RasterAndCullTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM26RasterAndCullTests
    COMMAND KiteM26RasterAndCullTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM26RasterAndCullTests PROPERTIES LABELS "m26;nanite;gpu;validation" TIMEOUT 240)

add_executable(KiteM26StreamingTests
    src/Test_M26Streaming.cpp
)
target_link_libraries(KiteM26StreamingTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM26StreamingTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM26StreamingTests)
endif()
if(MSVC)
    target_compile_options(KiteM26StreamingTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM26StreamingTests
    COMMAND KiteM26StreamingTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM26StreamingTests PROPERTIES LABELS "m26;nanite;streaming;gpu;validation" TIMEOUT 240)

add_executable(KiteM26DiagnosticsAndLintTests
    src/Test_M26DiagnosticsAndLint.cpp
)
target_link_libraries(KiteM26DiagnosticsAndLintTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM26DiagnosticsAndLintTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM26DiagnosticsAndLintTests)
endif()
if(MSVC)
    target_compile_options(KiteM26DiagnosticsAndLintTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM26DiagnosticsAndLintTests
    COMMAND KiteM26DiagnosticsAndLintTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM26DiagnosticsAndLintTests PROPERTIES LABELS "m26;nanite;diagnostics;lint;gpu;validation" TIMEOUT 360)

add_executable(KiteCookerLintTests
    src/Test_CookerLint.cpp
)
target_link_libraries(KiteCookerLintTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteCookerLintTests)
endif()
if(MSVC)
    target_compile_options(KiteCookerLintTests PRIVATE /FS)
endif()

add_test(
    NAME KiteCookerLintTests
    COMMAND KiteCookerLintTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteCookerLintTests PROPERTIES LABELS "cooker;lint;m26;cpu" TIMEOUT 120)

add_executable(KiteM26NaniteScorecardTests
    src/Test_M26NaniteScorecard.cpp
)
target_link_libraries(KiteM26NaniteScorecardTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM26NaniteScorecardTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM26NaniteScorecardTests)
endif()
if(MSVC)
    target_compile_options(KiteM26NaniteScorecardTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM26NaniteScorecardTests
    COMMAND KiteM26NaniteScorecardTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM26NaniteScorecardTests PROPERTIES LABELS "m26;nanite;scorecard;gpu;validation" TIMEOUT 1200)

add_executable(KiteNavigationCoreTests
    src/Test_NavigationCore.cpp
)
target_link_libraries(KiteNavigationCoreTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteNavigationCoreTests)
endif()
if(MSVC)
    target_compile_options(KiteNavigationCoreTests PRIVATE /FS)
endif()

add_test(
    NAME NavigationCoreUnitTests
    COMMAND KiteNavigationCoreTests
)
set_tests_properties(NavigationCoreUnitTests PROPERTIES LABELS "navigation;cpu" TIMEOUT 120)

add_executable(KiteWindFieldTests
    src/Test_WindField.cpp
)
target_link_libraries(KiteWindFieldTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteWindFieldTests)
endif()
if(MSVC)
    target_compile_options(KiteWindFieldTests PRIVATE /FS)
endif()

add_test(
    NAME WindFieldUnitTests
    COMMAND KiteWindFieldTests
)
set_tests_properties(WindFieldUnitTests PROPERTIES LABELS "wind;cpu" TIMEOUT 120)

add_executable(KiteM28ContractAndPolicyTests
    src/Test_M28ContractAndPolicy.cpp
)
target_link_libraries(KiteM28ContractAndPolicyTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM28ContractAndPolicyTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM28ContractAndPolicyTests)
endif()
if(MSVC)
    target_compile_options(KiteM28ContractAndPolicyTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM28ContractAndPolicyTests
    COMMAND KiteM28ContractAndPolicyTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM28ContractAndPolicyTests PROPERTIES LABELS "m28;cpu" TIMEOUT 120)

add_executable(KiteM28ReflectionProbesTests
    src/Test_M28ReflectionProbes.cpp
)
target_link_libraries(KiteM28ReflectionProbesTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM28ReflectionProbesTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM28ReflectionProbesTests)
endif()
if(MSVC)
    target_compile_options(KiteM28ReflectionProbesTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM28ReflectionProbesTests
    COMMAND KiteM28ReflectionProbesTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM28ReflectionProbesTests PROPERTIES LABELS "m28;gpu;validation" TIMEOUT 600)

add_executable(KiteM28OctahedralEvalTests
    src/Test_M28OctahedralEval.cpp
)
target_link_libraries(KiteM28OctahedralEvalTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM28OctahedralEvalTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM28OctahedralEvalTests)
endif()
if(MSVC)
    target_compile_options(KiteM28OctahedralEvalTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM28OctahedralEvalTests
    COMMAND KiteM28OctahedralEvalTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM28OctahedralEvalTests PROPERTIES LABELS "m28;gpu;validation" TIMEOUT 600)

add_executable(KiteM28DecalBufferTests
    src/Test_M28DecalBuffer.cpp
)
target_link_libraries(KiteM28DecalBufferTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM28DecalBufferTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM28DecalBufferTests)
endif()
if(MSVC)
    target_compile_options(KiteM28DecalBufferTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM28DecalBufferTests
    COMMAND KiteM28DecalBufferTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM28DecalBufferTests PROPERTIES LABELS "m28;gpu;validation" TIMEOUT 600)

add_executable(KiteM28RouteUnificationTests
    src/Test_M28RouteUnification.cpp
)
target_link_libraries(KiteM28RouteUnificationTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM28RouteUnificationTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM28RouteUnificationTests)
endif()
if(MSVC)
    target_compile_options(KiteM28RouteUnificationTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM28RouteUnificationTests
    COMMAND KiteM28RouteUnificationTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM28RouteUnificationTests PROPERTIES LABELS "m28;gpu;validation" TIMEOUT 600)

add_executable(KiteM28CompatAndLifecycleTests
    src/Test_M28CompatAndLifecycle.cpp
)
target_link_libraries(KiteM28CompatAndLifecycleTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM28CompatAndLifecycleTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM28CompatAndLifecycleTests)
endif()
if(MSVC)
    target_compile_options(KiteM28CompatAndLifecycleTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM28CompatAndLifecycleTests
    COMMAND KiteM28CompatAndLifecycleTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM28CompatAndLifecycleTests PROPERTIES LABELS "m28;gpu;validation" TIMEOUT 900)

add_executable(KiteM28AcceptanceAndScorecardTests
    src/Test_M28AcceptanceAndScorecard.cpp
)
target_include_directories(KiteM28AcceptanceAndScorecardTests PRIVATE
    ${CMAKE_SOURCE_DIR}/ThirdParty/glfw/deps
)
target_link_libraries(KiteM28AcceptanceAndScorecardTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM28AcceptanceAndScorecardTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM28AcceptanceAndScorecardTests)
endif()
if(MSVC)
    target_compile_options(KiteM28AcceptanceAndScorecardTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM28AcceptanceAndScorecardTests
    COMMAND KiteM28AcceptanceAndScorecardTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM28AcceptanceAndScorecardTests PROPERTIES LABELS "m28;gpu;validation" TIMEOUT 900)
