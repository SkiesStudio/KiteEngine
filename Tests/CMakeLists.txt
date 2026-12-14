# ==============================================================================
# KiteEngine Clean-Slate Test Suite (M24+ Public Kite::Engine Boundary)
# ==============================================================================
find_package(Python3 COMPONENTS Interpreter REQUIRED)

add_test(NAME M52MeasurementContracts COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/test_m52.py")
set_tests_properties(M52MeasurementContracts PROPERTIES LABELS "m52;cpu" TIMEOUT 30)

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

add_executable(KiteShaderCacheAndParallelTests
    src/Test_ShaderCacheAndParallel.cpp
)
target_link_libraries(KiteShaderCacheAndParallelTests PRIVATE
    Kite::Engine
)
kite_stage_runtime_dlls(KiteShaderCacheAndParallelTests WITH_DXC)
if(MSVC)
    target_compile_options(KiteShaderCacheAndParallelTests PRIVATE /FS)
endif()

add_test(
    NAME KiteShaderCacheAndParallelTests
    COMMAND KiteShaderCacheAndParallelTests
)
set_tests_properties(KiteShaderCacheAndParallelTests PROPERTIES LABELS "rhi;cpu" TIMEOUT 120)

add_executable(KiteRenderDiagnosticsTests
    src/Test_RenderDiagnostics.cpp
    src/Test_ProfilerPanelHeaderGuard.cpp
)
target_include_directories(KiteRenderDiagnosticsTests PRIVATE
    ${CMAKE_SOURCE_DIR}/Editor/UI/include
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
set_tests_properties(KiteM26ResolveAndMaterialsTests PROPERTIES LABELS "m26;nanite;gpu;validation" TIMEOUT 600)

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
    src/Test_CookerLint_OpenWorld.cpp
    src/Test_CookerLint_M51.cpp
    src/Test_CookerLint_ModularImporters.cpp
    src/Test_CookerLint_RayTracing.cpp
    src/Test_CookerLint_Terrain.cpp
    src/Test_CookerLint_Water.cpp
)
target_link_libraries(KiteCookerLintTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteCookerLintTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteCookerLintTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteCookerLintTests PRIVATE /FS)
endif()

add_test(
    NAME KiteCookerLintTests
    COMMAND KiteCookerLintTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteCookerLintTests PROPERTIES LABELS "cooker;lint;m26;cpu" TIMEOUT 300)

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

add_executable(KiteM29DPhysicsHotPathAndConcurrencyTests
    src/Test_M29DPhysicsHotPathAndConcurrency.cpp
)
target_link_libraries(KiteM29DPhysicsHotPathAndConcurrencyTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29DPhysicsHotPathAndConcurrencyTests)
endif()
if(MSVC)
    target_compile_options(KiteM29DPhysicsHotPathAndConcurrencyTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29DPhysicsHotPathAndConcurrencyTests
    COMMAND KiteM29DPhysicsHotPathAndConcurrencyTests
)
set_tests_properties(KiteM29DPhysicsHotPathAndConcurrencyTests PROPERTIES LABELS "cpu;physics;m29d" TIMEOUT 120)

add_executable(KiteM29DPhysicsScaleBenchmarkTests
    src/Test_M29DPhysicsScaleBenchmark.cpp
)
target_link_libraries(KiteM29DPhysicsScaleBenchmarkTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29DPhysicsScaleBenchmarkTests)
endif()
if(MSVC)
    target_compile_options(KiteM29DPhysicsScaleBenchmarkTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29DPhysicsScaleBenchmarkTests
    COMMAND KiteM29DPhysicsScaleBenchmarkTests
)
set_tests_properties(KiteM29DPhysicsScaleBenchmarkTests PROPERTIES LABELS "cpu;physics;m29d" TIMEOUT 120)

add_executable(KiteM29DDoublePrecisionTests
    src/Test_M29DDoublePrecision.cpp
)
target_link_libraries(KiteM29DDoublePrecisionTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29DDoublePrecisionTests)
endif()
if(MSVC)
    target_compile_options(KiteM29DDoublePrecisionTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29DDoublePrecisionTests
    COMMAND KiteM29DDoublePrecisionTests
)
set_tests_properties(KiteM29DDoublePrecisionTests PROPERTIES LABELS "cpu;physics;m29d" TIMEOUT 120)

add_executable(KiteM29CAnimationModularityAndIKTests
    src/Test_M29CAnimationModularityAndIK.cpp
)
target_link_libraries(KiteM29CAnimationModularityAndIKTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29CAnimationModularityAndIKTests)
endif()
if(MSVC)
    target_compile_options(KiteM29CAnimationModularityAndIKTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29CAnimationModularityAndIKTests
    COMMAND KiteM29CAnimationModularityAndIKTests
)
set_tests_properties(KiteM29CAnimationModularityAndIKTests PROPERTIES LABELS "cpu;animation;m29c" TIMEOUT 120)

add_executable(KiteM29CCompressionAndVertex48BTests
    src/Test_M29CCompressionAndVertex48B.cpp
)
target_link_libraries(KiteM29CCompressionAndVertex48BTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM29CCompressionAndVertex48BTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29CCompressionAndVertex48BTests)
endif()
if(MSVC)
    target_compile_options(KiteM29CCompressionAndVertex48BTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29CCompressionAndVertex48BTests
    COMMAND KiteM29CCompressionAndVertex48BTests
)
set_tests_properties(KiteM29CCompressionAndVertex48BTests PROPERTIES LABELS "m29c;animation;gpu;validation" TIMEOUT 240)

add_executable(KiteM29CSIMDPoseAndCrowdTests
    src/Test_M29CSIMDPoseAndCrowd.cpp
)
target_link_libraries(KiteM29CSIMDPoseAndCrowdTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29CSIMDPoseAndCrowdTests)
endif()
if(MSVC)
    target_compile_options(KiteM29CSIMDPoseAndCrowdTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29CSIMDPoseAndCrowdTests
    COMMAND KiteM29CSIMDPoseAndCrowdTests
)
set_tests_properties(KiteM29CSIMDPoseAndCrowdTests PROPERTIES LABELS "cpu;animation;m29c" TIMEOUT 120)

add_executable(KiteM29BFeatureModularityTests
    src/Test_M29BFeatureModularity.cpp
)
target_link_libraries(KiteM29BFeatureModularityTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM29BFeatureModularityTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29BFeatureModularityTests)
endif()
if(MSVC)
    target_compile_options(KiteM29BFeatureModularityTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29BFeatureModularityTests
    COMMAND KiteM29BFeatureModularityTests
)
set_tests_properties(KiteM29BFeatureModularityTests PROPERTIES LABELS "m29b;renderer;gpu;validation" TIMEOUT 240)

add_executable(KiteM29BExtractionAndDeltaUploadTests
    src/Test_M29BExtractionAndDeltaUpload.cpp
)
target_link_libraries(KiteM29BExtractionAndDeltaUploadTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29BExtractionAndDeltaUploadTests)
endif()
if(MSVC)
    target_compile_options(KiteM29BExtractionAndDeltaUploadTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29BExtractionAndDeltaUploadTests
    COMMAND KiteM29BExtractionAndDeltaUploadTests
)
set_tests_properties(KiteM29BExtractionAndDeltaUploadTests PROPERTIES LABELS "m29b;renderer;gpu;validation" TIMEOUT 240)

add_executable(KiteM29BUnifiedRDGAndAliasingTests
    src/Test_M29BUnifiedRDGAndAliasing.cpp
)
target_link_libraries(KiteM29BUnifiedRDGAndAliasingTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29BUnifiedRDGAndAliasingTests)
endif()
if(MSVC)
    target_compile_options(KiteM29BUnifiedRDGAndAliasingTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29BUnifiedRDGAndAliasingTests
    COMMAND KiteM29BUnifiedRDGAndAliasingTests
)
set_tests_properties(KiteM29BUnifiedRDGAndAliasingTests PROPERTIES LABELS "m29b;renderer;gpu;validation" TIMEOUT 240)

add_executable(KiteM29BMultiQueueAndConcurrencyTests
    src/Test_M29BMultiQueueAndConcurrency.cpp
)
target_link_libraries(KiteM29BMultiQueueAndConcurrencyTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29BMultiQueueAndConcurrencyTests)
endif()
if(MSVC)
    target_compile_options(KiteM29BMultiQueueAndConcurrencyTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29BMultiQueueAndConcurrencyTests
    COMMAND KiteM29BMultiQueueAndConcurrencyTests
)
set_tests_properties(KiteM29BMultiQueueAndConcurrencyTests PROPERTIES LABELS "m29b;renderer;gpu;validation" TIMEOUT 300)

add_executable(KiteM29ECpuVfxConcurrencyTests
    src/Test_M29ECpuVfxConcurrency.cpp
)
target_link_libraries(KiteM29ECpuVfxConcurrencyTests PRIVATE
    Kite::Engine
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29ECpuVfxConcurrencyTests)
endif()
if(MSVC)
    target_compile_options(KiteM29ECpuVfxConcurrencyTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29ECpuVfxConcurrencyTests
    COMMAND KiteM29ECpuVfxConcurrencyTests
)
set_tests_properties(KiteM29ECpuVfxConcurrencyTests PROPERTIES LABELS "cpu;vfx;m29e" TIMEOUT 120)

add_executable(KiteM29EGpuSimAndExposedCBVTests
    src/Test_M29EGpuSimAndExposedCBV.cpp
)
target_link_libraries(KiteM29EGpuSimAndExposedCBVTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM29EGpuSimAndExposedCBVTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29EGpuSimAndExposedCBVTests)
endif()
if(MSVC)
    target_compile_options(KiteM29EGpuSimAndExposedCBVTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29EGpuSimAndExposedCBVTests
    COMMAND KiteM29EGpuSimAndExposedCBVTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM29EGpuSimAndExposedCBVTests PROPERTIES LABELS "gpu;vfx;m29e;validation" TIMEOUT 300)

add_executable(KiteM29ERadixSortAndClusteredVFXTests
    src/Test_M29ERadixSortAndClusteredVFX.cpp
)
target_link_libraries(KiteM29ERadixSortAndClusteredVFXTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM29ERadixSortAndClusteredVFXTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29ERadixSortAndClusteredVFXTests)
endif()
if(MSVC)
    target_compile_options(KiteM29ERadixSortAndClusteredVFXTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29ERadixSortAndClusteredVFXTests
    COMMAND KiteM29ERadixSortAndClusteredVFXTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM29ERadixSortAndClusteredVFXTests PROPERTIES LABELS "gpu;vfx;m29e;validation" TIMEOUT 300)

add_executable(KiteM39GpuParityAndCurvesTests
    src/Test_M39GpuParityAndCurves.cpp
)
target_link_libraries(KiteM39GpuParityAndCurvesTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM39GpuParityAndCurvesTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM39GpuParityAndCurvesTests)
endif()
if(MSVC)
    target_compile_options(KiteM39GpuParityAndCurvesTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM39GpuParityAndCurvesTests
    COMMAND KiteM39GpuParityAndCurvesTests --cpu-only
)
set_tests_properties(KiteM39GpuParityAndCurvesTests PROPERTIES LABELS "cpu;vfx;m39" TIMEOUT 120)

add_test(
    NAME KiteM39GpuParityAndCurvesTests_GPU
    COMMAND KiteM39GpuParityAndCurvesTests --gpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM39GpuParityAndCurvesTests_GPU PROPERTIES LABELS "gpu;vfx;m39;validation" TIMEOUT 300)

add_executable(KiteM39DepthCollisionSubEmittersRibbonsTests
    src/Test_M39DepthCollisionSubEmittersRibbons.cpp
)
target_link_libraries(KiteM39DepthCollisionSubEmittersRibbonsTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM39DepthCollisionSubEmittersRibbonsTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM39DepthCollisionSubEmittersRibbonsTests)
endif()
if(MSVC)
    target_compile_options(KiteM39DepthCollisionSubEmittersRibbonsTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM39DepthCollisionSubEmittersRibbonsTests
    COMMAND KiteM39DepthCollisionSubEmittersRibbonsTests --cpu-only
)
set_tests_properties(KiteM39DepthCollisionSubEmittersRibbonsTests PROPERTIES LABELS "cpu;vfx;m39" TIMEOUT 120)

add_test(
    NAME KiteM39DepthCollisionSubEmittersRibbonsTests_GPU
    COMMAND KiteM39DepthCollisionSubEmittersRibbonsTests --gpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM39DepthCollisionSubEmittersRibbonsTests_GPU PROPERTIES LABELS "gpu;vfx;m39;validation" TIMEOUT 300)

add_executable(KiteM39HalfResLightsVectorFieldsTests
    src/Test_M39HalfResLightsVectorFields.cpp
)
target_link_libraries(KiteM39HalfResLightsVectorFieldsTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM39HalfResLightsVectorFieldsTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM39HalfResLightsVectorFieldsTests)
endif()
if(MSVC)
    target_compile_options(KiteM39HalfResLightsVectorFieldsTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM39HalfResLightsVectorFieldsTests
    COMMAND KiteM39HalfResLightsVectorFieldsTests --cpu-only
)
set_tests_properties(KiteM39HalfResLightsVectorFieldsTests PROPERTIES LABELS "cpu;vfx;m39" TIMEOUT 120)

add_test(
    NAME KiteM39HalfResLightsVectorFieldsTests_GPU
    COMMAND KiteM39HalfResLightsVectorFieldsTests --gpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM39HalfResLightsVectorFieldsTests_GPU PROPERTIES LABELS "gpu;vfx;m39;validation" TIMEOUT 300)

add_executable(KiteM39MeshSurfaceBeamDecalTests
    src/Test_M39MeshSurfaceBeamDecal.cpp
)
target_link_libraries(KiteM39MeshSurfaceBeamDecalTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM39MeshSurfaceBeamDecalTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM39MeshSurfaceBeamDecalTests)
endif()
if(MSVC)
    target_compile_options(KiteM39MeshSurfaceBeamDecalTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM39MeshSurfaceBeamDecalTests
    COMMAND KiteM39MeshSurfaceBeamDecalTests --cpu-only
)
set_tests_properties(KiteM39MeshSurfaceBeamDecalTests PROPERTIES LABELS "cpu;vfx;m39" TIMEOUT 120)

add_test(
    NAME KiteM39MeshSurfaceBeamDecalTests_GPU
    COMMAND KiteM39MeshSurfaceBeamDecalTests --gpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM39MeshSurfaceBeamDecalTests_GPU PROPERTIES LABELS "gpu;vfx;m39;validation" TIMEOUT 300)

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

add_executable(KiteM29ContractAndPolicyTests
    src/Test_M29ContractAndPolicy.cpp
)
target_link_libraries(KiteM29ContractAndPolicyTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29ContractAndPolicyTests)
endif()
if(MSVC)
    target_compile_options(KiteM29ContractAndPolicyTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29ContractAndPolicyTests
    COMMAND KiteM29ContractAndPolicyTests
)
set_tests_properties(KiteM29ContractAndPolicyTests PROPERTIES LABELS "m29;cpu" TIMEOUT 120)

add_executable(KiteM29VSMTests
    src/Test_M29VSM.cpp
)
target_link_libraries(KiteM29VSMTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM29VSMTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29VSMTests)
endif()
if(MSVC)
    target_compile_options(KiteM29VSMTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29VSMTests
    COMMAND KiteM29VSMTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM29VSMTests PROPERTIES LABELS "m29;gpu;validation" TIMEOUT 600)

add_executable(KiteM29SkeletalNaniteTests
    src/Test_M29SkeletalNanite.cpp
)
target_link_libraries(KiteM29SkeletalNaniteTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM29SkeletalNaniteTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29SkeletalNaniteTests)
endif()
if(MSVC)
    target_compile_options(KiteM29SkeletalNaniteTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29SkeletalNaniteTests
    COMMAND KiteM29SkeletalNaniteTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM29SkeletalNaniteTests PROPERTIES LABELS "m29;skeletal;gpu;validation" TIMEOUT 600)

add_executable(KiteM29DiagnosticsAndLintTests
    src/Test_M29DiagnosticsAndLint.cpp
)
target_link_libraries(KiteM29DiagnosticsAndLintTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM29DiagnosticsAndLintTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29DiagnosticsAndLintTests)
endif()
if(MSVC)
    target_compile_options(KiteM29DiagnosticsAndLintTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29DiagnosticsAndLintTests
    COMMAND KiteM29DiagnosticsAndLintTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM29DiagnosticsAndLintTests PROPERTIES LABELS "m29;diagnostics;lint;gpu;validation" TIMEOUT 480)

add_executable(KiteM29ScorecardTests
    src/Test_M29Scorecard.cpp
)
target_link_libraries(KiteM29ScorecardTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM29ScorecardTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM29ScorecardTests)
endif()
if(MSVC)
    target_compile_options(KiteM29ScorecardTests PRIVATE /FS)
endif()

add_test(
    NAME KiteM29ScorecardTests
    COMMAND KiteM29ScorecardTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM29ScorecardTests PROPERTIES LABELS "m29;scorecard;gpu;validation" TIMEOUT 600)

add_executable(KiteWorldAuthoringSDKTests
    src/Test_WorldAuthoringSDK.cpp
)
target_link_libraries(KiteWorldAuthoringSDKTests PRIVATE
    Kite::Engine
    Kite::PluginServices
    Kite::RuntimeHost
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteWorldAuthoringSDKTests)
    add_custom_command(TARGET KiteWorldAuthoringSDKTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteWorldAuthoringSDKTests>"
        VERBATIM
    )
endif()
if(MSVC)
    target_compile_options(KiteWorldAuthoringSDKTests PRIVATE /FS)
endif()

add_test(
    NAME WorldAuthoringSDKTests
    COMMAND KiteWorldAuthoringSDKTests
)
set_tests_properties(WorldAuthoringSDKTests PROPERTIES LABELS "world;sdk;cpu" TIMEOUT 180)

add_executable(KiteWorldAuthoringGPUParityTests
    src/Test_WorldAuthoringGPUParity.cpp
)
target_link_libraries(KiteWorldAuthoringGPUParityTests PRIVATE
    Kite::Engine
    Kite::PluginServices
    Kite::RuntimeHost
)
target_compile_definitions(KiteWorldAuthoringGPUParityTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteWorldAuthoringGPUParityTests)
    add_custom_command(TARGET KiteWorldAuthoringGPUParityTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteWorldAuthoringGPUParityTests>"
        VERBATIM
    )
endif()
if(MSVC)
    target_compile_options(KiteWorldAuthoringGPUParityTests PRIVATE /FS)
endif()

add_test(
    NAME WorldAuthoringGPUParityTests
    COMMAND KiteWorldAuthoringGPUParityTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(WorldAuthoringGPUParityTests PROPERTIES LABELS "world;gpu" TIMEOUT 240)

if(KITE_BUILD_EDITOR)
    add_library(KiteTestSplineRuntimeDll SHARED
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineRuntimeCore.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineRuntimeBusAndQueries.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineRuntimeJunctionAndWater.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineRuntimeScatter.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineRuntimeExports.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineCurve.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineExtruder.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineMeshDeformer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineScatter.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineFollower.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineJunction.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineWaterRibbon.cpp
    )
    target_include_directories(KiteTestSplineRuntimeDll PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/include"
    )
    target_link_libraries(KiteTestSplineRuntimeDll PRIVATE
        Kite::RuntimeHost
    )
    target_compile_definitions(KiteTestSplineRuntimeDll PRIVATE
        KITE_PLUGIN_ID="kite.spline"
        KITE_PLUGIN_MODULE_NAME="SplineRuntime"
        KITE_PLUGIN_BUILD_CONFIGURATION="$<CONFIG>"
        KITE_PLUGIN_SDK_FINGERPRINT="${KITE_PLUGIN_SDK_HASH}-$<CONFIG>"
        KITE_PLUGIN_TOOLCHAIN_FINGERPRINT="${KITE_PLUGIN_TOOLCHAIN_ID}-$<CONFIG>"
    )
    if(MSVC)
        target_compile_options(KiteTestSplineRuntimeDll PRIVATE /FS)
    endif()

    add_library(KiteTestSplineEditorDll SHARED
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Editor/src/SplinePluginEditor.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Editor/src/SplineEditorViewportTool.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Editor/src/SplineEditorInspectors.cpp
    )
    target_include_directories(KiteTestSplineEditorDll PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/include"
    )
    target_link_libraries(KiteTestSplineEditorDll PRIVATE
        Kite::EditorHost
        KiteTestSplineRuntimeDll
    )
    target_compile_definitions(KiteTestSplineEditorDll PRIVATE
        KITE_PLUGIN_ID="kite.spline"
        KITE_PLUGIN_MODULE_NAME="SplineEditor"
        KITE_PLUGIN_BUILD_CONFIGURATION="$<CONFIG>"
        KITE_PLUGIN_SDK_FINGERPRINT="${KITE_PLUGIN_SDK_HASH}-$<CONFIG>"
        KITE_PLUGIN_TOOLCHAIN_FINGERPRINT="${KITE_PLUGIN_TOOLCHAIN_ID}-$<CONFIG>"
    )
    if(MSVC)
        target_compile_options(KiteTestSplineEditorDll PRIVATE /FS)
    endif()

    add_executable(KiteSplinePluginTests
        src/Test_SplinePlugin.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineCurve.cpp
    )
    add_dependencies(KiteSplinePluginTests
        KiteTestSplineRuntimeDll
        KiteTestSplineEditorDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteSplinePluginTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/include"
    )
    target_link_libraries(KiteSplinePluginTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteSplinePluginTests PRIVATE
        KITE_TEST_SPLINE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestSplineRuntimeDll>"
        KITE_TEST_SPLINE_EDITOR_DLL_PATH="$<TARGET_FILE:KiteTestSplineEditorDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteSplinePluginTests)
    endif()
    add_custom_command(TARGET KiteSplinePluginTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteSplinePluginTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteSplinePluginTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteSplinePluginTests PRIVATE /FS)
    endif()

    add_test(
        NAME SplinePluginTests
        COMMAND KiteSplinePluginTests
    )
    set_tests_properties(SplinePluginTests PROPERTIES LABELS "plugins;spline;cpu" TIMEOUT 90)

    add_executable(KiteM42SplineMathAndCacheTests
        src/Test_M42SplineMathAndCache.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineCurve.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineMeshDeformer.cpp
    )
    add_dependencies(KiteM42SplineMathAndCacheTests
        KiteTestSplineRuntimeDll
        KiteRuntimeHost
    )
    target_include_directories(KiteM42SplineMathAndCacheTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/include"
    )
    target_link_libraries(KiteM42SplineMathAndCacheTests PRIVATE
        Kite::Engine
        Kite::Cooker
        Kite::PluginServices
        Kite::RuntimeHost
    )
    target_compile_definitions(KiteM42SplineMathAndCacheTests PRIVATE
        KITE_TEST_SPLINE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestSplineRuntimeDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM42SplineMathAndCacheTests)
    endif()
    add_custom_command(TARGET KiteM42SplineMathAndCacheTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteM42SplineMathAndCacheTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteM42SplineMathAndCacheTests PRIVATE /FS)
    endif()

    add_test(
        NAME M42SplineMathAndCacheTests
        COMMAND KiteM42SplineMathAndCacheTests
    )
    set_tests_properties(M42SplineMathAndCacheTests PROPERTIES LABELS "plugins;spline;cpu;m42" TIMEOUT 90)

    add_executable(KiteM42SplineEditorAuthoringTests
        src/Test_M42SplineEditorAuthoring.cpp
    )
    add_dependencies(KiteM42SplineEditorAuthoringTests
        KiteTestSplineRuntimeDll
        KiteTestSplineEditorDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteM42SplineEditorAuthoringTests PRIVATE
        ${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include
        ${CMAKE_SOURCE_DIR}/Engine/PluginServices/include
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/include
    )
    target_link_libraries(KiteM42SplineEditorAuthoringTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteM42SplineEditorAuthoringTests PRIVATE
        KITE_TEST_SPLINE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestSplineRuntimeDll>"
        KITE_TEST_SPLINE_EDITOR_DLL_PATH="$<TARGET_FILE:KiteTestSplineEditorDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM42SplineEditorAuthoringTests)
    endif()
    add_custom_command(TARGET KiteM42SplineEditorAuthoringTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteM42SplineEditorAuthoringTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteM42SplineEditorAuthoringTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteM42SplineEditorAuthoringTests PRIVATE /FS)
    endif()

    add_test(
        NAME M42SplineEditorAuthoringTests
        COMMAND KiteM42SplineEditorAuthoringTests
    )
    set_tests_properties(M42SplineEditorAuthoringTests PROPERTIES LABELS "plugins;spline;cpu;m42" TIMEOUT 90)

    add_executable(KiteM42SplineOpenWorldTests
        src/Test_M42SplineOpenWorld.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineCurve.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineExtruder.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineMeshDeformer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineScatter.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineFollower.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineJunction.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineWaterRibbon.cpp
    )
    add_dependencies(KiteM42SplineOpenWorldTests
        KiteTestSplineRuntimeDll
        KiteTestSplineEditorDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteM42SplineOpenWorldTests PRIVATE
        ${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include
        ${CMAKE_SOURCE_DIR}/Engine/PluginServices/include
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/include
    )
    target_link_libraries(KiteM42SplineOpenWorldTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteM42SplineOpenWorldTests PRIVATE
        KITE_TEST_SPLINE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestSplineRuntimeDll>"
        KITE_TEST_SPLINE_EDITOR_DLL_PATH="$<TARGET_FILE:KiteTestSplineEditorDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM42SplineOpenWorldTests)
    endif()
    add_custom_command(TARGET KiteM42SplineOpenWorldTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteM42SplineOpenWorldTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteM42SplineOpenWorldTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteM42SplineOpenWorldTests PRIVATE /FS)
    endif()

    add_test(
        NAME M42SplineOpenWorldTests
        COMMAND KiteM42SplineOpenWorldTests
    )
    set_tests_properties(M42SplineOpenWorldTests PROPERTIES LABELS "plugins;spline;cpu;m42" TIMEOUT 90)

    add_executable(KiteM42SplineGameplayAndCookerTests
        src/Test_M42SplineGameplayAndCooker.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineCurve.cpp
    )
    add_dependencies(KiteM42SplineGameplayAndCookerTests
        KiteTestSplineRuntimeDll
        KiteRuntimeHost
    )
    target_include_directories(KiteM42SplineGameplayAndCookerTests PRIVATE
        ${CMAKE_SOURCE_DIR}/Engine/PluginSDK/include
        ${CMAKE_SOURCE_DIR}/Engine/PluginServices/include
        ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/include
    )
    target_link_libraries(KiteM42SplineGameplayAndCookerTests PRIVATE
        Kite::Engine
        Kite::Cooker
        Kite::PluginServices
        Kite::RuntimeHost
    )
    target_compile_definitions(KiteM42SplineGameplayAndCookerTests PRIVATE
        KITE_TEST_SPLINE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestSplineRuntimeDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM42SplineGameplayAndCookerTests)
    endif()
    add_custom_command(TARGET KiteM42SplineGameplayAndCookerTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteM42SplineGameplayAndCookerTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteM42SplineGameplayAndCookerTests PRIVATE /FS)
    endif()

    add_test(
        NAME M42SplineGameplayAndCookerTests
        COMMAND KiteM42SplineGameplayAndCookerTests
    )
    set_tests_properties(M42SplineGameplayAndCookerTests PROPERTIES LABELS "plugins;spline;cpu;m42" TIMEOUT 90)

    add_library(KiteTestTerrainRuntimeDll SHARED
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainPluginRuntime.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainRuntimeCore.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainRuntimeQueries.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainRuntimeAuthoringApi.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainerStream.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainErosion.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainHeightmapIO.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainMaterialAssetSync.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainMaterialSync.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainQuery.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainPhysics.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainSplineCarver.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainBasinCarver.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainJunctionCarver.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainStreamPager.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainWorldGrid.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainHeightfieldAtlas.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainDeformCoupling.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainHLOD.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainNaniteBridge.cpp
    )
    target_include_directories(KiteTestTerrainRuntimeDll PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
    )
    target_link_libraries(KiteTestTerrainRuntimeDll PRIVATE
        Kite::RuntimeHost
    )
    target_compile_definitions(KiteTestTerrainRuntimeDll PRIVATE
        KITE_PLUGIN_ID="kite.terrain"
        KITE_PLUGIN_MODULE_NAME="TerrainRuntime"
        KITE_PLUGIN_BUILD_CONFIGURATION="$<CONFIG>"
        KITE_PLUGIN_SDK_FINGERPRINT="${KITE_PLUGIN_SDK_HASH}-$<CONFIG>"
        KITE_PLUGIN_TOOLCHAIN_FINGERPRINT="${KITE_PLUGIN_TOOLCHAIN_ID}-$<CONFIG>"
    )
    if(MSVC)
        target_compile_options(KiteTestTerrainRuntimeDll PRIVATE /FS)
    endif()

    add_library(KiteTestTerrainEditorDll SHARED
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Editor/src/TerrainPluginEditor.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Editor/src/TerrainEditorViewport.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Editor/src/TerrainCreationWizard.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Editor/src/TerrainMaterialEditorPanel.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Editor/src/TerrainSplineCarvePanel.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Editor/src/TerrainBrushes.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Editor/src/TerrainAutoSplat.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Editor/src/TerrainLayerPanel.cpp
    )
    target_include_directories(KiteTestTerrainEditorDll PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Editor/include"
    )
    target_link_libraries(KiteTestTerrainEditorDll PRIVATE
        Kite::EditorHost
        KiteTestTerrainRuntimeDll
    )
    target_compile_definitions(KiteTestTerrainEditorDll PRIVATE
        KITE_PLUGIN_ID="kite.terrain"
        KITE_PLUGIN_MODULE_NAME="TerrainEditor"
        KITE_PLUGIN_BUILD_CONFIGURATION="$<CONFIG>"
        KITE_PLUGIN_SDK_FINGERPRINT="${KITE_PLUGIN_SDK_HASH}-$<CONFIG>"
        KITE_PLUGIN_TOOLCHAIN_FINGERPRINT="${KITE_PLUGIN_TOOLCHAIN_ID}-$<CONFIG>"
    )
    if(MSVC)
        target_compile_options(KiteTestTerrainEditorDll PRIVATE /FS)
    endif()

    add_library(KiteTestFoliageRuntimeDll SHARED
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliagePluginRuntime.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliagePersistence.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageVolumeDsl.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageScatterEngine.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageProceduralGrass.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageCellManager.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliagePhysicsPool.cpp
    )
    target_include_directories(KiteTestFoliageRuntimeDll PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/include"
    )
    target_link_libraries(KiteTestFoliageRuntimeDll PRIVATE
        Kite::RuntimeHost
    )
    target_compile_definitions(KiteTestFoliageRuntimeDll PRIVATE
        KITE_PLUGIN_ID="kite.foliage"
        KITE_PLUGIN_MODULE_NAME="FoliageRuntime"
        KITE_PLUGIN_BUILD_CONFIGURATION="$<CONFIG>"
        KITE_PLUGIN_SDK_FINGERPRINT="${KITE_PLUGIN_SDK_HASH}-$<CONFIG>"
        KITE_PLUGIN_TOOLCHAIN_FINGERPRINT="${KITE_PLUGIN_TOOLCHAIN_ID}-$<CONFIG>"
    )
    if(MSVC)
        target_compile_options(KiteTestFoliageRuntimeDll PRIVATE /FS)
    endif()

    add_library(KiteTestFoliageEditorDll SHARED
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Editor/src/FoliagePluginEditor.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Editor/src/FoliageSpeciesPalettePanel.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Editor/src/FoliageBrushes.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Editor/src/FoliageSelection.cpp
    )
    target_include_directories(KiteTestFoliageEditorDll PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Editor/include"
    )
    target_link_libraries(KiteTestFoliageEditorDll PRIVATE
        Kite::EditorHost
        KiteTestFoliageRuntimeDll
    )
    target_compile_definitions(KiteTestFoliageEditorDll PRIVATE
        KITE_PLUGIN_ID="kite.foliage"
        KITE_PLUGIN_MODULE_NAME="FoliageEditor"
        KITE_PLUGIN_BUILD_CONFIGURATION="$<CONFIG>"
        KITE_PLUGIN_SDK_FINGERPRINT="${KITE_PLUGIN_SDK_HASH}-$<CONFIG>"
        KITE_PLUGIN_TOOLCHAIN_FINGERPRINT="${KITE_PLUGIN_TOOLCHAIN_ID}-$<CONFIG>"
    )
    if(MSVC)
        target_compile_options(KiteTestFoliageEditorDll PRIVATE /FS)
    endif()

    add_library(KiteTestWaterRuntimeDll SHARED
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/src/WaterPersistence.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/src/WaterSpatialIndex.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/src/WaterBuoyancySystem.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/src/WaterClipmapBuilder.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/src/WaterLakeMeshBuilder.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/src/WaterRuntimeExports.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/src/WaterPluginRuntime.cpp
    )
    target_include_directories(KiteTestWaterRuntimeDll PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/include"
    )
    target_link_libraries(KiteTestWaterRuntimeDll PRIVATE
        Kite::RuntimeHost
    )
    target_compile_definitions(KiteTestWaterRuntimeDll PRIVATE
        KITE_WATER_RUNTIME_EXPORTS
        KITE_PLUGIN_ID="kite.water"
        KITE_PLUGIN_MODULE_NAME="WaterRuntime"
        KITE_PLUGIN_BUILD_CONFIGURATION="$<CONFIG>"
        KITE_PLUGIN_SDK_FINGERPRINT="${KITE_PLUGIN_SDK_HASH}-$<CONFIG>"
        KITE_PLUGIN_TOOLCHAIN_FINGERPRINT="${KITE_PLUGIN_TOOLCHAIN_ID}-$<CONFIG>"
    )
    if(MSVC)
        target_compile_options(KiteTestWaterRuntimeDll PRIVATE /FS)
    endif()

    add_library(KiteTestWaterEditorDll SHARED
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Editor/src/WaterPluginEditor.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Editor/src/WaterEditorInspectors.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Editor/src/WaterEditorViewportTool.cpp
    )
    target_include_directories(KiteTestWaterEditorDll PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Water/Editor/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Water/Editor/src"
    )
    target_link_libraries(KiteTestWaterEditorDll PRIVATE
        Kite::EditorHost
        KiteTestWaterRuntimeDll
    )
    target_compile_definitions(KiteTestWaterEditorDll PRIVATE
        KITE_PLUGIN_ID="kite.water"
        KITE_PLUGIN_MODULE_NAME="WaterEditor"
        KITE_PLUGIN_BUILD_CONFIGURATION="$<CONFIG>"
        KITE_PLUGIN_SDK_FINGERPRINT="${KITE_PLUGIN_SDK_HASH}-$<CONFIG>"
        KITE_PLUGIN_TOOLCHAIN_FINGERPRINT="${KITE_PLUGIN_TOOLCHAIN_ID}-$<CONFIG>"
    )
    if(MSVC)
        target_compile_options(KiteTestWaterEditorDll PRIVATE /FS)
    endif()

    add_executable(KiteM48WaterFoundationAndBuoyancyTests
        src/Test_M48WaterFoundationAndBuoyancy.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/src/WaterPersistence.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/src/WaterClipmapBuilder.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/src/WaterLakeMeshBuilder.cpp
    )
    add_dependencies(KiteM48WaterFoundationAndBuoyancyTests
        KiteTestWaterRuntimeDll
        KiteTestWaterEditorDll
        KiteTestSplineRuntimeDll
        KiteTestTerrainRuntimeDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteM48WaterFoundationAndBuoyancyTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/include"
    )
    target_link_libraries(KiteM48WaterFoundationAndBuoyancyTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteM48WaterFoundationAndBuoyancyTests PRIVATE
        KITE_TEST_WATER_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestWaterRuntimeDll>"
        KITE_TEST_WATER_EDITOR_DLL_PATH="$<TARGET_FILE:KiteTestWaterEditorDll>"
        KITE_TEST_SPLINE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestSplineRuntimeDll>"
        KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
        KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM48WaterFoundationAndBuoyancyTests)
    endif()
    add_custom_command(TARGET KiteM48WaterFoundationAndBuoyancyTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteM48WaterFoundationAndBuoyancyTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteM48WaterFoundationAndBuoyancyTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteM48WaterFoundationAndBuoyancyTests PRIVATE /FS)
    endif()

    add_test(
        NAME KiteM48WaterFoundationAndBuoyancyTests
        COMMAND KiteM48WaterFoundationAndBuoyancyTests
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(KiteM48WaterFoundationAndBuoyancyTests PROPERTIES LABELS "plugins;water;cpu;m48" TIMEOUT 120)

    add_executable(KiteTerrainPluginTests
        src/Test_TerrainPlugin.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainerStream.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainHLOD.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainHeightmapIO.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
    )
    add_dependencies(KiteTerrainPluginTests
        KiteTestTerrainRuntimeDll
        KiteTestTerrainEditorDll
        KiteTestSplineRuntimeDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteTerrainPluginTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
    )
    target_link_libraries(KiteTerrainPluginTests PRIVATE
        Kite::Engine
        Kite::Cooker
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteTerrainPluginTests PRIVATE
        KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
        KITE_TEST_TERRAIN_EDITOR_DLL_PATH="$<TARGET_FILE:KiteTestTerrainEditorDll>"
        KITE_TEST_SPLINE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestSplineRuntimeDll>"
        KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteTerrainPluginTests)
    endif()
    add_custom_command(TARGET KiteTerrainPluginTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteTerrainPluginTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteTerrainPluginTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteTerrainPluginTests PRIVATE /FS)
    endif()

    add_test(
        NAME TerrainPluginTests
        COMMAND KiteTerrainPluginTests
    )
    set_tests_properties(TerrainPluginTests PROPERTIES LABELS "plugins;terrain;cpu" TIMEOUT 120)

    add_executable(KiteTerrainGPUParityTests
        src/Test_TerrainGPUParity.cpp
    )
    target_link_libraries(KiteTerrainGPUParityTests PRIVATE
        Kite::Engine
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteTerrainGPUParityTests)
    endif()
    if(MSVC)
        target_compile_options(KiteTerrainGPUParityTests PRIVATE /FS)
    endif()

    add_test(
        NAME TerrainGPUParityTests
        COMMAND KiteTerrainGPUParityTests
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(TerrainGPUParityTests PROPERTIES LABELS "plugins;terrain;gpu" TIMEOUT 180)

    add_executable(KiteTerrainLayerAndErosionTests
        src/Test_TerrainLayersAndErosion.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainerStream.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainHLOD.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
    )
    add_dependencies(KiteTerrainLayerAndErosionTests
        KiteTestTerrainRuntimeDll
        KiteTestTerrainEditorDll
        KiteTestSplineRuntimeDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteTerrainLayerAndErosionTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
    )
    target_link_libraries(KiteTerrainLayerAndErosionTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteTerrainLayerAndErosionTests PRIVATE
        KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
        KITE_TEST_TERRAIN_EDITOR_DLL_PATH="$<TARGET_FILE:KiteTestTerrainEditorDll>"
        KITE_TEST_SPLINE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestSplineRuntimeDll>"
        KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteTerrainLayerAndErosionTests)
    endif()
    add_custom_command(TARGET KiteTerrainLayerAndErosionTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteTerrainLayerAndErosionTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteTerrainLayerAndErosionTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteTerrainLayerAndErosionTests PRIVATE /FS)
    endif()

    add_test(
        NAME TerrainLayerAndErosionTests
        COMMAND KiteTerrainLayerAndErosionTests
    )
    set_tests_properties(TerrainLayerAndErosionTests PROPERTIES LABELS "plugins;terrain;cpu;m34" TIMEOUT 120)

    add_executable(KiteSplineNetworkAndWaterTests
        src/Test_SplineNetworkAndWater.cpp
    )
    add_dependencies(KiteSplineNetworkAndWaterTests
        KiteTestTerrainRuntimeDll
        KiteTestSplineRuntimeDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_link_libraries(KiteSplineNetworkAndWaterTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteSplineNetworkAndWaterTests PRIVATE
        KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
        KITE_TEST_SPLINE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestSplineRuntimeDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteSplineNetworkAndWaterTests)
    endif()
    add_custom_command(TARGET KiteSplineNetworkAndWaterTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteSplineNetworkAndWaterTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteSplineNetworkAndWaterTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteSplineNetworkAndWaterTests PRIVATE /FS)
    endif()

    add_test(
        NAME SplineNetworkAndWaterTests
        COMMAND KiteSplineNetworkAndWaterTests
    )
    set_tests_properties(SplineNetworkAndWaterTests PROPERTIES LABELS "plugins;spline;cpu;m34" TIMEOUT 120)

    add_test(
        NAME SplineNetworkAndWaterTests_GPU
        COMMAND KiteSplineNetworkAndWaterTests --gpu
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(SplineNetworkAndWaterTests_GPU PROPERTIES LABELS "plugins;spline;gpu;m34" TIMEOUT 180)

    add_executable(KiteWorldStreamingTests
        src/Test_WorldStreaming.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainerStream.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainHLOD.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
    )
    add_dependencies(KiteWorldStreamingTests
        KiteTestTerrainRuntimeDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteWorldStreamingTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
    )
    target_link_libraries(KiteWorldStreamingTests PRIVATE
        Kite::Engine
        Kite::Cooker
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteWorldStreamingTests PRIVATE
        KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteWorldStreamingTests)
    endif()
    add_custom_command(TARGET KiteWorldStreamingTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteWorldStreamingTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteWorldStreamingTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteWorldStreamingTests PRIVATE /FS)
    endif()

    add_test(
        NAME WorldStreamingTests
        COMMAND KiteWorldStreamingTests
    )
    set_tests_properties(WorldStreamingTests PROPERTIES LABELS "plugins;terrain;cpu;m34" TIMEOUT 180)

    add_test(
        NAME WorldStreamingTests_GPU
        COMMAND KiteWorldStreamingTests --gpu
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(WorldStreamingTests_GPU PROPERTIES LABELS "plugins;terrain;gpu;m34" TIMEOUT 180)

    add_executable(KiteM43WorldPartitionAndGridTests
        src/Test_M43WorldPartitionAndGrid.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainWorldGrid.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainStreamPager.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainMaterialAssetSync.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainMaterialSync.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainerStream.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainHLOD.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
    )
    add_dependencies(KiteM43WorldPartitionAndGridTests
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteM43WorldPartitionAndGridTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
    )
    target_link_libraries(KiteM43WorldPartitionAndGridTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM43WorldPartitionAndGridTests)
    endif()
    add_custom_command(TARGET KiteM43WorldPartitionAndGridTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteM43WorldPartitionAndGridTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteM43WorldPartitionAndGridTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteM43WorldPartitionAndGridTests PRIVATE /FS)
    endif()

    add_test(
        NAME M43WorldPartitionAndGridTests
        COMMAND KiteM43WorldPartitionAndGridTests
    )
    set_tests_properties(M43WorldPartitionAndGridTests PROPERTIES LABELS "plugins;terrain;world;cpu;m43" TIMEOUT 90)

    add_executable(KiteM43TerrainStreamingAndLayerTests
        src/Test_M43TerrainStreamingAndLayer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainWorldGrid.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainStreamPager.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainMaterialAssetSync.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainMaterialSync.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainMeshBuilder.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainerStream.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainHLOD.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainQuery.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainPhysics.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainErosion.cpp
    )
    add_dependencies(KiteM43TerrainStreamingAndLayerTests
        KiteTestTerrainRuntimeDll
        KiteTestTerrainEditorDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteM43TerrainStreamingAndLayerTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
    )
    target_link_libraries(KiteM43TerrainStreamingAndLayerTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteM43TerrainStreamingAndLayerTests PRIVATE
        KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
        KITE_TEST_TERRAIN_EDITOR_DLL_PATH="$<TARGET_FILE:KiteTestTerrainEditorDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM43TerrainStreamingAndLayerTests)
    endif()
    add_custom_command(TARGET KiteM43TerrainStreamingAndLayerTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteM43TerrainStreamingAndLayerTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteM43TerrainStreamingAndLayerTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteM43TerrainStreamingAndLayerTests PRIVATE /FS)
    endif()

    add_test(
        NAME M43TerrainStreamingAndLayerTests
        COMMAND KiteM43TerrainStreamingAndLayerTests
    )
    set_tests_properties(M43TerrainStreamingAndLayerTests PROPERTIES LABELS "plugins;terrain;cpu;m43" TIMEOUT 90)

    add_test(
        NAME M43TerrainStreamingAndLayerTests_GPU
        COMMAND KiteM43TerrainStreamingAndLayerTests --gpu
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(M43TerrainStreamingAndLayerTests_GPU PROPERTIES LABELS "plugins;terrain;gpu;m43" TIMEOUT 180)

    add_executable(KiteM43TerrainAuthoringAndSplineCarveTests
        src/Test_M43TerrainAuthoringAndSplineCarve.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
    )
    add_dependencies(KiteM43TerrainAuthoringAndSplineCarveTests
        KiteTestTerrainRuntimeDll
        KiteTestTerrainEditorDll
        KiteTestSplineRuntimeDll
        KiteTestFoliageRuntimeDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteM43TerrainAuthoringAndSplineCarveTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Editor/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/include"
    )
    target_link_libraries(KiteM43TerrainAuthoringAndSplineCarveTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteM43TerrainAuthoringAndSplineCarveTests PRIVATE
        KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
        KITE_TEST_TERRAIN_EDITOR_DLL_PATH="$<TARGET_FILE:KiteTestTerrainEditorDll>"
        KITE_TEST_SPLINE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestSplineRuntimeDll>"
        KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestFoliageRuntimeDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM43TerrainAuthoringAndSplineCarveTests)
    endif()
    add_custom_command(TARGET KiteM43TerrainAuthoringAndSplineCarveTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteM43TerrainAuthoringAndSplineCarveTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteM43TerrainAuthoringAndSplineCarveTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteM43TerrainAuthoringAndSplineCarveTests PRIVATE /FS)
    endif()

    add_test(
        NAME M43TerrainAuthoringAndSplineCarveTests
        COMMAND KiteM43TerrainAuthoringAndSplineCarveTests
    )
    set_tests_properties(M43TerrainAuthoringAndSplineCarveTests PROPERTIES LABELS "plugins;terrain;spline;foliage;cpu;m43" TIMEOUT 90)

    add_executable(KiteM43InfiniteOpenWorldCPUTests
        src/Test_M43InfiniteOpenWorldCPUTests.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainerStream.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainHLOD.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainWorldGrid.cpp
    )
    add_dependencies(KiteM43InfiniteOpenWorldCPUTests
        KiteTestTerrainRuntimeDll
        KiteTestSplineRuntimeDll
        KiteTestFoliageRuntimeDll
        KiteRuntimeHost
    )
    target_include_directories(KiteM43InfiniteOpenWorldCPUTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/include"
    )
    target_link_libraries(KiteM43InfiniteOpenWorldCPUTests PRIVATE
        Kite::Engine
        Kite::Cooker
        Kite::PluginServices
        Kite::RuntimeHost
    )
    target_compile_definitions(KiteM43InfiniteOpenWorldCPUTests PRIVATE
        KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
        KITE_TEST_SPLINE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestSplineRuntimeDll>"
        KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestFoliageRuntimeDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM43InfiniteOpenWorldCPUTests)
    endif()
    add_custom_command(TARGET KiteM43InfiniteOpenWorldCPUTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteM43InfiniteOpenWorldCPUTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteM43InfiniteOpenWorldCPUTests PRIVATE /FS)
    endif()

    add_test(
        NAME M43InfiniteOpenWorldCPUTests
        COMMAND KiteM43InfiniteOpenWorldCPUTests
    )
    set_tests_properties(M43InfiniteOpenWorldCPUTests PROPERTIES LABELS "plugins;terrain;spline;foliage;world;cooker;cpu;m43" TIMEOUT 120)

    add_executable(KiteFoliageSDKTests
        src/Test_FoliageSDK.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliagePersistence.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageVolumeDsl.cpp
    )
    add_dependencies(KiteFoliageSDKTests
        KiteTestFoliageRuntimeDll
        KiteTestFoliageEditorDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteFoliageSDKTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/include"
    )
    target_link_libraries(KiteFoliageSDKTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteFoliageSDKTests PRIVATE
        KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestFoliageRuntimeDll>"
        KITE_TEST_FOLIAGE_EDITOR_DLL_PATH="$<TARGET_FILE:KiteTestFoliageEditorDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteFoliageSDKTests)
    endif()
    add_custom_command(TARGET KiteFoliageSDKTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteFoliageSDKTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteFoliageSDKTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteFoliageSDKTests PRIVATE /FS)
    endif()

    add_test(
        NAME FoliageSDKTests
        COMMAND KiteFoliageSDKTests
    )
    set_tests_properties(FoliageSDKTests PROPERTIES LABELS "plugins;foliage;cpu;m35" TIMEOUT 120)

    add_test(
        NAME FoliageSDKTests_GPU
        COMMAND KiteFoliageSDKTests --gpu
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(FoliageSDKTests_GPU PROPERTIES LABELS "plugins;foliage;gpu;m35" TIMEOUT 180)

    add_executable(KiteFoliageScatterTests
        src/Test_FoliageScatter.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliagePersistence.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageVolumeDsl.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageScatterEngine.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageProceduralGrass.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageCellManager.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Editor/src/FoliageBrushes.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Editor/src/FoliageSelection.cpp
    )
    add_dependencies(KiteFoliageScatterTests
        KiteTestFoliageRuntimeDll
        KiteTestFoliageEditorDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteFoliageScatterTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Editor/include"
    )
    target_link_libraries(KiteFoliageScatterTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteFoliageScatterTests PRIVATE
        KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestFoliageRuntimeDll>"
        KITE_TEST_FOLIAGE_EDITOR_DLL_PATH="$<TARGET_FILE:KiteTestFoliageEditorDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteFoliageScatterTests)
    endif()
    add_custom_command(TARGET KiteFoliageScatterTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteFoliageScatterTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteFoliageScatterTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteFoliageScatterTests PRIVATE /FS)
    endif()

    add_test(
        NAME FoliageScatterTests
        COMMAND KiteFoliageScatterTests
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(FoliageScatterTests PROPERTIES LABELS "plugins;foliage;cpu;m35" TIMEOUT 120)

    add_executable(KiteFoliageRenderingTests
        src/Test_FoliageRendering.cpp
    )
    target_link_libraries(KiteFoliageRenderingTests PRIVATE
        Kite::Engine
        Kite::Cooker
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteFoliageRenderingTests)
    endif()
    if(MSVC)
        target_compile_options(KiteFoliageRenderingTests PRIVATE /FS)
    endif()

    add_test(
        NAME FoliageRenderingTests
        COMMAND KiteFoliageRenderingTests
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(FoliageRenderingTests PROPERTIES LABELS "plugins;foliage;cpu;m35" TIMEOUT 120)

    add_test(
        NAME FoliageRenderingTests_GPU
        COMMAND KiteFoliageRenderingTests --gpu
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(FoliageRenderingTests_GPU PROPERTIES LABELS "plugins;foliage;gpu;m35" TIMEOUT 180)

    add_executable(KiteFoliagePhysicsAndInteractionTests
        src/Test_FoliagePhysicsAndInteraction.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliagePersistence.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageVolumeDsl.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliagePhysicsPool.cpp
    )
    add_dependencies(KiteFoliagePhysicsAndInteractionTests
        KiteTestFoliageRuntimeDll
        KiteRuntimeHost
    )
    target_include_directories(KiteFoliagePhysicsAndInteractionTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/include"
    )
    target_link_libraries(KiteFoliagePhysicsAndInteractionTests PRIVATE
        Kite::Engine
        Kite::Cooker
        Kite::PluginServices
        Kite::RuntimeHost
    )
    target_compile_definitions(KiteFoliagePhysicsAndInteractionTests PRIVATE
        KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestFoliageRuntimeDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteFoliagePhysicsAndInteractionTests)
    endif()
    add_custom_command(TARGET KiteFoliagePhysicsAndInteractionTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteFoliagePhysicsAndInteractionTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteFoliagePhysicsAndInteractionTests PRIVATE /FS)
    endif()

    add_test(
        NAME FoliagePhysicsAndInteractionTests
        COMMAND KiteFoliagePhysicsAndInteractionTests
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(FoliagePhysicsAndInteractionTests PROPERTIES LABELS "plugins;foliage;cpu;m35" TIMEOUT 120)

    add_executable(KiteM45FoliagePersistenceAndBrushesTests
        src/Test_M45FoliagePersistenceAndBrushes.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliagePersistence.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageVolumeDsl.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageScatterEngine.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageProceduralGrass.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Editor/src/FoliageBrushes.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Editor/src/FoliageSelection.cpp
    )
    add_dependencies(KiteM45FoliagePersistenceAndBrushesTests
        KiteTestFoliageRuntimeDll
        KiteTestFoliageEditorDll
        KiteRuntimeHost
        KiteEditorHost
    )
    target_include_directories(KiteM45FoliagePersistenceAndBrushesTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/include"
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Editor/include"
    )
    target_link_libraries(KiteM45FoliagePersistenceAndBrushesTests PRIVATE
        Kite::Engine
        Kite::Cooker
        Kite::PluginServices
        Kite::RuntimeHost
        Kite::EditorHost
    )
    target_compile_definitions(KiteM45FoliagePersistenceAndBrushesTests PRIVATE
        KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestFoliageRuntimeDll>"
        KITE_TEST_FOLIAGE_EDITOR_DLL_PATH="$<TARGET_FILE:KiteTestFoliageEditorDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM45FoliagePersistenceAndBrushesTests)
    endif()
    add_custom_command(TARGET KiteM45FoliagePersistenceAndBrushesTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteM45FoliagePersistenceAndBrushesTests>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteEditorHost>"
            "$<TARGET_FILE_DIR:KiteM45FoliagePersistenceAndBrushesTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteM45FoliagePersistenceAndBrushesTests PRIVATE /FS)
    endif()

    add_test(
        NAME M45FoliagePersistenceAndBrushesTests
        COMMAND KiteM45FoliagePersistenceAndBrushesTests
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(M45FoliagePersistenceAndBrushesTests PROPERTIES LABELS "plugins;foliage;cpu;m45" TIMEOUT 120)

    add_executable(KiteM45FoliageProceduralGrassAndStreamingTests
        src/Test_M45FoliageProceduralGrassAndStreaming.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliagePersistence.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageVolumeDsl.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageScatterEngine.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageProceduralGrass.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageCellManager.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliagePhysicsPool.cpp
    )
    add_dependencies(KiteM45FoliageProceduralGrassAndStreamingTests
        KiteTestFoliageRuntimeDll
        KiteRuntimeHost
    )
    target_include_directories(KiteM45FoliageProceduralGrassAndStreamingTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/include"
    )
    target_link_libraries(KiteM45FoliageProceduralGrassAndStreamingTests PRIVATE
        Kite::Engine
        Kite::Cooker
        Kite::PluginServices
        Kite::RuntimeHost
    )
    target_compile_definitions(KiteM45FoliageProceduralGrassAndStreamingTests PRIVATE
        KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestFoliageRuntimeDll>"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM45FoliageProceduralGrassAndStreamingTests)
    endif()
    add_custom_command(TARGET KiteM45FoliageProceduralGrassAndStreamingTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteM45FoliageProceduralGrassAndStreamingTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteM45FoliageProceduralGrassAndStreamingTests PRIVATE /FS)
    endif()

    add_test(
        NAME M45FoliageProceduralGrassAndStreamingTests
        COMMAND KiteM45FoliageProceduralGrassAndStreamingTests
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(M45FoliageProceduralGrassAndStreamingTests PROPERTIES LABELS "plugins;foliage;cpu;m45" TIMEOUT 120)

    add_executable(KiteM45Foliage2ScorecardTests
        src/Test_M45Foliage2Scorecard.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageContainer.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliagePersistence.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageVolumeDsl.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageScatterEngine.cpp
        ${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/src/FoliageProceduralGrass.cpp
    )
    add_dependencies(KiteM45Foliage2ScorecardTests
        KiteRuntimeHost
    )
    target_include_directories(KiteM45Foliage2ScorecardTests PRIVATE
        "${CMAKE_SOURCE_DIR}/Plugins/Foliage/Runtime/include"
    )
    target_link_libraries(KiteM45Foliage2ScorecardTests PRIVATE
        Kite::Engine
        Kite::Cooker
        Kite::PluginServices
        Kite::RuntimeHost
    )
    target_compile_definitions(KiteM45Foliage2ScorecardTests PRIVATE
        KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM45Foliage2ScorecardTests WITH_DXC)
    endif()
    add_custom_command(TARGET KiteM45Foliage2ScorecardTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:KiteRuntimeHost>"
            "$<TARGET_FILE_DIR:KiteM45Foliage2ScorecardTests>"
        VERBATIM
    )
    if(MSVC)
        target_compile_options(KiteM45Foliage2ScorecardTests PRIVATE /FS)
    endif()

    add_test(
        NAME M45Foliage2ScorecardTests
        COMMAND KiteM45Foliage2ScorecardTests --cpu-only
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(M45Foliage2ScorecardTests PROPERTIES LABELS "foliage;scorecard;cpu;m45" TIMEOUT 120)

    add_test(
        NAME M45Foliage2ScorecardTests_D3D12
        COMMAND KiteM45Foliage2ScorecardTests --gpu --backend d3d12
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(M45Foliage2ScorecardTests_D3D12 PROPERTIES LABELS "foliage;scorecard;gpu;d3d12;m45;validation" TIMEOUT 300)

    add_test(
        NAME M45Foliage2ScorecardTests_Vulkan
        COMMAND KiteM45Foliage2ScorecardTests --gpu --backend vulkan
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(M45Foliage2ScorecardTests_Vulkan PROPERTIES LABELS "foliage;scorecard;gpu;vulkan;m45;validation" TIMEOUT 300)
endif()

add_executable(KiteM45FoliageGPUInstancingTests
    src/Test_M45FoliageGPUInstancing.cpp
)
target_link_libraries(KiteM45FoliageGPUInstancingTests PRIVATE Kite::Engine)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM45FoliageGPUInstancingTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM45FoliageGPUInstancingTests PRIVATE /FS)
endif()

add_test(
    NAME M45FoliageGPUInstancingTests
    COMMAND KiteM45FoliageGPUInstancingTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M45FoliageGPUInstancingTests PROPERTIES LABELS "foliage;gpu_instancing;cpu;m45" TIMEOUT 120)

add_test(
    NAME M45FoliageGPUInstancingTests_D3D12
    COMMAND KiteM45FoliageGPUInstancingTests --gpu --backend d3d12
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M45FoliageGPUInstancingTests_D3D12 PROPERTIES LABELS "foliage;gpu_instancing;gpu;d3d12;m45;validation" TIMEOUT 180)

add_test(
    NAME M45FoliageGPUInstancingTests_Vulkan
    COMMAND KiteM45FoliageGPUInstancingTests --gpu --backend vulkan
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M45FoliageGPUInstancingTests_Vulkan PROPERTIES LABELS "foliage;gpu_instancing;gpu;vulkan;m45;validation" TIMEOUT 180)

if(KITE_BUILD_EDITOR)
    add_executable(KiteM40EditorIconRasterTests
        src/Test_M40EditorIconRaster.cpp
    )
    target_link_libraries(KiteM40EditorIconRasterTests PRIVATE
        Kite::EditorUI
    )
    target_compile_definitions(KiteM40EditorIconRasterTests PRIVATE
        KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM40EditorIconRasterTests)
    endif()
    if(MSVC)
        target_compile_options(KiteM40EditorIconRasterTests PRIVATE /FS)
    endif()

    add_test(
        NAME KiteM40EditorIconRasterTests
        COMMAND KiteM40EditorIconRasterTests
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(KiteM40EditorIconRasterTests PROPERTIES LABELS "editor-ui;cpu;m40" TIMEOUT 60)

    add_executable(KitePerformanceOverlayTests
        src/Test_PerformanceOverlay.cpp
    )
    target_link_libraries(KitePerformanceOverlayTests PRIVATE
        Kite::EditorUI
        Kite::Engine
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KitePerformanceOverlayTests)
    endif()
    if(MSVC)
        target_compile_options(KitePerformanceOverlayTests PRIVATE /FS)
    endif()
    add_test(
        NAME KitePerformanceOverlayTests
        COMMAND KitePerformanceOverlayTests
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(KitePerformanceOverlayTests PROPERTIES LABELS "editor-ui;diagnostics;cpu" TIMEOUT 60)

    add_executable(KiteM41PluginPanelContractTests
        src/Test_M41PluginPanelContract.cpp
    )
    target_link_libraries(KiteM41PluginPanelContractTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM41PluginPanelContractTests)
        add_custom_command(TARGET KiteM41PluginPanelContractTests POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:KiteRuntimeHost>"
                "$<TARGET_FILE_DIR:KiteM41PluginPanelContractTests>"
            VERBATIM
        )
    endif()
    if(MSVC)
        target_compile_options(KiteM41PluginPanelContractTests PRIVATE /FS)
    endif()

    add_test(
        NAME KiteM41PluginPanelContractTests
        COMMAND KiteM41PluginPanelContractTests
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(KiteM41PluginPanelContractTests PROPERTIES LABELS "m41;plugins;editor-ui;cpu" TIMEOUT 60)

    add_executable(KiteM41ActivityRailLifecycleTests
        src/Test_M41ActivityRailLifecycle.cpp
    )
    target_link_libraries(KiteM41ActivityRailLifecycleTests PRIVATE
        Kite::Engine
        Kite::PluginServices
        Kite::RuntimeHost
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM41ActivityRailLifecycleTests)
        add_custom_command(TARGET KiteM41ActivityRailLifecycleTests POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:KiteRuntimeHost>"
                "$<TARGET_FILE_DIR:KiteM41ActivityRailLifecycleTests>"
            VERBATIM
        )
    endif()
    if(MSVC)
        target_compile_options(KiteM41ActivityRailLifecycleTests PRIVATE /FS)
    endif()

    add_test(
        NAME KiteM41ActivityRailLifecycleTests
        COMMAND KiteM41ActivityRailLifecycleTests
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(KiteM41ActivityRailLifecycleTests PROPERTIES LABELS "m41;plugins;editor-ui;cpu" TIMEOUT 60)

    add_executable(KiteInspectorTransactionScopingTests
        src/Test_InspectorTransactionScoping.cpp
    )
    target_link_libraries(KiteInspectorTransactionScopingTests PRIVATE
        Kite::Engine
        Kite::EditorUI
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteInspectorTransactionScopingTests)
    endif()
    if(MSVC)
        target_compile_options(KiteInspectorTransactionScopingTests PRIVATE /FS)
    endif()

    add_test(
        NAME KiteInspectorTransactionScopingTests
        COMMAND KiteInspectorTransactionScopingTests
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(KiteInspectorTransactionScopingTests PROPERTIES LABELS "editor-ui;cpu" TIMEOUT 60)
endif()

add_executable(KiteM30ParityHelperTests
    src/Test_M30ParityHelper.cpp
)
target_include_directories(KiteM30ParityHelperTests PRIVATE
    "${CMAKE_SOURCE_DIR}/ThirdParty/glfw/deps"
)
if(MSVC)
    target_compile_options(KiteM30ParityHelperTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM30ParityHelperTests
    COMMAND KiteM30ParityHelperTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM30ParityHelperTests PROPERTIES LABELS "m30;parity;cpu" TIMEOUT 60)

add_executable(KiteM30BenchmarkTests
    src/Test_M30BenchmarkSuite.cpp
)
target_include_directories(KiteM30BenchmarkTests PRIVATE
    "${CMAKE_SOURCE_DIR}/ThirdParty/glfw/deps"
)
target_link_libraries(KiteM30BenchmarkTests PRIVATE Kite::Engine)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM30BenchmarkTests)
endif()
if(MSVC)
    target_compile_options(KiteM30BenchmarkTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM30BenchmarkTests
    COMMAND KiteM30BenchmarkTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM30BenchmarkTests PROPERTIES LABELS "m30;benchmark;gpu;validation" TIMEOUT 300)

add_executable(KiteM30OpenWorldTests
    src/Test_M30OpenWorldBenchmark.cpp
)
target_include_directories(KiteM30OpenWorldTests PRIVATE
    "${CMAKE_SOURCE_DIR}/ThirdParty/glfw/deps"
)
target_link_libraries(KiteM30OpenWorldTests PRIVATE Kite::Engine)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM30OpenWorldTests)
endif()
if(MSVC)
    target_compile_options(KiteM30OpenWorldTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM30OpenWorldTests
    COMMAND KiteM30OpenWorldTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM30OpenWorldTests PROPERTIES LABELS "m30;benchmark;openworld;gpu;validation" TIMEOUT 300)

add_executable(KiteM30ParityMatrixTests
    src/Test_M30ParityMatrix.cpp
)
target_include_directories(KiteM30ParityMatrixTests PRIVATE
    "${CMAKE_SOURCE_DIR}/ThirdParty/glfw/deps"
)
target_link_libraries(KiteM30ParityMatrixTests PRIVATE Kite::Engine)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM30ParityMatrixTests)
endif()
if(MSVC)
    target_compile_options(KiteM30ParityMatrixTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM30ParityMatrixTests
    COMMAND KiteM30ParityMatrixTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM30ParityMatrixTests PROPERTIES LABELS "m30;parity;gpu;validation" TIMEOUT 300)

add_executable(KiteM30ReliabilityTests
    src/Test_M30ReliabilityAndDeviceLoss.cpp
)
target_include_directories(KiteM30ReliabilityTests PRIVATE
    "${CMAKE_SOURCE_DIR}/ThirdParty/glfw/deps"
)
target_link_libraries(KiteM30ReliabilityTests PRIVATE Kite::Engine)
target_compile_definitions(KiteM30ReliabilityTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_EDITOR AND TARGET KiteEditorUI)
    target_link_libraries(KiteM30ReliabilityTests PRIVATE Kite::EditorUI)
    target_compile_definitions(KiteM30ReliabilityTests PRIVATE KITE_M30_HAS_EDITOR_UI=1)
endif()
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM30ReliabilityTests)
endif()
if(MSVC)
    target_compile_options(KiteM30ReliabilityTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM30ReliabilityTests
    COMMAND KiteM30ReliabilityTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM30ReliabilityTests PROPERTIES LABELS "m30;reliability;gpu;validation" TIMEOUT 600)

add_executable(KiteM30SoakTests
    src/Test_M30SoakTests.cpp
)
target_include_directories(KiteM30SoakTests PRIVATE
    "${CMAKE_SOURCE_DIR}/ThirdParty/glfw/deps"
)
target_link_libraries(KiteM30SoakTests PRIVATE Kite::Engine)
target_compile_definitions(KiteM30SoakTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM30SoakTests)
endif()
if(MSVC)
    target_compile_options(KiteM30SoakTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM30SoakTests
    COMMAND KiteM30SoakTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM30SoakTests PROPERTIES LABELS "m30;soak;gpu;validation" TIMEOUT 300)

add_executable(KiteM30QualityPresetTests
    src/Test_M30QualityPresetTests.cpp
)
target_link_libraries(KiteM30QualityPresetTests PRIVATE Kite::Engine)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM30QualityPresetTests)
endif()
if(MSVC)
    target_compile_options(KiteM30QualityPresetTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM30QualityPresetTests
    COMMAND KiteM30QualityPresetTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM30QualityPresetTests PROPERTIES LABELS "m30;cpu" TIMEOUT 120)

add_executable(KiteMaterialInstanceTests
    src/Test_MaterialInstance.cpp
)
target_link_libraries(KiteMaterialInstanceTests PRIVATE Kite::Engine)
if(KITE_BUILD_EDITOR AND TARGET KiteEditorUI)
    target_link_libraries(KiteMaterialInstanceTests PRIVATE Kite::EditorUI)
    target_compile_definitions(KiteMaterialInstanceTests PRIVATE KITE_HAS_EDITOR_UI=1)
endif()
target_compile_definitions(KiteMaterialInstanceTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteMaterialInstanceTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteMaterialInstanceTests PRIVATE /FS)
endif()
add_test(
    NAME KiteMaterialInstanceTests
    COMMAND KiteMaterialInstanceTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteMaterialInstanceTests PROPERTIES LABELS "m36;material;gpu" TIMEOUT 300)

add_executable(KiteMaterialFunctionsAndCutoutVisTests
    src/Test_MaterialFunctionsAndCutoutVis.cpp
)
target_link_libraries(KiteMaterialFunctionsAndCutoutVisTests PRIVATE Kite::Engine)
target_compile_definitions(KiteMaterialFunctionsAndCutoutVisTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
kite_stage_runtime_dlls(KiteMaterialFunctionsAndCutoutVisTests WITH_DXC)
if(MSVC)
    target_compile_options(KiteMaterialFunctionsAndCutoutVisTests PRIVATE /FS)
endif()
add_test(
    NAME KiteMaterialFunctionsAndCutoutVisTests
    COMMAND KiteMaterialFunctionsAndCutoutVisTests
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
set_tests_properties(KiteMaterialFunctionsAndCutoutVisTests PROPERTIES LABELS "m36;material;gpu" TIMEOUT 300)

add_executable(KiteMaterialGraphNodesTests
    src/Test_MaterialGraphNodes.cpp
)
target_link_libraries(KiteMaterialGraphNodesTests PRIVATE Kite::Engine)
target_compile_definitions(KiteMaterialGraphNodesTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
kite_stage_runtime_dlls(KiteMaterialGraphNodesTests WITH_DXC)
if(MSVC)
    target_compile_options(KiteMaterialGraphNodesTests PRIVATE /FS)
endif()
add_test(
    NAME KiteMaterialGraphNodesTests
    COMMAND KiteMaterialGraphNodesTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteMaterialGraphNodesTests PROPERTIES LABELS "m36;material;cpu" TIMEOUT 180)

add_executable(KiteTextureStreamingAndMaterial2Tests
    src/Test_TextureStreamingAndMaterial2.cpp
)
target_link_libraries(KiteTextureStreamingAndMaterial2Tests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteTextureStreamingAndMaterial2Tests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteTextureStreamingAndMaterial2Tests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteTextureStreamingAndMaterial2Tests PRIVATE /FS)
endif()
add_test(
    NAME KiteTextureStreamingAndMaterial2Tests
    COMMAND KiteTextureStreamingAndMaterial2Tests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteTextureStreamingAndMaterial2Tests PROPERTIES LABELS "m36;material;gpu" TIMEOUT 300)

add_executable(KiteM36BVSMAndVulkanPerfTests
    src/Test_M36BVSMAndVulkanPerf.cpp
)
target_link_libraries(KiteM36BVSMAndVulkanPerfTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM36BVSMAndVulkanPerfTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM36BVSMAndVulkanPerfTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM36BVSMAndVulkanPerfTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM36BVSMAndVulkanPerfTests
    COMMAND KiteM36BVSMAndVulkanPerfTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM36BVSMAndVulkanPerfTests PROPERTIES LABELS "m36b;gpu" TIMEOUT 300)

add_executable(KiteReversedZPrecisionTests
    src/Test_ReversedZPrecision.cpp
)
target_link_libraries(KiteReversedZPrecisionTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteReversedZPrecisionTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteReversedZPrecisionTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteReversedZPrecisionTests PRIVATE /FS)
endif()
add_test(
    NAME KiteReversedZPrecisionTests
    COMMAND KiteReversedZPrecisionTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteReversedZPrecisionTests PROPERTIES LABELS "m36b;gpu;validation" TIMEOUT 300)

add_executable(KiteM36BBlackboardAndZeroAllocTests
    src/Test_M36BBlackboardAndZeroAlloc.cpp
)
target_link_libraries(KiteM36BBlackboardAndZeroAllocTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM36BBlackboardAndZeroAllocTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM36BBlackboardAndZeroAllocTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM36BBlackboardAndZeroAllocTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM36BBlackboardAndZeroAllocTests
    COMMAND KiteM36BBlackboardAndZeroAllocTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM36BBlackboardAndZeroAllocTests PROPERTIES LABELS "m36b;gpu;validation" TIMEOUT 300)

add_executable(KitePhysicalAtmosphereAndCloudsTests
    src/Test_PhysicalAtmosphereAndClouds.cpp
)
target_link_libraries(KitePhysicalAtmosphereAndCloudsTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KitePhysicalAtmosphereAndCloudsTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KitePhysicalAtmosphereAndCloudsTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KitePhysicalAtmosphereAndCloudsTests PRIVATE /FS)
endif()
add_test(
    NAME KitePhysicalAtmosphereAndCloudsTests
    COMMAND KitePhysicalAtmosphereAndCloudsTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KitePhysicalAtmosphereAndCloudsTests PROPERTIES LABELS "m37;gpu;validation" TIMEOUT 300)

add_executable(KiteMultiCascadeDDGITests
    src/Test_MultiCascadeDDGI.cpp
)
target_link_libraries(KiteMultiCascadeDDGITests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteMultiCascadeDDGITests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteMultiCascadeDDGITests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteMultiCascadeDDGITests PRIVATE /FS)
endif()
add_test(
    NAME KiteMultiCascadeDDGITests
    COMMAND KiteMultiCascadeDDGITests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteMultiCascadeDDGITests PROPERTIES LABELS "m37;gpu;validation" TIMEOUT 300)

add_executable(KiteIESCookiesAndLightChannelsTests
    src/Test_IESCookiesAndLightChannels.cpp
)
target_link_libraries(KiteIESCookiesAndLightChannelsTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteIESCookiesAndLightChannelsTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteIESCookiesAndLightChannelsTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteIESCookiesAndLightChannelsTests PRIVATE /FS)
endif()
add_test(
    NAME KiteIESCookiesAndLightChannelsTests
    COMMAND KiteIESCookiesAndLightChannelsTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteIESCookiesAndLightChannelsTests PROPERTIES LABELS "m37;lighting;gpu;validation" TIMEOUT 300)

add_executable(KiteAreaShadowSSRAndLightingControlsTests
    src/Test_AreaShadowSSRAndLightingControls.cpp
)
target_link_libraries(KiteAreaShadowSSRAndLightingControlsTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteAreaShadowSSRAndLightingControlsTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteAreaShadowSSRAndLightingControlsTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteAreaShadowSSRAndLightingControlsTests PRIVATE /FS)
endif()
add_test(
    NAME KiteAreaShadowSSRAndLightingControlsTests
    COMMAND KiteAreaShadowSSRAndLightingControlsTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteAreaShadowSSRAndLightingControlsTests PROPERTIES LABELS "m37;lighting;gpu;validation" TIMEOUT 300)

add_executable(KiteM44LiveVPAGAndLWCTests
    src/Test_M44LiveVPAGAndLWC.cpp
)
target_link_libraries(KiteM44LiveVPAGAndLWCTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM44LiveVPAGAndLWCTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM44LiveVPAGAndLWCTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM44LiveVPAGAndLWCTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM44LiveVPAGAndLWCTests
    COMMAND KiteM44LiveVPAGAndLWCTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM44LiveVPAGAndLWCTests PROPERTIES LABELS "m44;nanite;lwc;cpu" TIMEOUT 120)
add_test(
    NAME KiteM44LiveVPAGAndLWCTests_GPU
    COMMAND KiteM44LiveVPAGAndLWCTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM44LiveVPAGAndLWCTests_GPU PROPERTIES LABELS "m44;nanite;lwc;gpu" TIMEOUT 180)

add_executable(KiteM44NaniteLandscapeTests
    src/Test_M44NaniteLandscape.cpp
)
target_link_libraries(KiteM44NaniteLandscapeTests PRIVATE
    Kite::Engine
    Kite::Cooker
    Kite::PluginServices
    Kite::RuntimeHost
)
target_compile_definitions(KiteM44NaniteLandscapeTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM44NaniteLandscapeTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM44NaniteLandscapeTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM44NaniteLandscapeTests
    COMMAND KiteM44NaniteLandscapeTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM44NaniteLandscapeTests PROPERTIES LABELS "m44;nanite;terrain;cpu" TIMEOUT 120)
add_test(
    NAME KiteM44NaniteLandscapeTests_GPU
    COMMAND KiteM44NaniteLandscapeTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM44NaniteLandscapeTests_GPU PROPERTIES LABELS "m44;nanite;terrain;gpu" TIMEOUT 180)
set_tests_properties(KiteM44LiveVPAGAndLWCTests_GPU PROPERTIES LABELS "m44;nanite;lwc;gpu;validation" TIMEOUT 300)

add_executable(KiteM44NaniteFoliageAndSplineTests
    src/Test_M44NaniteFoliageAndSpline.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineCurve.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/src/SplineMeshDeformer.cpp
)
target_include_directories(KiteM44NaniteFoliageAndSplineTests PRIVATE
    "${CMAKE_SOURCE_DIR}/Plugins/Spline/Runtime/include"
)
target_link_libraries(KiteM44NaniteFoliageAndSplineTests PRIVATE
    Kite::Engine
    Kite::Cooker
    Kite::PluginServices
    Kite::RuntimeHost
)
target_compile_definitions(KiteM44NaniteFoliageAndSplineTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM44NaniteFoliageAndSplineTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM44NaniteFoliageAndSplineTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM44NaniteFoliageAndSplineTests
    COMMAND KiteM44NaniteFoliageAndSplineTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM44NaniteFoliageAndSplineTests PROPERTIES LABELS "m44;nanite;foliage;spline;cpu" TIMEOUT 120)
add_test(
    NAME KiteM44NaniteFoliageAndSplineTests_GPU
    COMMAND KiteM44NaniteFoliageAndSplineTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM44NaniteFoliageAndSplineTests_GPU PROPERTIES LABELS "m44;nanite;foliage;spline;gpu;validation" TIMEOUT 300)

add_executable(KiteM44Nanite2ScorecardTests
    src/Test_M44Nanite2Scorecard.cpp
)
target_link_libraries(KiteM44Nanite2ScorecardTests PRIVATE
    Kite::Engine
    Kite::Cooker
    Kite::PluginServices
    Kite::RuntimeHost
)
target_compile_definitions(KiteM44Nanite2ScorecardTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM44Nanite2ScorecardTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM44Nanite2ScorecardTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM44Nanite2ScorecardTests
    COMMAND KiteM44Nanite2ScorecardTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM44Nanite2ScorecardTests PROPERTIES LABELS "m44;nanite;scorecard;cpu" TIMEOUT 120)
add_test(
    NAME KiteM44Nanite2ScorecardTests_GPU
    COMMAND KiteM44Nanite2ScorecardTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM44Nanite2ScorecardTests_GPU PROPERTIES LABELS "m44;nanite;scorecard;gpu;validation" TIMEOUT 300)

add_executable(KiteCinemaColorAndPostProcessTests
    src/Test_CinemaColorAndPostProcess.cpp
)
target_link_libraries(KiteCinemaColorAndPostProcessTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteCinemaColorAndPostProcessTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteCinemaColorAndPostProcessTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteCinemaColorAndPostProcessTests PRIVATE /FS)
endif()
add_test(
    NAME KiteCinemaColorAndPostProcessTests
    COMMAND KiteCinemaColorAndPostProcessTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteCinemaColorAndPostProcessTests PROPERTIES LABELS "m37;postprocess;gpu;validation" TIMEOUT 300)

add_executable(KiteM37BVisDeferredBinningTests
    src/Test_M37BVisDeferredBinning.cpp
)
target_link_libraries(KiteM37BVisDeferredBinningTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM37BVisDeferredBinningTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM37BVisDeferredBinningTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM37BVisDeferredBinningTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM37BVisDeferredBinningTests
    COMMAND KiteM37BVisDeferredBinningTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM37BVisDeferredBinningTests PROPERTIES LABELS "m37b;visbuffer;lighting;gpu;validation" TIMEOUT 300)

add_executable(KiteM37BLiveRenderWorkerTests
    src/Test_M37BLiveRenderWorker.cpp
)
target_include_directories(KiteM37BLiveRenderWorkerTests PRIVATE
    "${CMAKE_SOURCE_DIR}/ThirdParty/glfw/deps"
)
target_link_libraries(KiteM37BLiveRenderWorkerTests PRIVATE Kite::Engine)
target_compile_definitions(KiteM37BLiveRenderWorkerTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_EDITOR AND TARGET KiteEditorUI)
    target_link_libraries(KiteM37BLiveRenderWorkerTests PRIVATE Kite::EditorUI)
    target_compile_definitions(KiteM37BLiveRenderWorkerTests PRIVATE KITE_M37B_HAS_EDITOR_UI=1)
endif()
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM37BLiveRenderWorkerTests)
endif()
if(MSVC)
    target_compile_options(KiteM37BLiveRenderWorkerTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM37BLiveRenderWorkerTests
    COMMAND KiteM37BLiveRenderWorkerTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM37BLiveRenderWorkerTests PROPERTIES LABELS "m37b;concurrency;gpu;validation" TIMEOUT 600)

add_executable(KiteM38MorphTargetsTests
    src/Test_M38MorphTargets.cpp
)
target_link_libraries(KiteM38MorphTargetsTests PRIVATE Kite::Engine)
target_compile_definitions(KiteM38MorphTargetsTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM38MorphTargetsTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM38MorphTargetsTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM38MorphTargetsTests
    COMMAND KiteM38MorphTargetsTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM38MorphTargetsTests PROPERTIES LABELS "m38;animation;morph;cpu" TIMEOUT 120)
add_test(
    NAME KiteM38MorphTargetsTests_GPU
    COMMAND KiteM38MorphTargetsTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM38MorphTargetsTests_GPU PROPERTIES LABELS "m38;animation;morph;gpu;validation" TIMEOUT 300)

add_executable(KiteM38ProceduralIKAndSpringsTests
    src/Test_M38ProceduralIKAndSprings.cpp
)
target_link_libraries(KiteM38ProceduralIKAndSpringsTests PRIVATE Kite::Engine)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM38ProceduralIKAndSpringsTests)
endif()
if(MSVC)
    target_compile_options(KiteM38ProceduralIKAndSpringsTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM38ProceduralIKAndSpringsTests
    COMMAND KiteM38ProceduralIKAndSpringsTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM38ProceduralIKAndSpringsTests PROPERTIES LABELS "m38;animation;ik;spring;cpu" TIMEOUT 120)

add_executable(KiteM38DQSAndLocomotionWarpingTests
    src/Test_M38DQSAndLocomotionWarping.cpp
)
target_link_libraries(KiteM38DQSAndLocomotionWarpingTests PRIVATE Kite::Engine)
target_compile_definitions(KiteM38DQSAndLocomotionWarpingTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM38DQSAndLocomotionWarpingTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM38DQSAndLocomotionWarpingTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM38DQSAndLocomotionWarpingTests
    COMMAND KiteM38DQSAndLocomotionWarpingTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM38DQSAndLocomotionWarpingTests PROPERTIES LABELS "m38;animation;dqs;warping;cpu" TIMEOUT 120)
add_test(
    NAME KiteM38DQSAndLocomotionWarpingTests_GPU
    COMMAND KiteM38DQSAndLocomotionWarpingTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM38DQSAndLocomotionWarpingTests_GPU PROPERTIES LABELS "m38;animation;dqs;warping;gpu;validation" TIMEOUT 300)

add_executable(KiteM38RuntimeRetargetAndMotionMatchTests
    src/Test_M38RuntimeRetargetAndMotionMatch.cpp
)
target_link_libraries(KiteM38RuntimeRetargetAndMotionMatchTests PRIVATE Kite::Engine Kite::Cooker)
if(KITE_BUILD_EDITOR AND TARGET KiteEditorUI)
    target_link_libraries(KiteM38RuntimeRetargetAndMotionMatchTests PRIVATE Kite::EditorUI)
    target_compile_definitions(KiteM38RuntimeRetargetAndMotionMatchTests PRIVATE KITE_TEST_HAS_EDITOR_UI=1)
endif()
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM38RuntimeRetargetAndMotionMatchTests)
endif()
if(MSVC)
    target_compile_options(KiteM38RuntimeRetargetAndMotionMatchTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM38RuntimeRetargetAndMotionMatchTests
    COMMAND KiteM38RuntimeRetargetAndMotionMatchTests --frames 30 --actors 500
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM38RuntimeRetargetAndMotionMatchTests PROPERTIES LABELS "m38;animation;retarget;motionmatch;cpu" TIMEOUT 180)

add_executable(KiteGeometrySurfaceSteadyStateTests
    src/Test_GeometrySurfaceSteadyState.cpp
)
target_link_libraries(KiteGeometrySurfaceSteadyStateTests PRIVATE Kite::Engine)
target_compile_definitions(KiteGeometrySurfaceSteadyStateTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteGeometrySurfaceSteadyStateTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteGeometrySurfaceSteadyStateTests PRIVATE /FS)
endif()
add_test(
    NAME KiteGeometrySurfaceSteadyStateTests
    COMMAND KiteGeometrySurfaceSteadyStateTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteGeometrySurfaceSteadyStateTests PROPERTIES LABELS "render;gpu;validation" TIMEOUT 300)

add_executable(KiteM46AtmosphereBugfixParityTests
    src/Test_M46AtmosphereBugfixParity.cpp
)
target_link_libraries(KiteM46AtmosphereBugfixParityTests PRIVATE Kite::Engine)
if(WIN32)
    target_link_libraries(KiteM46AtmosphereBugfixParityTests PRIVATE d3d12)
endif()
target_compile_definitions(KiteM46AtmosphereBugfixParityTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM46AtmosphereBugfixParityTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM46AtmosphereBugfixParityTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM46AtmosphereBugfixParityTests
    COMMAND KiteM46AtmosphereBugfixParityTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM46AtmosphereBugfixParityTests PROPERTIES LABELS "atmosphere;skybox;cpu;m46" TIMEOUT 120)
add_test(
    NAME KiteM46AtmosphereBugfixParityTests_GPU
    COMMAND KiteM46AtmosphereBugfixParityTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM46AtmosphereBugfixParityTests_GPU PROPERTIES LABELS "atmosphere;skybox;gpu;m46;validation" TIMEOUT 300)

add_executable(KiteM46SunlightCouplingTests
    src/Test_M46SunlightCoupling.cpp
)
target_link_libraries(KiteM46SunlightCouplingTests PRIVATE Kite::Engine)
target_compile_definitions(KiteM46SunlightCouplingTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM46SunlightCouplingTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM46SunlightCouplingTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM46SunlightCouplingTests
    COMMAND KiteM46SunlightCouplingTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM46SunlightCouplingTests PROPERTIES LABELS "atmosphere;lighting;vsm;cpu;m46" TIMEOUT 120)
add_test(
    NAME KiteM46SunlightCouplingTests_GPU
    COMMAND KiteM46SunlightCouplingTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM46SunlightCouplingTests_GPU PROPERTIES LABELS "atmosphere;lighting;vsm;gpu;m46;validation" TIMEOUT 300)

add_executable(KiteM46SkyAtmosphereQualityTests
    src/Test_M46SkyAtmosphereQuality.cpp
)
target_link_libraries(KiteM46SkyAtmosphereQualityTests PRIVATE Kite::Engine)
target_compile_definitions(KiteM46SkyAtmosphereQualityTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM46SkyAtmosphereQualityTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM46SkyAtmosphereQualityTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM46SkyAtmosphereQualityTests
    COMMAND KiteM46SkyAtmosphereQualityTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM46SkyAtmosphereQualityTests PROPERTIES LABELS "atmosphere;skybox;clouds;cpu;m46" TIMEOUT 120)
add_test(
    NAME KiteM46SkyAtmosphereQualityTests_GPU
    COMMAND KiteM46SkyAtmosphereQualityTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM46SkyAtmosphereQualityTests_GPU PROPERTIES LABELS "atmosphere;skybox;clouds;gpu;m46;validation" TIMEOUT 300)

add_executable(KiteM46AtmosphereScorecardTests
    src/Test_M46AtmosphereScorecard.cpp
)
target_link_libraries(KiteM46AtmosphereScorecardTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM46AtmosphereScorecardTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM46AtmosphereScorecardTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM46AtmosphereScorecardTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM46AtmosphereScorecardTests
    COMMAND KiteM46AtmosphereScorecardTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM46AtmosphereScorecardTests PROPERTIES LABELS "atmosphere;cooker;lint;cpu;m46" TIMEOUT 180)
add_test(
    NAME KiteM46AtmosphereScorecardTests_GPU
    COMMAND KiteM46AtmosphereScorecardTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM46AtmosphereScorecardTests_GPU PROPERTIES LABELS "atmosphere;cooker;gpu;m46;validation" TIMEOUT 300)

add_executable(KiteM47RayTracingFoundationTests
    src/Test_M47RayTracingFoundation.cpp
)
target_link_libraries(KiteM47RayTracingFoundationTests PRIVATE Kite::Engine)
if(WIN32)
    target_link_libraries(KiteM47RayTracingFoundationTests PRIVATE d3d12)
endif()
target_compile_definitions(KiteM47RayTracingFoundationTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM47RayTracingFoundationTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM47RayTracingFoundationTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM47RayTracingFoundationTests
    COMMAND KiteM47RayTracingFoundationTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM47RayTracingFoundationTests PROPERTIES LABELS "raytracing;cpu;m47" TIMEOUT 120)
add_test(
    NAME KiteM47RayTracingFoundationTests_GPU
    COMMAND KiteM47RayTracingFoundationTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM47RayTracingFoundationTests_GPU PROPERTIES LABELS "raytracing;gpu;m47;validation" TIMEOUT 300)

add_executable(KiteM47SceneTLASAndMaterialTests
    src/Test_M47SceneTLASAndMaterial.cpp
)
target_link_libraries(KiteM47SceneTLASAndMaterialTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM47SceneTLASAndMaterialTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM47SceneTLASAndMaterialTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM47SceneTLASAndMaterialTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM47SceneTLASAndMaterialTests
    COMMAND KiteM47SceneTLASAndMaterialTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM47SceneTLASAndMaterialTests PROPERTIES LABELS "raytracing;cpu;m47" TIMEOUT 120)
add_test(
    NAME KiteM47SceneTLASAndMaterialTests_GPU
    COMMAND KiteM47SceneTLASAndMaterialTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM47SceneTLASAndMaterialTests_GPU PROPERTIES LABELS "raytracing;gpu;m47;validation" TIMEOUT 300)

add_executable(KiteM47RayTracedEffectsTests
    src/Test_M47RayTracedEffects.cpp
)
target_include_directories(KiteM47RayTracedEffectsTests PRIVATE
    ${CMAKE_SOURCE_DIR}/ThirdParty/glfw/deps
)
target_link_libraries(KiteM47RayTracedEffectsTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM47RayTracedEffectsTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM47RayTracedEffectsTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM47RayTracedEffectsTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM47RayTracedEffectsTests
    COMMAND KiteM47RayTracedEffectsTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM47RayTracedEffectsTests PROPERTIES LABELS "raytracing;cpu;m47" TIMEOUT 120)
add_test(
    NAME KiteM47RayTracedEffectsTests_GPU
    COMMAND KiteM47RayTracedEffectsTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM47RayTracedEffectsTests_GPU PROPERTIES LABELS "raytracing;gpu;m47;validation" TIMEOUT 300)

add_executable(KiteM47RayTracingScorecardTests
    src/Test_M47RayTracingScorecard.cpp
)
target_link_libraries(KiteM47RayTracingScorecardTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM47RayTracingScorecardTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM47RayTracingScorecardTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM47RayTracingScorecardTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM47RayTracingScorecardTests
    COMMAND KiteM47RayTracingScorecardTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM47RayTracingScorecardTests PROPERTIES LABELS "raytracing;cpu;m47" TIMEOUT 120)
add_test(
    NAME KiteM47RayTracingScorecardTests_GPU
    COMMAND KiteM47RayTracingScorecardTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM47RayTracingScorecardTests_GPU PROPERTIES LABELS "raytracing;gpu;m47;validation" TIMEOUT 600)

add_executable(KiteM48WaterOpticalAndReflectionTests
    src/Test_M48WaterOpticalAndReflection.cpp
)
target_link_libraries(KiteM48WaterOpticalAndReflectionTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM48WaterOpticalAndReflectionTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM48WaterOpticalAndReflectionTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM48WaterOpticalAndReflectionTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM48WaterOpticalAndReflectionTests
    COMMAND KiteM48WaterOpticalAndReflectionTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM48WaterOpticalAndReflectionTests PROPERTIES LABELS "water;cpu;m48" TIMEOUT 120)
add_test(
    NAME KiteM48WaterOpticalAndReflectionTests_GPU
    COMMAND KiteM48WaterOpticalAndReflectionTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM48WaterOpticalAndReflectionTests_GPU PROPERTIES LABELS "water;gpu;m48;validation" TIMEOUT 300)

add_executable(KiteM48WaterDynamicsAndUnderwaterTests
    src/Test_M48WaterDynamicsAndUnderwater.cpp
)
target_include_directories(KiteM48WaterDynamicsAndUnderwaterTests PRIVATE
    ${CMAKE_SOURCE_DIR}/ThirdParty/glfw/deps
)
target_link_libraries(KiteM48WaterDynamicsAndUnderwaterTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM48WaterDynamicsAndUnderwaterTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM48WaterDynamicsAndUnderwaterTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM48WaterDynamicsAndUnderwaterTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM48WaterDynamicsAndUnderwaterTests
    COMMAND KiteM48WaterDynamicsAndUnderwaterTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM48WaterDynamicsAndUnderwaterTests PROPERTIES LABELS "water;cpu;m48" TIMEOUT 120)
add_test(
    NAME KiteM48WaterDynamicsAndUnderwaterTests_GPU
    COMMAND KiteM48WaterDynamicsAndUnderwaterTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM48WaterDynamicsAndUnderwaterTests_GPU PROPERTIES LABELS "water;gpu;m48;validation" TIMEOUT 300)

add_executable(KiteM48WaterScorecardTests
    src/Test_M48WaterScorecard.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/src/WaterPersistence.cpp
)
add_dependencies(KiteM48WaterScorecardTests
    KiteTestWaterRuntimeDll
    KiteRuntimeHost
)
target_include_directories(KiteM48WaterScorecardTests PRIVATE
    "${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/include"
)
target_link_libraries(KiteM48WaterScorecardTests PRIVATE
    Kite::Engine
    Kite::PluginServices
    Kite::RuntimeHost
)
target_compile_definitions(KiteM48WaterScorecardTests PRIVATE
    KITE_TEST_WATER_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestWaterRuntimeDll>"
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM48WaterScorecardTests WITH_DXC)
endif()
add_custom_command(TARGET KiteM48WaterScorecardTests POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:KiteRuntimeHost>"
        "$<TARGET_FILE_DIR:KiteM48WaterScorecardTests>"
    VERBATIM
)
if(MSVC)
    target_compile_options(KiteM48WaterScorecardTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM48WaterScorecardTests
    COMMAND KiteM48WaterScorecardTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM48WaterScorecardTests PROPERTIES LABELS "water;cpu;m48" TIMEOUT 120)
add_test(
    NAME KiteM48WaterScorecardTests_GPU
    COMMAND KiteM48WaterScorecardTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM48WaterScorecardTests_GPU PROPERTIES LABELS "water;gpu;m48;validation" TIMEOUT 600)

add_executable(KiteM49TerrainContractsAndStagingTests
    src/Test_M49TerrainContractsAndStaging.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
)
add_dependencies(KiteM49TerrainContractsAndStagingTests
    KiteTestTerrainRuntimeDll
    KiteRuntimeHost
)
target_include_directories(KiteM49TerrainContractsAndStagingTests PRIVATE
    "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
)
target_link_libraries(KiteM49TerrainContractsAndStagingTests PRIVATE
    Kite::Engine
    Kite::PluginServices
    Kite::RuntimeHost
)
target_compile_definitions(KiteM49TerrainContractsAndStagingTests PRIVATE
    KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM49TerrainContractsAndStagingTests)
endif()
add_custom_command(TARGET KiteM49TerrainContractsAndStagingTests POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:KiteRuntimeHost>"
        "$<TARGET_FILE_DIR:KiteM49TerrainContractsAndStagingTests>"
    VERBATIM
)
if(MSVC)
    target_compile_options(KiteM49TerrainContractsAndStagingTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM49TerrainContractsAndStagingTests
    COMMAND KiteM49TerrainContractsAndStagingTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM49TerrainContractsAndStagingTests PROPERTIES LABELS "plugins;terrain;cpu;m49" TIMEOUT 120)

add_executable(KiteM49TerrainClipmapRenderingTests
    src/Test_M49TerrainClipmapRendering.cpp
    src/Test_M49AsyncRenderWorkerTerrain.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
)
add_dependencies(KiteM49TerrainClipmapRenderingTests
    KiteTestTerrainRuntimeDll
    KiteRuntimeHost
)
target_include_directories(KiteM49TerrainClipmapRenderingTests PRIVATE
    "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
)
target_link_libraries(KiteM49TerrainClipmapRenderingTests PRIVATE
    Kite::Engine
    Kite::PluginServices
    Kite::RuntimeHost
)
target_compile_definitions(KiteM49TerrainClipmapRenderingTests PRIVATE
    KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM49TerrainClipmapRenderingTests)
endif()
add_custom_command(TARGET KiteM49TerrainClipmapRenderingTests POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:KiteRuntimeHost>"
        "$<TARGET_FILE_DIR:KiteM49TerrainClipmapRenderingTests>"
    VERBATIM
)
if(MSVC)
    target_compile_options(KiteM49TerrainClipmapRenderingTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM49TerrainClipmapRenderingTests
    COMMAND KiteM49TerrainClipmapRenderingTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM49TerrainClipmapRenderingTests PROPERTIES LABELS "plugins;terrain;cpu;m49" TIMEOUT 120)
add_test(
    NAME KiteM49TerrainClipmapRenderingTests_GPU
    COMMAND KiteM49TerrainClipmapRenderingTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM49TerrainClipmapRenderingTests_GPU PROPERTIES LABELS "plugins;terrain;gpu;m49;validation" TIMEOUT 600)

add_executable(KiteM49TerrainRealtimeDeformTests
    src/Test_M49TerrainRealtimeDeform.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/src/WaterPersistence.cpp
)
add_dependencies(KiteM49TerrainRealtimeDeformTests
    KiteTestTerrainRuntimeDll
    KiteTestWaterRuntimeDll
    KiteTestFoliageRuntimeDll
    KiteRuntimeHost
)
target_include_directories(KiteM49TerrainRealtimeDeformTests PRIVATE
    "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
    "${CMAKE_SOURCE_DIR}/Plugins/Water/Runtime/include"
)
target_link_libraries(KiteM49TerrainRealtimeDeformTests PRIVATE
    Kite::Engine
    Kite::PluginServices
    Kite::RuntimeHost
)
target_compile_definitions(KiteM49TerrainRealtimeDeformTests PRIVATE
    KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
    KITE_TEST_WATER_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestWaterRuntimeDll>"
    KITE_TEST_FOLIAGE_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestFoliageRuntimeDll>"
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM49TerrainRealtimeDeformTests)
endif()
add_custom_command(TARGET KiteM49TerrainRealtimeDeformTests POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:KiteRuntimeHost>"
        "$<TARGET_FILE_DIR:KiteM49TerrainRealtimeDeformTests>"
    VERBATIM
)
if(MSVC)
    target_compile_options(KiteM49TerrainRealtimeDeformTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM49TerrainRealtimeDeformTests
    COMMAND KiteM49TerrainRealtimeDeformTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM49TerrainRealtimeDeformTests PROPERTIES LABELS "plugins;terrain;cpu;m49" TIMEOUT 120)
add_test(
    NAME KiteM49TerrainRealtimeDeformTests_GPU
    COMMAND KiteM49TerrainRealtimeDeformTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM49TerrainRealtimeDeformTests_GPU PROPERTIES LABELS "plugins;terrain;gpu;m49;validation" TIMEOUT 600)

add_executable(KiteM49TerrainScorecardTests
    src/Test_M49TerrainScorecard.cpp
    src/Test_M49TerrainScorecard_CPU.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
)
add_dependencies(KiteM49TerrainScorecardTests
    KiteTestTerrainRuntimeDll
    KiteRuntimeHost
)
target_include_directories(KiteM49TerrainScorecardTests PRIVATE
    "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
)
target_link_libraries(KiteM49TerrainScorecardTests PRIVATE
    Kite::Engine
    Kite::Cooker
    Kite::PluginServices
    Kite::RuntimeHost
)
target_compile_definitions(KiteM49TerrainScorecardTests PRIVATE
    KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM49TerrainScorecardTests WITH_DXC)
endif()
add_custom_command(TARGET KiteM49TerrainScorecardTests POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:KiteRuntimeHost>"
        "$<TARGET_FILE_DIR:KiteM49TerrainScorecardTests>"
    VERBATIM
)
if(MSVC)
    target_compile_options(KiteM49TerrainScorecardTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM49TerrainScorecardTests
    COMMAND KiteM49TerrainScorecardTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM49TerrainScorecardTests PROPERTIES LABELS "plugins;terrain;cpu;m49" TIMEOUT 180)
add_test(
    NAME KiteM49TerrainScorecardTests_GPU
    COMMAND KiteM49TerrainScorecardTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM49TerrainScorecardTests_GPU PROPERTIES LABELS "plugins;terrain;gpu;m49;validation" TIMEOUT 600)

add_executable(KiteM50CullingContractsAndBroadphaseTests
    src/Test_M50CullingContractsAndBroadphase.cpp
    src/Test_M50CullingScale.cpp
)
target_link_libraries(KiteM50CullingContractsAndBroadphaseTests PRIVATE Kite::Engine)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM50CullingContractsAndBroadphaseTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM50CullingContractsAndBroadphaseTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM50CullingContractsAndBroadphaseTests
    COMMAND KiteM50CullingContractsAndBroadphaseTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM50CullingContractsAndBroadphaseTests PROPERTIES LABELS "world;cpu;m50" TIMEOUT 120)
foreach(layout IN ITEMS dense sparse large)
    add_test(
        NAME KiteM50CullingContractsAndBroadphaseTests_${layout}
        COMMAND KiteM50CullingContractsAndBroadphaseTests --scale ${layout}
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(KiteM50CullingContractsAndBroadphaseTests_${layout}
        PROPERTIES LABELS "world;cpu;m50;scale" RUN_SERIAL TRUE TIMEOUT 120)
endforeach()

add_executable(KiteM50OpenWorldScaleScorecardTests src/Test_M50OpenWorldScaleScorecard.cpp
    src/Test_M50OpenWorldGPU.cpp
    src/Test_M50WorldTrial.cpp)
foreach(backend IN ITEMS D3D12 Vulkan)
    add_test(NAME KiteM50OpenWorldScaleScorecardTests_GPU_${backend}
        COMMAND KiteM50OpenWorldScaleScorecardTests --gpu ${backend}
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(KiteM50OpenWorldScaleScorecardTests_GPU_${backend}
        PROPERTIES LABELS "world;gpu;m50;validation" TIMEOUT 360 RUN_SERIAL TRUE)
endforeach()
target_link_libraries(KiteM50OpenWorldScaleScorecardTests PRIVATE Kite::Engine Kite::Cooker)
if(COMMAND kite_stage_runtime_dlls)
    kite_stage_runtime_dlls(KiteM50OpenWorldScaleScorecardTests WITH_DXC)
endif()
add_test(NAME KiteM50OpenWorldScaleScorecardTests COMMAND KiteM50OpenWorldScaleScorecardTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(KiteM50OpenWorldScaleScorecardTests PROPERTIES LABELS "world;cpu;m50" TIMEOUT 120)

add_executable(KiteM50WorldPartitionStreamingTests src/Test_M50WorldPartitionStreaming.cpp)
target_link_libraries(KiteM50WorldPartitionStreamingTests PRIVATE Kite::Engine Kite::Cooker)
if(COMMAND kite_stage_runtime_dlls)
    kite_stage_runtime_dlls(KiteM50WorldPartitionStreamingTests WITH_DXC)
endif()
add_test(NAME KiteM50WorldPartitionStreamingTests COMMAND KiteM50WorldPartitionStreamingTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(KiteM50WorldPartitionStreamingTests PROPERTIES LABELS "world;cpu;m50" TIMEOUT 120)

add_executable(KiteM50GPUInstancePreCullTests src/Test_M50GPUInstancePreCull.cpp)
target_link_libraries(KiteM50GPUInstancePreCullTests PRIVATE Kite::Engine)
target_compile_definitions(KiteM50GPUInstancePreCullTests PRIVATE KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM50GPUInstancePreCullTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM50GPUInstancePreCullTests PRIVATE /FS)
endif()
add_test(NAME KiteM50GPUInstancePreCullTests COMMAND KiteM50GPUInstancePreCullTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
set_tests_properties(KiteM50GPUInstancePreCullTests PROPERTIES LABELS "world;cpu;m50" TIMEOUT 120)
foreach(backend IN ITEMS D3D12 Vulkan)
    add_test(NAME KiteM50GPUInstancePreCullTests_GPU_${backend}
        COMMAND KiteM50GPUInstancePreCullTests --gpu ${backend}
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(KiteM50GPUInstancePreCullTests_GPU_${backend}
        PROPERTIES LABELS "world;gpu;m50;validation" TIMEOUT 360 RUN_SERIAL TRUE)
endforeach()

add_executable(KiteM51MaterialContractsAndImporterTests
    src/Test_M51MaterialContractsAndImporter.cpp
)
target_link_libraries(KiteM51MaterialContractsAndImporterTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM51MaterialContractsAndImporterTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM51MaterialContractsAndImporterTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM51MaterialContractsAndImporterTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM51MaterialContractsAndImporterTests
    COMMAND KiteM51MaterialContractsAndImporterTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM51MaterialContractsAndImporterTests PROPERTIES LABELS "material;cooker;cpu;m51" TIMEOUT 120)

add_executable(KiteM51MaterialParallaxParityTests
    src/Test_M51MaterialParallaxParity.cpp
)
target_link_libraries(KiteM51MaterialParallaxParityTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM51MaterialParallaxParityTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM51MaterialParallaxParityTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM51MaterialParallaxParityTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM51MaterialParallaxParityTests
    COMMAND KiteM51MaterialParallaxParityTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM51MaterialParallaxParityTests PROPERTIES LABELS "material;cpu;m51" TIMEOUT 120)
add_test(
    NAME KiteM51MaterialParallaxParityTests_GPU
    COMMAND KiteM51MaterialParallaxParityTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM51MaterialParallaxParityTests_GPU PROPERTIES LABELS "material;gpu;m51;validation" TIMEOUT 360)
add_test(
    NAME M52POMBudgetTests_GPU
    COMMAND KiteM51MaterialParallaxParityTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M52POMBudgetTests_GPU PROPERTIES LABELS "material;gpu;m52;validation" TIMEOUT 360)

add_executable(KiteM51UEFidelityTests
    src/Test_M51UEFidelity.cpp
)
target_link_libraries(KiteM51UEFidelityTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM51UEFidelityTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM51UEFidelityTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM51UEFidelityTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM51UEFidelityTests
    COMMAND KiteM51UEFidelityTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM51UEFidelityTests PROPERTIES LABELS "material;cpu;m51" TIMEOUT 180)
add_test(
    NAME KiteM51UEFidelityTests_GPU
    COMMAND KiteM51UEFidelityTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM51UEFidelityTests_GPU PROPERTIES LABELS "material;gpu;m51;validation" TIMEOUT 360)

add_executable(KiteM51TessellationAndTerrainSyncTests
    src/Test_M51TessellationAndTerrainSync.cpp
    src/Test_M51TessellationAndTerrainSync_GPU.cpp
    src/Test_M51TessellationAndTerrainSync_TerrainGPU.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainer.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainerStream.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainHLOD.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainMaterialAssetSync.cpp
)
add_dependencies(KiteM51TessellationAndTerrainSyncTests
    KiteTestTerrainRuntimeDll
    KiteRuntimeHost
)
target_include_directories(KiteM51TessellationAndTerrainSyncTests PRIVATE
    "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
)
target_link_libraries(KiteM51TessellationAndTerrainSyncTests PRIVATE
    Kite::Engine
    Kite::Cooker
    Kite::PluginServices
    Kite::RuntimeHost
)
target_compile_definitions(KiteM51TessellationAndTerrainSyncTests PRIVATE
    KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM51TessellationAndTerrainSyncTests WITH_DXC)
endif()
add_custom_command(TARGET KiteM51TessellationAndTerrainSyncTests POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:KiteRuntimeHost>"
        "$<TARGET_FILE_DIR:KiteM51TessellationAndTerrainSyncTests>"
    VERBATIM
)
if(MSVC)
    target_compile_options(KiteM51TessellationAndTerrainSyncTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM51TessellationAndTerrainSyncTests
    COMMAND KiteM51TessellationAndTerrainSyncTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM51TessellationAndTerrainSyncTests PROPERTIES LABELS "plugins;terrain;material;cpu;m51" TIMEOUT 120)
add_test(
    NAME KiteM51TessellationAndTerrainSyncTests_GPU
    COMMAND KiteM51TessellationAndTerrainSyncTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM51TessellationAndTerrainSyncTests_GPU PROPERTIES LABELS "plugins;terrain;material;gpu;m51;validation" TIMEOUT 360)

add_test(
    NAME M52TessellationBudgetTests_GPU
    COMMAND KiteM51TessellationAndTerrainSyncTests --m52-budget
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M52TessellationBudgetTests_GPU PROPERTIES LABELS "material;gpu;m52;validation" TIMEOUT 360)

add_executable(KiteM51MaterialScorecardTests
    src/Test_M51MaterialScorecard.cpp
)
target_include_directories(KiteM51MaterialScorecardTests PRIVATE
    "${CMAKE_SOURCE_DIR}/ThirdParty/glfw/deps"
)
target_link_libraries(KiteM51MaterialScorecardTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteM51MaterialScorecardTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM51MaterialScorecardTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM51MaterialScorecardTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM51MaterialScorecardTests
    COMMAND KiteM51MaterialScorecardTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM51MaterialScorecardTests PROPERTIES LABELS "material;cooker;cpu;m51" TIMEOUT 180)
add_test(
    NAME KiteM51MaterialScorecardTests_GPU
    COMMAND KiteM51MaterialScorecardTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM51MaterialScorecardTests_GPU PROPERTIES LABELS "material;gpu;m51;validation" TIMEOUT 600)

add_executable(KiteM51NaniteDisplacementSilhouetteTests
    src/Test_M51NaniteDisplacementSilhouette.cpp
)
target_link_libraries(KiteM51NaniteDisplacementSilhouetteTests PRIVATE
    Kite::Engine
)
target_compile_definitions(KiteM51NaniteDisplacementSilhouetteTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM51NaniteDisplacementSilhouetteTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteM51NaniteDisplacementSilhouetteTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM51NaniteDisplacementSilhouetteTests
    COMMAND KiteM51NaniteDisplacementSilhouetteTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM51NaniteDisplacementSilhouetteTests PROPERTIES LABELS "material;cpu;m51" TIMEOUT 180)
add_test(
    NAME KiteM51NaniteDisplacementSilhouetteTests_GPU
    COMMAND KiteM51NaniteDisplacementSilhouetteTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM51NaniteDisplacementSilhouetteTests_GPU PROPERTIES LABELS "material;gpu;m51;validation" TIMEOUT 360)

if(KITE_BUILD_EDITOR AND TARGET KiteEditorUI)
    add_executable(KiteM51StudioPreviewTests
        src/Test_M51StudioPreview.cpp
    )
    target_link_libraries(KiteM51StudioPreviewTests PRIVATE
        Kite::Engine
        Kite::EditorUI
    )
    target_compile_definitions(KiteM51StudioPreviewTests PRIVATE
        KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        KITE_HAS_EDITOR_UI=1
    )
    if(KITE_BUILD_SHARED_ENGINE)
        kite_stage_runtime_dlls(KiteM51StudioPreviewTests WITH_DXC)
    endif()
    if(MSVC)
        target_compile_options(KiteM51StudioPreviewTests PRIVATE /FS)
    endif()
    add_test(
        NAME KiteM51StudioPreviewTests
        COMMAND KiteM51StudioPreviewTests --cpu-only
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(KiteM51StudioPreviewTests PROPERTIES LABELS "material;cpu;m51" TIMEOUT 180)
    add_test(
        NAME KiteM51StudioPreviewTests_GPU
        COMMAND KiteM51StudioPreviewTests --gpu
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(KiteM51StudioPreviewTests_GPU PROPERTIES LABELS "material;gpu;m51;validation" TIMEOUT 360)
endif()

add_executable(KiteMasterMaterialsAndFabImportTests
    src/Test_MasterMaterialsAndFabImport.cpp
)
target_link_libraries(KiteMasterMaterialsAndFabImportTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteMasterMaterialsAndFabImportTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteMasterMaterialsAndFabImportTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteMasterMaterialsAndFabImportTests PRIVATE /FS)
endif()
add_test(
    NAME KiteMasterMaterialsAndFabImportTests
    COMMAND KiteMasterMaterialsAndFabImportTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteMasterMaterialsAndFabImportTests PROPERTIES LABELS "material;cooker;cpu;m51" TIMEOUT 180)
add_test(
    NAME KiteMasterMaterialsAndFabImportTests_GPU
    COMMAND KiteMasterMaterialsAndFabImportTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteMasterMaterialsAndFabImportTests_GPU PROPERTIES LABELS "material;gpu;m51;validation" TIMEOUT 360)

add_executable(KiteMaterialCollectionsAndDynamicInstancesTests
    src/Test_MaterialCollectionsAndDynamicInstances.cpp
)
target_link_libraries(KiteMaterialCollectionsAndDynamicInstancesTests PRIVATE
    Kite::Engine
    Kite::Cooker
)
target_compile_definitions(KiteMaterialCollectionsAndDynamicInstancesTests PRIVATE
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteMaterialCollectionsAndDynamicInstancesTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(KiteMaterialCollectionsAndDynamicInstancesTests PRIVATE /FS)
endif()
add_test(
    NAME KiteMaterialCollectionsAndDynamicInstancesTests
    COMMAND KiteMaterialCollectionsAndDynamicInstancesTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteMaterialCollectionsAndDynamicInstancesTests PROPERTIES LABELS "material;cooker;cpu;m51" TIMEOUT 180)
add_test(
    NAME KiteMaterialCollectionsAndDynamicInstancesTests_GPU
    COMMAND KiteMaterialCollectionsAndDynamicInstancesTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteMaterialCollectionsAndDynamicInstancesTests_GPU PROPERTIES LABELS "material;gpu;m51;validation" TIMEOUT 360)

add_executable(M52MaterialLayersTests
    src/Test_M52MaterialLayers.cpp
)
target_link_libraries(M52MaterialLayersTests PRIVATE Kite::Engine)
target_compile_definitions(M52MaterialLayersTests PRIVATE KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(M52MaterialLayersTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(M52MaterialLayersTests PRIVATE /FS)
endif()
add_test(
    NAME M52MaterialLayersTests
    COMMAND M52MaterialLayersTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M52MaterialLayersTests PROPERTIES LABELS "m52;material;cpu" TIMEOUT 120)

add_executable(M52InstanceLayerStackTests
    src/Test_M52InstanceLayerStack.cpp
)
target_link_libraries(M52InstanceLayerStackTests PRIVATE Kite::Engine)
if(KITE_BUILD_EDITOR AND TARGET KiteEditorUI)
    target_link_libraries(M52InstanceLayerStackTests PRIVATE Kite::EditorUI)
    target_compile_definitions(M52InstanceLayerStackTests PRIVATE KITE_HAS_EDITOR_UI=1)
endif()
target_compile_definitions(M52InstanceLayerStackTests PRIVATE KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(M52InstanceLayerStackTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(M52InstanceLayerStackTests PRIVATE /FS)
endif()
add_test(
    NAME M52InstanceLayerStackTests
    COMMAND M52InstanceLayerStackTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M52InstanceLayerStackTests PROPERTIES LABELS "m52;material;cpu" TIMEOUT 180)

add_executable(M52ShaderDiagnosticsTests
    src/Test_M52ShaderDiagnostics.cpp
)
target_link_libraries(M52ShaderDiagnosticsTests PRIVATE Kite::Engine)
if(KITE_BUILD_EDITOR AND TARGET KiteEditorUI)
    target_link_libraries(M52ShaderDiagnosticsTests PRIVATE Kite::EditorUI)
    target_compile_definitions(M52ShaderDiagnosticsTests PRIVATE KITE_HAS_EDITOR_UI=1)
endif()
target_compile_definitions(M52ShaderDiagnosticsTests PRIVATE KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(M52ShaderDiagnosticsTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(M52ShaderDiagnosticsTests PRIVATE /FS)
endif()
add_test(
    NAME M52ShaderDiagnosticsTests
    COMMAND M52ShaderDiagnosticsTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M52ShaderDiagnosticsTests PROPERTIES LABELS "m52;material;cpu" TIMEOUT 180)

add_executable(M52AuthoringRuntimeTests
    src/Test_M52AuthoringRuntime.cpp
)
target_link_libraries(M52AuthoringRuntimeTests PRIVATE Kite::Engine)
if(KITE_BUILD_EDITOR AND TARGET KiteEditorUI)
    target_link_libraries(M52AuthoringRuntimeTests PRIVATE Kite::EditorUI)
    target_compile_definitions(M52AuthoringRuntimeTests PRIVATE KITE_HAS_EDITOR_UI=1)
endif()
target_compile_definitions(M52AuthoringRuntimeTests PRIVATE KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(M52AuthoringRuntimeTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(M52AuthoringRuntimeTests PRIVATE /FS)
endif()
add_test(
    NAME M52AuthoringRuntimeTests
    COMMAND M52AuthoringRuntimeTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M52AuthoringRuntimeTests PROPERTIES LABELS "m52;material;cpu" TIMEOUT 120)
add_test(
    NAME M52AuthoringRuntimeTests_GPU
    COMMAND M52AuthoringRuntimeTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M52AuthoringRuntimeTests_GPU PROPERTIES LABELS "m52;material;gpu;validation" TIMEOUT 360)

add_executable(M52StreamingResidencyTests
    src/Test_M52StreamingResidency.cpp
)
target_link_libraries(M52StreamingResidencyTests PRIVATE Kite::Engine Kite::Cooker)
target_compile_definitions(M52StreamingResidencyTests PRIVATE KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(M52StreamingResidencyTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(M52StreamingResidencyTests PRIVATE /FS)
endif()
add_test(
    NAME M52StreamingResidencyTests
    COMMAND M52StreamingResidencyTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M52StreamingResidencyTests PROPERTIES LABELS "m52;material;world;cpu" TIMEOUT 120)
add_test(
    NAME M52StreamingResidencyTests_GPU
    COMMAND M52StreamingResidencyTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M52StreamingResidencyTests_GPU PROPERTIES LABELS "m52;material;world;gpu;validation" TIMEOUT 360 RUN_SERIAL TRUE)

add_executable(M52LegacyCompatibilityTests
    src/Test_M52LegacyCompatibility.cpp
)
target_link_libraries(M52LegacyCompatibilityTests PRIVATE Kite::Engine Kite::Cooker)
target_compile_definitions(M52LegacyCompatibilityTests PRIVATE KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(M52LegacyCompatibilityTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(M52LegacyCompatibilityTests PRIVATE /FS)
endif()
add_test(
    NAME M52LegacyCompatibilityTests
    COMMAND M52LegacyCompatibilityTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M52LegacyCompatibilityTests PROPERTIES LABELS "m52;material;cooker;cpu" TIMEOUT 180)

add_executable(M52ExportAndShippingTests
    src/Test_M52ExportAndShipping.cpp
)
target_link_libraries(M52ExportAndShippingTests PRIVATE Kite::Engine Kite::Cooker)
target_compile_definitions(M52ExportAndShippingTests PRIVATE KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(M52ExportAndShippingTests WITH_DXC)
endif()
if(MSVC)
    target_compile_options(M52ExportAndShippingTests PRIVATE /FS)
endif()
add_test(
    NAME M52ExportAndShippingTests
    COMMAND M52ExportAndShippingTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M52ExportAndShippingTests PROPERTIES LABELS "m52;material;cooker;cpu" TIMEOUT 360)
add_test(
    NAME M52ExportAndShippingTests_GPU
    COMMAND M52ExportAndShippingTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(M52ExportAndShippingTests_GPU PROPERTIES LABELS "m52;material;cooker;gpu;validation" TIMEOUT 360 RUN_SERIAL TRUE)

add_executable(KiteM54PerformanceContractsTests
    src/Test_M54PerformanceContracts.cpp
)
target_link_libraries(KiteM54PerformanceContractsTests PRIVATE Kite::Engine)
target_compile_definitions(KiteM54PerformanceContractsTests PRIVATE KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM54PerformanceContractsTests)
endif()
if(MSVC)
    target_compile_options(KiteM54PerformanceContractsTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM54PerformanceContractsTests
    COMMAND KiteM54PerformanceContractsTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM54PerformanceContractsTests PROPERTIES LABELS "m54;performance;cpu" TIMEOUT 120)

add_executable(KiteM54ExtractionAndStreamingTests
    src/Test_M54ExtractionAndStreaming.cpp
)
target_link_libraries(KiteM54ExtractionAndStreamingTests PRIVATE Kite::Engine)
target_compile_definitions(KiteM54ExtractionAndStreamingTests PRIVATE KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM54ExtractionAndStreamingTests)
endif()
if(MSVC)
    target_compile_options(KiteM54ExtractionAndStreamingTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM54ExtractionAndStreamingTests
    COMMAND KiteM54ExtractionAndStreamingTests
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM54ExtractionAndStreamingTests PROPERTIES LABELS "m54;performance;world;cpu" TIMEOUT 120)

add_executable(KiteM54BindlessMaterialAndTerrainTests
    src/Test_M54BindlessMaterialAndTerrain.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainer.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainContainerStream.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainHLOD.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainLayerStack.cpp
    ${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/src/TerrainMaterialAssetSync.cpp
)
add_dependencies(KiteM54BindlessMaterialAndTerrainTests
    KiteTestTerrainRuntimeDll
    KiteRuntimeHost
)
target_include_directories(KiteM54BindlessMaterialAndTerrainTests PRIVATE
    "${CMAKE_SOURCE_DIR}/Plugins/Terrain/Runtime/include"
    "${CMAKE_SOURCE_DIR}/ThirdParty/glfw/deps"
)
target_link_libraries(KiteM54BindlessMaterialAndTerrainTests PRIVATE
    Kite::Engine
    Kite::Cooker
    Kite::PluginServices
    Kite::RuntimeHost
)
target_compile_definitions(KiteM54BindlessMaterialAndTerrainTests PRIVATE
    KITE_TEST_TERRAIN_RUNTIME_DLL_PATH="$<TARGET_FILE:KiteTestTerrainRuntimeDll>"
    KITE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
if(KITE_BUILD_SHARED_ENGINE)
    kite_stage_runtime_dlls(KiteM54BindlessMaterialAndTerrainTests WITH_DXC)
endif()
add_custom_command(TARGET KiteM54BindlessMaterialAndTerrainTests POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:KiteRuntimeHost>"
        "$<TARGET_FILE_DIR:KiteM54BindlessMaterialAndTerrainTests>"
    VERBATIM
)
if(MSVC)
    target_compile_options(KiteM54BindlessMaterialAndTerrainTests PRIVATE /FS)
endif()
add_test(
    NAME KiteM54BindlessMaterialAndTerrainTests
    COMMAND KiteM54BindlessMaterialAndTerrainTests --cpu-only
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM54BindlessMaterialAndTerrainTests PROPERTIES LABELS "m54;material;terrain;cpu" TIMEOUT 120)
add_test(
    NAME KiteM54BindlessMaterialAndTerrainTests_GPU
    COMMAND KiteM54BindlessMaterialAndTerrainTests --gpu
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(KiteM54BindlessMaterialAndTerrainTests_GPU PROPERTIES LABELS "m54;material;terrain;gpu;validation" TIMEOUT 360)
