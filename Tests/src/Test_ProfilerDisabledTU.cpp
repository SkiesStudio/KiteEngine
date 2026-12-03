#ifdef KITE_ENABLE_PROFILER
#undef KITE_ENABLE_PROFILER
#endif
#define KITE_ENABLE_PROFILER 0

#include <Kite/Profiler.hpp>

#if KITE_ENABLE_PROFILER != 0
#error "KITE_ENABLE_PROFILER must evaluate to 0 inside Test_ProfilerDisabledTU.cpp"
#endif

bool VerifyProfilerMacrosDisabledTU() {
    KITE_PROFILE_THREAD("DisabledThread");
    KITE_PROFILE_FRAME(0);
    {
        KITE_PROFILE_SCOPE("DisabledScope");
        KITE_PROFILE_SCOPE_CAT("DisabledCategorizedScope", "Test");
        KITE_PROFILE_SCOPE_DYNAMIC("DisabledDynamicScope");
        KITE_PROFILE_SCOPE_DYNAMIC_CAT("DisabledDynamicCatScope", "Test");
        KITE_PROFILE_COUNTER("DisabledCounter", 42.0);
        KITE_PROFILE_COUNTER_DYNAMIC("DisabledDynamicCounter", 7.0);
    }
    return true;
}
