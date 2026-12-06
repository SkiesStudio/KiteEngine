#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/Log.hpp>

#include <atomic>
#include <cstring>
#include <sstream>

namespace Kite::RHI {
    namespace {
        constexpr uint64_t kRingByteSize = static_cast<uint64_t>(RHIGPUBreadcrumbTracker::kRingSlots) * sizeof(uint32_t);

        size_t QueueToIndex(RHIQueueType queue) noexcept {
            const auto idx = static_cast<size_t>(queue);
            return idx < 3u ? idx : 0u;
        }

        const char* QueueName(RHIQueueType queue) noexcept {
            switch (queue) {
                case RHIQueueType::Graphics:     return "Graphics";
                case RHIQueueType::AsyncCompute: return "AsyncCompute";
                case RHIQueueType::AsyncCopy:    return "AsyncCopy";
                default:                         return "Graphics";
            }
        }

        bool CreateMappedRingBuffer(nri::Device& device,
                                    const nri::CoreInterface& core,
                                    nri::MemoryLocation memLoc,
                                    const char* debugName,
                                    nri::Buffer*& outBuffer,
                                    nri::Memory*& outMemory,
                                    void*& outMapped) {
            outBuffer = nullptr;
            outMemory = nullptr;
            outMapped = nullptr;

            nri::BufferDesc bufDesc{};
            bufDesc.size = kRingByteSize;
            bufDesc.usage = nri::BufferUsageBits::NONE;
            if (core.CreateBuffer(device, bufDesc, outBuffer) != nri::Result::SUCCESS || !outBuffer) {
                return false;
            }

            nri::MemoryDesc memDesc{};
            core.GetBufferMemoryDesc(*outBuffer, memLoc, memDesc);
            if (memDesc.size == 0ull) {
                core.DestroyBuffer(outBuffer);
                outBuffer = nullptr;
                return false;
            }

            nri::AllocateMemoryDesc allocDesc{};
            allocDesc.size = memDesc.size;
            allocDesc.type = memDesc.type;
            if (core.AllocateMemory(device, allocDesc, outMemory) != nri::Result::SUCCESS || !outMemory) {
                core.DestroyBuffer(outBuffer);
                outBuffer = nullptr;
                return false;
            }

            nri::BindBufferMemoryDesc bindDesc{outBuffer, outMemory, 0ull};
            if (core.BindBufferMemory(&bindDesc, 1u) != nri::Result::SUCCESS) {
                core.FreeMemory(outMemory);
                core.DestroyBuffer(outBuffer);
                outMemory = nullptr;
                outBuffer = nullptr;
                return false;
            }

            if (debugName && core.SetDebugName) {
                core.SetDebugName(outBuffer, debugName);
            }

            outMapped = core.MapBuffer(*outBuffer, 0ull, kRingByteSize);
            if (!outMapped) {
                core.FreeMemory(outMemory);
                core.DestroyBuffer(outBuffer);
                outMemory = nullptr;
                outBuffer = nullptr;
                return false;
            }
            return true;
        }

        void DestroyMappedRingBuffer(const nri::CoreInterface& core,
                                     nri::Buffer*& buffer,
                                     nri::Memory*& memory,
                                     bool mapped) {
            if (buffer && mapped && core.UnmapBuffer) {
                core.UnmapBuffer(*buffer);
            }
            if (buffer && core.DestroyBuffer) {
                core.DestroyBuffer(buffer);
            }
            if (memory && core.FreeMemory) {
                core.FreeMemory(memory);
            }
            buffer = nullptr;
            memory = nullptr;
        }
    } // namespace

    std::string RHIGPUBreadcrumbReport::FormatSummary() const {
        if (!Valid) {
            return "Breadcrumbs=Unavailable";
        }
        std::ostringstream oss;
        oss << "Epoch=" << DeviceEpoch;
        for (const auto& q : Queues) {
            oss << " | " << QueueName(q.Queue) << "[";
            if (q.LastCompletedMarker > 0u) {
                oss << "done=" << (q.LastCompletedPass.empty() ? "<unnamed>" : q.LastCompletedPass)
                    << "(f=" << q.LastFrameIndex << ",#" << q.LastCompletedMarker << ")";
            } else {
                oss << "done=none";
            }
            if (q.LastStampedMarker > q.LastCompletedMarker) {
                oss << ",stamped=" << (q.LastStampedPass.empty() ? "<unnamed>" : q.LastStampedPass)
                    << "(#" << q.LastStampedMarker << ")";
            }
            if (!q.ActiveIncompletePass.empty()) {
                oss << ",ACTIVE=" << q.ActiveIncompletePass;
            }
            oss << "]";
        }
        return oss.str();
    }

    bool RHIGPUBreadcrumbTracker::Init(nri::Device* device, const nri::CoreInterface& core) {
        if (m_Initialized) {
            Shutdown(core);
        }
        if (!device || !core.CreateBuffer || !core.GetBufferMemoryDesc || !core.AllocateMemory ||
            !core.BindBufferMemory || !core.MapBuffer || !core.UnmapBuffer ||
            !core.DestroyBuffer || !core.FreeMemory || !core.CmdCopyBuffer) {
            return false;
        }

        static constexpr const char* kSrcNames[3] = {
            "KiteBreadcrumbSrc_Graphics",
            "KiteBreadcrumbSrc_AsyncCompute",
            "KiteBreadcrumbSrc_AsyncCopy"
        };
        static constexpr const char* kDstNames[3] = {
            "KiteBreadcrumbDst_Graphics",
            "KiteBreadcrumbDst_AsyncCompute",
            "KiteBreadcrumbDst_AsyncCopy"
        };

        for (size_t i = 0; i < 3u; ++i) {
            auto& ring = m_Queues[i];
            std::lock_guard<std::mutex> lock(ring.Mutex);
            void* srcPtr = nullptr;
            void* dstPtr = nullptr;
            if (!CreateMappedRingBuffer(*device, core, nri::MemoryLocation::HOST_UPLOAD, kSrcNames[i],
                                        ring.SourceBuf, ring.SourceMem, srcPtr) ||
                !CreateMappedRingBuffer(*device, core, nri::MemoryLocation::HOST_READBACK, kDstNames[i],
                                        ring.ReadbackBuf, ring.ReadbackMem, dstPtr)) {
                DestroyMappedRingBuffer(core, ring.SourceBuf, ring.SourceMem, srcPtr != nullptr);
                DestroyMappedRingBuffer(core, ring.ReadbackBuf, ring.ReadbackMem, dstPtr != nullptr);
                Shutdown(core);
                return false;
            }
            std::memset(srcPtr, 0, static_cast<size_t>(kRingByteSize));
            ring.SourceMapped = static_cast<uint32_t*>(srcPtr);
            ring.ReadbackMapped = static_cast<const uint32_t*>(dstPtr);
            ring.NextSequence = 1u;
            for (auto& s : ring.Slots) {
                s = {};
                s.PassName.reserve(64u);
            }
        }

        m_Initialized = true;
        return true;
    }

    void RHIGPUBreadcrumbTracker::Shutdown(const nri::CoreInterface& core) {
        for (size_t i = 0; i < 3u; ++i) {
            auto& ring = m_Queues[i];
            std::lock_guard<std::mutex> lock(ring.Mutex);
            DestroyMappedRingBuffer(core, ring.SourceBuf, ring.SourceMem, ring.SourceMapped != nullptr);
            DestroyMappedRingBuffer(core, ring.ReadbackBuf, ring.ReadbackMem, ring.ReadbackMapped != nullptr);
            ring.SourceMapped = nullptr;
            ring.ReadbackMapped = nullptr;
            ring.NextSequence = 1u;
            for (auto& s : ring.Slots) {
                s = {};
                s.PassName.reserve(64u);
            }
        }
        m_Initialized = false;
    }

    uint32_t RHIGPUBreadcrumbTracker::StampPassBegin(const nri::CoreInterface& core,
                                                     nri::CommandBuffer* cmdBuf,
                                                     RHIQueueType queue,
                                                     std::string_view passName,
                                                     uint64_t frameIndex) {
        return StampInternal(core, cmdBuf, queue, passName, frameIndex, false);
    }

    uint32_t RHIGPUBreadcrumbTracker::StampPassEnd(const nri::CoreInterface& core,
                                                   nri::CommandBuffer* cmdBuf,
                                                   RHIQueueType queue,
                                                   std::string_view passName,
                                                   uint64_t frameIndex) {
        return StampInternal(core, cmdBuf, queue, passName, frameIndex, true);
    }

    uint32_t RHIGPUBreadcrumbTracker::StampInternal(const nri::CoreInterface& core,
                                                    nri::CommandBuffer* cmdBuf,
                                                    RHIQueueType queue,
                                                    std::string_view passName,
                                                    uint64_t frameIndex,
                                                    bool isEnd) {
        if (!m_Initialized || !cmdBuf || !core.CmdCopyBuffer) {
            return 0u;
        }

        auto& ring = m_Queues[QueueToIndex(queue)];
        std::lock_guard<std::mutex> lock(ring.Mutex);
        if (!ring.SourceBuf || !ring.ReadbackBuf || !ring.SourceMapped) {
            return 0u;
        }

        if (ring.NextSequence == 0u) {
            ring.NextSequence = 1u;
        }
        const uint32_t seq = ring.NextSequence++;
        const uint32_t slot = (seq - 1u) % kRingSlots;
        auto& meta = ring.Slots[slot];
        meta.Sequence = seq;
        meta.FrameIndex = frameIndex;
        meta.IsEnd = isEnd;
        meta.PassName.assign(passName);
        ring.SourceMapped[slot] = seq;
        std::atomic_thread_fence(std::memory_order_release);

        const uint64_t offset = static_cast<uint64_t>(slot) * sizeof(uint32_t);
        core.CmdCopyBuffer(*cmdBuf, *ring.ReadbackBuf, offset, *ring.SourceBuf, offset, sizeof(uint32_t));
        return seq;
    }

    RHIGPUBreadcrumbReport RHIGPUBreadcrumbTracker::ReadbackReport(uint64_t deviceEpoch) const {
        RHIGPUBreadcrumbReport report{};
        report.DeviceEpoch = deviceEpoch;
        if (!m_Initialized) {
            return report;
        }

        report.Valid = true;
        std::atomic_thread_fence(std::memory_order_acquire);

        for (size_t qIdx = 0; qIdx < 3u; ++qIdx) {
            const auto& ring = m_Queues[qIdx];
            auto& out = report.Queues[qIdx];
            out.Queue = static_cast<RHIQueueType>(qIdx);

            std::lock_guard<std::mutex> lock(ring.Mutex);
            if (!ring.ReadbackMapped) {
                continue;
            }

            bool completedIsEnd = true;
            uint32_t bestIncompleteBeginSeq = UINT32_MAX;
            std::string bestIncompletePass;

            for (uint32_t i = 0; i < kRingSlots; ++i) {
                const SlotMeta& meta = ring.Slots[i];
                if (meta.Sequence == 0u) {
                    continue;
                }
                if (meta.Sequence > out.LastStampedMarker) {
                    out.LastStampedMarker = meta.Sequence;
                    out.LastStampedPass = meta.PassName;
                    if (out.LastCompletedMarker == 0u) {
                        out.LastFrameIndex = meta.FrameIndex;
                    }
                }
                const uint32_t gpuVal = ring.ReadbackMapped[i];
                if (gpuVal == meta.Sequence && meta.Sequence > out.LastCompletedMarker) {
                    out.LastCompletedMarker = meta.Sequence;
                    out.LastFrameIndex = meta.FrameIndex;
                    out.LastCompletedPass = meta.PassName;
                    completedIsEnd = meta.IsEnd;
                }
            }

            if (out.LastCompletedMarker > 0u && !completedIsEnd) {
                out.ActiveIncompletePass = out.LastCompletedPass;
            } else if (out.LastStampedMarker > out.LastCompletedMarker) {
                for (uint32_t i = 0; i < kRingSlots; ++i) {
                    const SlotMeta& meta = ring.Slots[i];
                    if (meta.Sequence > out.LastCompletedMarker && meta.Sequence < bestIncompleteBeginSeq) {
                        bestIncompleteBeginSeq = meta.Sequence;
                        bestIncompletePass = meta.PassName;
                    }
                }
                out.ActiveIncompletePass = !bestIncompletePass.empty() ? bestIncompletePass : out.LastStampedPass;
            }
        }
        return report;
    }
}
