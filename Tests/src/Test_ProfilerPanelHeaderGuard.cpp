#include <Kite/ProfilerPanel.hpp>

#if defined(JPH_NAMESPACE_BEGIN)
#error "M24-E2.1 violation: ProfilerPanel.hpp must not transitively include Jolt headers"
#endif

#if defined(IMGUI_VERSION)
#error "M24-E2.1 violation: ProfilerPanel.hpp must not transitively include ImGui headers"
#endif

bool VerifyProfilerPanelHeaderIsJoltFree() {
    Kite::ProfilerTelemetryData data{};
    return !data.HasPhysics &&
           data.TotalBodies == 0 &&
           data.PhysicsActiveBroadPhaseQueries == 0 &&
           data.PhysicsTempAllocatorMallocFallbackCount == 0;
}
