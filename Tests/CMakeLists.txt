# ==============================================================================
# KiteEngine Clean-Slate Test Suite (M25+ Public Kite::Engine Boundary)
# ==============================================================================
find_package(Python3 COMPONENTS Interpreter REQUIRED)

add_test(
    NAME ArchitectureBoundaryChecks
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/check_architecture.py" --root "${CMAKE_SOURCE_DIR}"
)
set_tests_properties(ArchitectureBoundaryChecks PROPERTIES LABELS "architecture;cpu" TIMEOUT 60)

# Future M25+ native test suites link solely Kite::Engine (+ Level-5 siblings
# where applicable) and stage runtime DLLs via kite_stage_runtime_dlls():
#   - KiteEngineHostBoundaryTests  (M25-A0.5, extended M25-B2.3)
#   - KiteProfilerCoreTests        (M25-B2.3)
#   - KiteRenderDiagnosticsTests   (M25-A1.3, extended M25-C1.2 / C2.1 / C3.2)
