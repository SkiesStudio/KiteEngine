#pragma once
#include <Kite/Export.hpp>

#ifndef KITE_ENABLE_PROFILER
#define KITE_ENABLE_PROFILER 0
#endif

#if KITE_ENABLE_PROFILER

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kite {

    enum class ProfileEventType : uint8_t {
        ScopeBegin = 0,
        ScopeEnd = 1,
        Counter = 2,
        ThreadName = 3
    };

    struct ProfilerScopeSample {
        const char* Name = nullptr;
        const char* Category = nullptr;
        uint32_t ThreadId = 0;
        uint16_t Depth = 0;
        int64_t StartNs = 0;
        int64_t DurationNs = 0;
    };

    struct ProfilerCounterSample {
        const char* Name = nullptr;
        uint32_t ThreadId = 0;
        int64_t TimestampNs = 0;
        double Value = 0.0;
    };

    struct ProfilerGPUTimingPass {
        std::string Name;
        std::string Group;
        double CPUTimeMs = 0.0;
        double GPUTimeMs = 0.0;
        uint32_t DrawCalls = 0;
        uint32_t IndirectDrawCalls = 0;
        uint32_t Dispatches = 0;
        uint64_t TrianglesSubmitted = 0;
        bool GPUValid = false;
    };

    struct ProfilerGPUTimingFrame {
        uint64_t FrameIndex = 0;
        double TotalGPUTimeMs = 0.0;
        bool Valid = false;
        uint64_t VRAMCommittedBytes = 0;
        uint64_t VRAMBudgetBytes = 0;
        float TransientAliasingRatio = 1.0f;
        std::vector<ProfilerGPUTimingPass> Passes;
    };

    struct ProfilerSimulationPhaseCumulative {
        std::string_view Name;
        uint64_t Invocations = 0;
        uint64_t TotalNanoseconds = 0;
    };

    struct ProfilerSimulationPhaseDelta {
        std::string Name;
        uint64_t DeltaInvocations = 0;
        double DeltaMilliseconds = 0.0;
    };

    struct ProfilerPhysicsTelemetrySnapshot {
        uint32_t LastUpdateErrorFlags = 0;
        uint64_t TotalSteps = 0;
        uint64_t ManifoldCacheFullCount = 0;
        uint64_t BodyPairCacheFullCount = 0;
        uint64_t ContactConstraintsFullCount = 0;
        uint64_t CookedShapeRestores = 0;
        float LastStepTimeMs = 0.0f;
        uint32_t LastActiveBodies = 0;
        uint32_t LastTotalBodies = 0;
        uint32_t BodyCapacity = 0;
        uint32_t MaxBodyPairs = 0;
        uint32_t MaxContactConstraints = 0;
        uint32_t ActiveBroadPhaseQueries = 0;
        uint64_t TempAllocatorCurrentBytes = 0;
        uint64_t TempAllocatorPeakBytes = 0;
        uint64_t TempAllocatorMallocFallbackCount = 0;
        bool Valid = false;
    };

    struct ProfilerFrameRecord {
        uint64_t FrameIndex = 0;
        int64_t FrameStartNs = 0;
        int64_t FrameEndNs = 0;
        double TotalCPUMs = 0.0;
        uint64_t DroppedEvents = 0;
        std::vector<ProfilerScopeSample> Scopes;
        std::vector<ProfilerCounterSample> Counters;
        std::vector<std::pair<uint32_t, std::string>> ThreadNames;
        std::vector<ProfilerSimulationPhaseDelta> SimulationPhases;
        ProfilerPhysicsTelemetrySnapshot PhysicsTelemetry{};
        bool HasGPUTiming = false;
        ProfilerGPUTimingFrame GPUTiming{};
    };

    class ProfilerSession {
    public:
        static constexpr size_t RingSlotCapacity = 8192;
        static constexpr size_t FrameHistoryCapacity = 240;

        KITE_API static ProfilerSession& Get();
        KITE_API static const std::atomic<bool>& EnabledFlag() noexcept;

        static bool IsEnabledFast() noexcept {
            return EnabledFlag().load(std::memory_order_relaxed);
        }

        KITE_API void SetEnabled(bool enabled);
        KITE_API bool IsEnabled() const noexcept;
        KITE_API void SetPaused(bool paused);
        KITE_API bool IsPaused() const noexcept;

        KITE_API const char* InternName(std::string_view text);
        KITE_API void SetThreadName(std::string_view name);

        KITE_API void EmitScopeBegin(const char* internedName, const char* internedCategory) noexcept;
        KITE_API void EmitScopeEnd() noexcept;
        KITE_API void EmitCounter(const char* internedName, double value) noexcept;

        KITE_API void BeginFrame(uint64_t frameIndex);
        KITE_API void EndFrame();

        KITE_API bool AttachGPUTimingFrame(const ProfilerGPUTimingFrame& gpuFrame);
        KITE_API void IngestSimulationPhases(uint64_t frameIndex,
                                             const ProfilerSimulationPhaseCumulative* phases,
                                             size_t count);
        KITE_API void AttachPhysicsTelemetry(uint64_t frameIndex,
                                             const ProfilerPhysicsTelemetrySnapshot& telemetry);

        KITE_API uint64_t GetCurrentFrameIndex() const noexcept;
        KITE_API uint64_t GetTotalDroppedEvents() const noexcept;
        KITE_API bool GetFrameByIndex(uint64_t frameIndex, ProfilerFrameRecord& outRecord) const;
        KITE_API std::vector<ProfilerFrameRecord> GetRecentFrames(size_t maxCount = FrameHistoryCapacity) const;

        KITE_API void ClearHistory();
        KITE_API void Shutdown();

        KITE_API bool ExportChromeTraceJson(const std::filesystem::path& outputPath) const;
        KITE_API bool ExportSummaryJson(const std::filesystem::path& outputPath) const;

    private:
        ProfilerSession() = default;
        ~ProfilerSession() = default;
        ProfilerSession(const ProfilerSession&) = delete;
        ProfilerSession& operator=(const ProfilerSession&) = delete;
    };

    class ScopedProfileZone {
    public:
        ScopedProfileZone(const char* internedName, const char* internedCategory) noexcept
            : ScopedProfileZone(internedName, internedCategory, ProfilerSession::IsEnabledFast()) {}

        ScopedProfileZone(const char* internedName, const char* internedCategory, bool active) noexcept
            : m_Active(active) {
            if (m_Active) {
                ProfilerSession::Get().EmitScopeBegin(internedName, internedCategory);
            }
        }

        ~ScopedProfileZone() noexcept {
            if (m_Active) {
                ProfilerSession::Get().EmitScopeEnd();
            }
        }

        ScopedProfileZone(const ScopedProfileZone&) = delete;
        ScopedProfileZone& operator=(const ScopedProfileZone&) = delete;

    private:
        bool m_Active = false;
    };

    namespace Detail {
        template<size_t N>
        inline const char* ResolveInternedLiteral(std::atomic<const char*>& cache, const char (&text)[N]) noexcept {
            const char* ptr = cache.load(std::memory_order_acquire);
            if (ptr) {
                return ptr;
            }
            ptr = ProfilerSession::Get().InternName(std::string_view(text, N > 0 ? N - 1 : 0));
            cache.store(ptr, std::memory_order_release);
            return ptr;
        }
    } // namespace Detail

} // namespace Kite

#define KITE_PROFILE_CONCAT_INNER(a, b) a##b
#define KITE_PROFILE_CONCAT(a, b) KITE_PROFILE_CONCAT_INNER(a, b)

#define KITE_PROFILE_FRAME(frameIdx) \
    do { ::Kite::ProfilerSession::Get().BeginFrame(static_cast<uint64_t>(frameIdx)); } while (false)

#define KITE_PROFILE_THREAD(name) \
    do { ::Kite::ProfilerSession::Get().SetThreadName(name); } while (false)

#define KITE_PROFILE_SCOPE_CAT(name, category) \
    const bool KITE_PROFILE_CONCAT(_kiteProfActive_, __LINE__) = ::Kite::ProfilerSession::IsEnabledFast(); \
    const char* KITE_PROFILE_CONCAT(_kiteProfName_, __LINE__) = nullptr; \
    const char* KITE_PROFILE_CONCAT(_kiteProfCat_, __LINE__) = nullptr; \
    if (KITE_PROFILE_CONCAT(_kiteProfActive_, __LINE__)) { \
        static ::std::atomic<const char*> KITE_PROFILE_CONCAT(_kiteProfNameCache_, __LINE__){ nullptr }; \
        static ::std::atomic<const char*> KITE_PROFILE_CONCAT(_kiteProfCatCache_, __LINE__){ nullptr }; \
        KITE_PROFILE_CONCAT(_kiteProfName_, __LINE__) = ::Kite::Detail::ResolveInternedLiteral( \
            KITE_PROFILE_CONCAT(_kiteProfNameCache_, __LINE__), name); \
        KITE_PROFILE_CONCAT(_kiteProfCat_, __LINE__) = ::Kite::Detail::ResolveInternedLiteral( \
            KITE_PROFILE_CONCAT(_kiteProfCatCache_, __LINE__), category); \
    } \
    ::Kite::ScopedProfileZone KITE_PROFILE_CONCAT(_kiteProfZone_, __LINE__)( \
        KITE_PROFILE_CONCAT(_kiteProfName_, __LINE__), \
        KITE_PROFILE_CONCAT(_kiteProfCat_, __LINE__), \
        KITE_PROFILE_CONCAT(_kiteProfActive_, __LINE__))

#define KITE_PROFILE_SCOPE(name) KITE_PROFILE_SCOPE_CAT(name, "Engine")

#define KITE_PROFILE_SCOPE_DYNAMIC_CAT(name, category) \
    const bool KITE_PROFILE_CONCAT(_kiteProfDynActive_, __LINE__) = ::Kite::ProfilerSession::IsEnabledFast(); \
    const char* KITE_PROFILE_CONCAT(_kiteProfDynName_, __LINE__) = nullptr; \
    const char* KITE_PROFILE_CONCAT(_kiteProfDynCat_, __LINE__) = nullptr; \
    if (KITE_PROFILE_CONCAT(_kiteProfDynActive_, __LINE__)) { \
        KITE_PROFILE_CONCAT(_kiteProfDynName_, __LINE__) = ::Kite::ProfilerSession::Get().InternName(name); \
        KITE_PROFILE_CONCAT(_kiteProfDynCat_, __LINE__) = ::Kite::ProfilerSession::Get().InternName(category); \
    } \
    ::Kite::ScopedProfileZone KITE_PROFILE_CONCAT(_kiteProfDynZone_, __LINE__)( \
        KITE_PROFILE_CONCAT(_kiteProfDynName_, __LINE__), \
        KITE_PROFILE_CONCAT(_kiteProfDynCat_, __LINE__), \
        KITE_PROFILE_CONCAT(_kiteProfDynActive_, __LINE__))

#define KITE_PROFILE_SCOPE_DYNAMIC(name) KITE_PROFILE_SCOPE_DYNAMIC_CAT(name, "Engine")

#define KITE_PROFILE_COUNTER(name, value) \
    do { \
        if (::Kite::ProfilerSession::IsEnabledFast()) { \
            static ::std::atomic<const char*> KITE_PROFILE_CONCAT(_kiteProfCounterCache_, __LINE__){ nullptr }; \
            const char* KITE_PROFILE_CONCAT(_kiteProfCounterPtr_, __LINE__) = \
                ::Kite::Detail::ResolveInternedLiteral(KITE_PROFILE_CONCAT(_kiteProfCounterCache_, __LINE__), name); \
            ::Kite::ProfilerSession::Get().EmitCounter( \
                KITE_PROFILE_CONCAT(_kiteProfCounterPtr_, __LINE__), static_cast<double>(value)); \
        } \
    } while (false)

#define KITE_PROFILE_COUNTER_DYNAMIC(name, value) \
    do { \
        if (::Kite::ProfilerSession::IsEnabledFast()) { \
            const char* KITE_PROFILE_CONCAT(_kiteProfDynCounterPtr_, __LINE__) = \
                ::Kite::ProfilerSession::Get().InternName(name); \
            ::Kite::ProfilerSession::Get().EmitCounter( \
                KITE_PROFILE_CONCAT(_kiteProfDynCounterPtr_, __LINE__), static_cast<double>(value)); \
        } \
    } while (false)

#else

#define KITE_PROFILE_FRAME(frameIdx) ((void)0)
#define KITE_PROFILE_SCOPE(name) ((void)0)
#define KITE_PROFILE_SCOPE_CAT(name, category) ((void)0)
#define KITE_PROFILE_SCOPE_DYNAMIC(name) ((void)0)
#define KITE_PROFILE_SCOPE_DYNAMIC_CAT(name, category) ((void)0)
#define KITE_PROFILE_THREAD(name) ((void)0)
#define KITE_PROFILE_COUNTER(name, value) ((void)0)
#define KITE_PROFILE_COUNTER_DYNAMIC(name, value) ((void)0)

#endif
