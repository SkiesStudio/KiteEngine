#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <memory>
#include <vector>

namespace Kite::RHI {
    struct RHIFrameRange {
        nri::Buffer* Buffer = nullptr;
        // Uniform descriptors already include Offset; bind with dynamic offset 0.
        nri::Descriptor* Descriptor = nullptr;
        uint64_t Offset = 0, Size = 0;
        explicit operator bool() const { return Buffer != nullptr; }
    };

    // A slot owns every mutable arena it exposes. CPU writes are append-only
    // during recording and sealed before submission. Reuse requires completion.
    class RHIFrameContext {
    public:
        RHIFrameContext();
        ~RHIFrameContext();
        RHIFrameContext(RHIFrameContext&&) noexcept;
        RHIFrameContext& operator=(RHIFrameContext&&) noexcept;
        RHIFrameContext(const RHIFrameContext&) = delete;
        RHIFrameContext& operator=(const RHIFrameContext&) = delete;
        KITE_API bool Init(uint32_t uniformBytes = 65536, uint32_t uploadBytes = 1048576, uint32_t framesInFlight = 1);
        KITE_API bool Begin(uint32_t timeoutMilliseconds = 2000);
        KITE_API RHIFrameRange WriteUniform(const void* data, uint64_t size);
        KITE_API RHIFrameRange WriteUpload(const void* data, uint64_t size, uint32_t alignment = 16);
        KITE_API RHICommandBuffer* SwitchQueue(RHIQueueType targetQueue,
                                               const std::vector<RHIQueueWaitDesc>& waits = {},
                                               RHICompletionToken* outSubmittedPrevToken = nullptr);
        KITE_API RHICommandBuffer* FlushCurrentBatchAndWait(const std::vector<RHIQueueWaitDesc>& waits,
                                                            RHICompletionToken* outSubmittedToken = nullptr);
        KITE_API void AddPendingWaits(RHIQueueType queue, const std::vector<RHIQueueWaitDesc>& waits);
        KITE_API bool End();
        KITE_API bool Submit();
        KITE_API bool AdoptSubmission(RHICompletionToken token);
        KITE_API bool Abandon();
        KITE_API RHICommandBuffer* GetCommands();
        KITE_API RHIQueueType GetActiveQueueType() const;
        KITE_API RHICommandCounters GetTotalCounters() const;
        KITE_API uint32_t GetAsyncComputeBatchCount() const;
        KITE_API uint32_t GetCrossQueueFenceWaits() const;
        KITE_API RHIDescriptorPool* GetDescriptors();
        KITE_API RHICompletionToken GetCompletion() const;
        KITE_API uint32_t GetSlotCount() const;
        KITE_API uint32_t GetActiveSlotIndex() const;
    private:
        struct Storage;
        std::unique_ptr<Storage> m_Storage;
    };
}
