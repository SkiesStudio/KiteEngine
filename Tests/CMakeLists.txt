# ==============================================================================
# KiteEngine Clean-Slate Test Suite (M24+ Public Kite::Engine Boundary)
# ==============================================================================
find_package(Python3 COMPONENTS Interpreter REQUIRED)

add_test(
    NAME ArchitectureBoundaryChecks
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/check_architecture.py" --root "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(ArchitectureBoundaryChecks PROPERTIES LABELS "architecture;cpu" TIMEOUT 60)

# Future M24+ native test suites link solely Kite::Engine (+ Level-5 siblings
# where applicable) and stage runtime DLLs via kite_stage_runtime_dlls():
#   - KiteEngineHostBoundaryTests  (M24-B2.3, extended M24-D2.3)
#   - KiteProfilerCoreTests        (M24-D2.3)
#   - KiteRenderDiagnosticsTests   (M24-C3.3, extended M24-E1.2 / E2.1 / F1.2)
