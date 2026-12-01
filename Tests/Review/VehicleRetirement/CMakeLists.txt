# Opt-in review fixture injected through CMAKE_PROJECT_INCLUDE. No production target edits.
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR
   OR NOT PROJECT_NAME STREQUAL "KiteEngine"
   OR TARGET KiteVehicleRetirementReview)
    return()
endif()

add_executable(KiteVehicleRetirementReview EXCLUDE_FROM_ALL
    "${CMAKE_CURRENT_LIST_DIR}/VehicleRetirementReview.cpp")
target_compile_features(KiteVehicleRetirementReview PRIVATE cxx_std_20)
target_compile_definitions(KiteVehicleRetirementReview PRIVATE
    KITE_RETIREMENT_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(KiteVehicleRetirementReview PRIVATE
    Kite::Scene Kite::UI Kite::UI2D Kite::Project)
set_target_properties(KiteVehicleRetirementReview PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/opt00-review/bin")
if(MSVC)
    target_compile_options(KiteVehicleRetirementReview PRIVATE /bigobj /FS)
endif()
