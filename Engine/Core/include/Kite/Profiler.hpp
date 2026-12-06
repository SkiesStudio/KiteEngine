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

    struct MemoryTelemetrySnapshot;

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
        std::string Queue = "Graphics";
        double CPUTimeMs = 0.0;
        double GPUTimeMs = 0.0;
        uint32_t DrawCalls = 0;
        uint32_t IndirectDrawCalls = 0;
        uint32_t Dispatches = 0;
        uint64_t TrianglesSubmitted = 0;
        bool GPUValid = false;
    };

    struct ProfilerDeferredTileBinningSnapshot {
        uint32_t TotalTiles = 0;
        uint32_t SimpleTiles = 0;
        uint32_t ExtendedTiles = 0;
        uint32_t SkippedTiles = 0;
        uint32_t OverflowTiles = 0;
        uint32_t MaxTileCapacity = 0;
        uint32_t Flags = 0;
        bool Active = false;
        bool FallbackToFullExtended = false;
        bool Valid = false;
    };

    struct ProfilerGPUTimingFrame {
        uint64_t FrameIndex = 0;
        double TotalGPUTimeMs = 0.0;
        bool Valid = false;
        uint64_t VRAMCommittedBytes = 0;
        uint64_t VRAMBudgetBytes = 0;
        float TransientAliasingRatio = 1.0f;
        uint64_t TransientUnaliasedBytes = 0;
        uint64_t TransientAliasedBytes = 0;
        double AsyncQueueOverlapRatio = 0.0;
        double ExtractionMs = 0.0;
        double CommandRecordMs = 0.0;
        double WorkerJobMs = 0.0;
        double SimulationLodMs = 0.0;
        double PhysicsStepMs = 0.0;
        double VfxCpuMs = 0.0;
        ProfilerDeferredTileBinningSnapshot DeferredTileBinning{};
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

    struct ProfilerNaniteTelemetrySnapshot {
        uint64_t PagePoolUsedBytes = 0;
        uint64_t PagePoolBudgetBytes = 0;
        uint64_t TotalPagesRequested = 0;
        uint64_t TotalPagesUploaded = 0;
        uint64_t TotalPagesEvicted = 0;
        uint64_t StreamingAsyncCopiesCompleted = 0;
        uint64_t VirtualSplatBytes = 0;
        uint64_t VirtualSplatEvictions = 0;
        uint64_t TessellationDiceQueueBytes = 0;
        uint32_t EligibleVisDrawCount = 0;
        uint32_t DAGCandidateInstances = 0;
        uint32_t ResidentPages = 0;
        uint32_t WaitingDependencyPages = 0;
        uint32_t RegisteredStreamingAssets = 0;
        uint32_t VirtualSplatResidentPages = 0;
        uint32_t VirtualSplatCapacityPages = 0;
        uint32_t TessellatedInstanceCount = 0;
        bool Active = false;
        bool StreamingActive = false;
        bool TessellationActive = false;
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
        ProfilerNaniteTelemetrySnapshot NaniteTelemetry{};
        bool HasGPUTiming = false;
        ProfilerGPUTimingFrame GPUTiming{};
    };

    struct BenchmarkMetadata {
        std::string GpuName;
        std::string DriverVersion;
        uint64_t VramBytes = 0;
        std::string CpuName;
        std::string OsBuild;
        std::string Backend;
        std::string BuildConfig;
        std::string Resolution;
        float RenderScale = 1.0f;
        std::string QualityPreset;
        std::string CommitHash;
    };

    struct BenchmarkMetricSummary {
        double Min = 0.0;
        double P50 = 0.0;
        double P95 = 0.0;
        double P99 = 0.0;
        double Max = 0.0;
        double Avg = 0.0;
        uint64_t SampleCount = 0;
    };

    struct BenchmarkPassSummary {
        std::string Name;
        std::string Group;
        std::string Queue = "Graphics";
        double P50Ms = 0.0;
        double P95Ms = 0.0;
        double MaxMs = 0.0;
        double AvgMs = 0.0;
        uint64_t DrawCalls = 0;
        uint64_t IndirectDraws = 0;
        uint64_t Dispatches = 0;
        uint64_t Triangles = 0;
        uint64_t ValidFrames = 0;
    };

    class BenchmarkTelemetryAccumulator {
    public:
        BenchmarkTelemetryAccumulator() = default;
        ~BenchmarkTelemetryAccumulator() = default;

        KITE_API void Reset(const BenchmarkMetadata& metadata = {});
        KITE_API void SetMetadata(const BenchmarkMetadata& metadata);
        const BenchmarkMetadata& GetMetadata() const noexcept { return m_Metadata; }

        KITE_API void RecordFrame(const ProfilerFrameRecord& frame);
        KITE_API void RecordGPUTiming(const ProfilerGPUTimingFrame& gpuFrame);

        uint64_t GetFrameCount() const noexcept { return static_cast<uint64_t>(m_CPUSamples.size()); }
        uint64_t GetValidGPUFrameCount() const noexcept { return static_cast<uint64_t>(m_GPUSamples.size()); }

        KITE_API BenchmarkMetricSummary GetCPUSummary() const;
        KITE_API BenchmarkMetricSummary GetGPUSummary() const;
        KITE_API BenchmarkMetricSummary GetCommandRecordSummary() const;
        KITE_API BenchmarkMetricSummary GetExtractionSummary() const;
        KITE_API BenchmarkMetricSummary GetWorkerJobSummary() const;
        KITE_API BenchmarkMetricSummary GetSimulationLodSummary() const;
        KITE_API BenchmarkMetricSummary GetPhysicsStepSummary() const;
        KITE_API BenchmarkMetricSummary GetVfxCpuSummary() const;
        KITE_API double GetAverageAsyncQueueOverlapRatio() const noexcept;
        KITE_API std::vector<BenchmarkPassSummary> GetPassSummaries() const;

        KITE_API bool ExportSummaryJson(const std::filesystem::path& outputPath,
                                        const MemoryTelemetrySnapshot* memorySnapshot = nullptr,
                                        uint64_t droppedEvents = 0) const;

    private:
        struct SimPhaseAccum {
            std::string Name;
            uint64_t TotalInvocations = 0;
            double TotalMilliseconds = 0.0;
            uint64_t SampleCount = 0;
        };

        struct PassAccum {
            std::string Name;
            std::string Group;
            std::string Queue = "Graphics";
            std::vector<double> GpuSamplesMs;
            uint64_t DrawCalls = 0;
            uint64_t IndirectDraws = 0;
            uint64_t Dispatches = 0;
            uint64_t Triangles = 0;
        };

        BenchmarkMetadata m_Metadata{};
        std::vector<double> m_CPUSamples;
        std::vector<double> m_GPUSamples;
        std::vector<double> m_ExtractionSamples;
        std::vector<double> m_CommandRecordSamples;
        std::vector<double> m_WorkerJobSamples;
        std::vector<double> m_SimulationLodSamples;
        std::vector<double> m_PhysicsStepSamples;
        std::vector<double> m_VfxCpuSamples;
        std::vector<SimPhaseAccum> m_SimPhases;
        std::vector<PassAccum> m_PassAccum;
        ProfilerPhysicsTelemetrySnapshot m_LastPhysicsTelemetry{};
        ProfilerNaniteTelemetrySnapshot m_LastNaniteTelemetry{};
        ProfilerDeferredTileBinningSnapshot m_LastDeferredTileBinning{};
        double m_AsyncOverlapSum = 0.0;
        uint64_t m_AsyncOverlapCount = 0;
        uint64_t m_LastVRAMCommitted = 0;
        uint64_t m_LastVRAMBudget = 0;
        uint64_t m_LastTransientUnaliased = 0;
        uint64_t m_LastTransientAliased = 0;
        float m_LastAliasingRatio = 1.0f;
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
        KITE_API void AttachNaniteTelemetry(uint64_t frameIndex,
                                            const ProfilerNaniteTelemetrySnapshot& telemetry);

        KITE_API uint64_t GetCurrentFrameIndex() const noexcept;
        KITE_API uint64_t GetTotalDroppedEvents() const noexcept;
        KITE_API bool GetFrameByIndex(uint64_t frameIndex, ProfilerFrameRecord& outRecord) const;
        KITE_API std::vector<ProfilerFrameRecord> GetRecentFrames(size_t maxCount = FrameHistoryCapacity) const;

        KITE_API void ClearHistory();
        KITE_API void Shutdown();

        KITE_API void SetBenchmarkMetadata(const BenchmarkMetadata& metadata);
        KITE_API void BeginBenchmarkCapture(const BenchmarkMetadata& metadata = {});
        KITE_API void EndBenchmarkCapture();
        KITE_API bool IsBenchmarkCaptureActive() const noexcept;
        KITE_API uint64_t GetBenchmarkFrameCount() const noexcept;
        KITE_API BenchmarkMetricSummary GetBenchmarkCPUSummary() const;
        KITE_API BenchmarkMetricSummary GetBenchmarkGPUSummary() const;
        KITE_API BenchmarkMetricSummary GetBenchmarkCommandRecordSummary() const;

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
