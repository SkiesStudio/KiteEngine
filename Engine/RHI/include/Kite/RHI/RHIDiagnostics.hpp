#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <NRI.h>
#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace Kite::RHI {
    // Process-wide, including startup rollback and asynchronous native callbacks.
    KITE_API uint64_t GetRHIValidationErrorCount() noexcept;

    struct RHIGPUBreadcrumbQueueSummary {
        RHIQueueType Queue = RHIQueueType::Graphics;
        uint32_t LastStampedMarker = 0;
        uint32_t LastCompletedMarker = 0;
        uint64_t LastFrameIndex = 0;
        std::string LastStampedPass;
        std::string LastCompletedPass;
        std::string ActiveIncompletePass;
    };

    struct RHIGPUBreadcrumbReport {
        bool Valid = false;
        uint64_t DeviceEpoch = 0;
        std::array<RHIGPUBreadcrumbQueueSummary, 3> Queues{};

        KITE_API std::string FormatSummary() const;
    };

    class RHIGPUBreadcrumbTracker {
    public:
        static constexpr uint32_t kRingSlots = 512u;

        RHIGPUBreadcrumbTracker() = default;
        ~RHIGPUBreadcrumbTracker() = default;
        RHIGPUBreadcrumbTracker(const RHIGPUBreadcrumbTracker&) = delete;
        RHIGPUBreadcrumbTracker& operator=(const RHIGPUBreadcrumbTracker&) = delete;

        KITE_API bool Init(nri::Device* device, const nri::CoreInterface& core);
        KITE_API void Shutdown(const nri::CoreInterface& core);
        bool IsInitialized() const noexcept { return m_Initialized; }

        KITE_API uint32_t StampPassBegin(const nri::CoreInterface& core,
                                         nri::CommandBuffer* cmdBuf,
                                         RHIQueueType queue,
                                         std::string_view passName,
                                         uint64_t frameIndex);
        KITE_API uint32_t StampPassEnd(const nri::CoreInterface& core,
                                       nri::CommandBuffer* cmdBuf,
                                       RHIQueueType queue,
                                       std::string_view passName,
                                       uint64_t frameIndex);
        KITE_API RHIGPUBreadcrumbReport ReadbackReport(uint64_t deviceEpoch) const;

    private:
        struct SlotMeta {
            uint32_t Sequence = 0;
            uint64_t FrameIndex = 0;
            bool IsEnd = false;
            std::string PassName;
        };

        struct QueueRing {
            nri::Buffer* SourceBuf = nullptr;
            nri::Memory* SourceMem = nullptr;
            uint32_t* SourceMapped = nullptr;
            nri::Buffer* ReadbackBuf = nullptr;
            nri::Memory* ReadbackMem = nullptr;
            const uint32_t* ReadbackMapped = nullptr;
            uint32_t NextSequence = 1;
            std::array<SlotMeta, kRingSlots> Slots{};
            mutable std::mutex Mutex;
        };

        uint32_t StampInternal(const nri::CoreInterface& core,
                               nri::CommandBuffer* cmdBuf,
                               RHIQueueType queue,
                               std::string_view passName,
                               uint64_t frameIndex,
                               bool isEnd);

        bool m_Initialized = false;
        std::array<QueueRing, 3> m_Queues{};
    };
}
