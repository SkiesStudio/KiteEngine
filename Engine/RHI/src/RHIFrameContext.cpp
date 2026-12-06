#include <Kite/RHI/RHIFrameContext.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace Kite::RHI {
    struct RHIFrameContext::Storage {
        struct FrameSlot {
            RHICommandBuffer Commands;
            std::vector<RHICommandBuffer> ExtraGraphicsBatches;
            std::vector<RHICommandBuffer> ComputeBatches;
            size_t UsedExtraGraphics = 0;
            size_t UsedComputeBatches = 0;
            RHIQueueType ActiveQueue = RHIQueueType::Graphics;
            RHIDescriptorRing Descriptors;
            RHIBuffer Uniform, Upload;
            unsigned char* UniformData = nullptr;
            unsigned char* UploadData = nullptr;
            uint64_t UniformUsed = 0, UploadUsed = 0;
            uint32_t UniformAlignment = 256;
            std::vector<RHIResourceLease> UniformViews;
            RHICompletionToken Completion, SubmissionFloor;
            std::vector<RHICompletionToken> FrameTokens;
            RHICompletionToken LastAsyncComputeToken{};
            uint64_t LastGraphicsWaitedComputeValue = 0;
            std::vector<RHIQueueWaitDesc> PendingWaits[3]{};
            RHICommandCounters AccumulatedCounters{};
            uint32_t AsyncComputeBatchCount = 0;
            uint32_t CrossQueueFenceWaits = 0;
            bool Active = false, Sealed = false;
            RHICommandBuffer* CurrentCommands() {
                if (ActiveQueue == RHIQueueType::AsyncCompute && UsedComputeBatches > 0) {
                    return &ComputeBatches[UsedComputeBatches - 1];
                }
                if (UsedExtraGraphics > 0) {
                    return &ExtraGraphicsBatches[UsedExtraGraphics - 1];
                }
                return &Commands;
            }
            const RHICommandBuffer* CurrentCommands() const {
                if (ActiveQueue == RHIQueueType::AsyncCompute && UsedComputeBatches > 0) {
                    return &ComputeBatches[UsedComputeBatches - 1];
                }
                if (UsedExtraGraphics > 0) {
                    return &ExtraGraphicsBatches[UsedExtraGraphics - 1];
                }
                return &Commands;
            }
            bool AllTokensCompleted(RHIDevice& device) const {
                if (Completion && !device.IsCompleted(Completion)) return false;
                for (const auto& t : FrameTokens) {
                    if (t && !device.IsCompleted(t)) return false;
                }
                return true;
            }
            bool WaitAllTokens(RHIDevice& device, uint32_t timeoutMilliseconds) const {
                if (Completion && !device.WaitForCompletion(Completion, timeoutMilliseconds)) return false;
                for (const auto& t : FrameTokens) {
                    if (t && !device.WaitForCompletion(t, timeoutMilliseconds)) return false;
                }
                return true;
            }
            bool ResetAllCommands() {
                if (!Commands.Reset(false)) return false;
                for (auto& extra : ExtraGraphicsBatches) {
                    if (extra.IsValid() && !extra.Reset(false)) return false;
                }
                for (auto& comp : ComputeBatches) {
                    if (comp.IsValid() && !comp.Reset(false)) return false;
                }
                return true;
            }
            void AccumulateCountersFrom(const RHICommandBuffer& cb) {
                const auto& c = cb.GetCounters();
                AccumulatedCounters.DrawCalls += c.DrawCalls;
                AccumulatedCounters.IndirectDrawCalls += c.IndirectDrawCalls;
                AccumulatedCounters.Dispatches += c.Dispatches;
                AccumulatedCounters.TrianglesSubmitted += c.TrianglesSubmitted;
                AccumulatedCounters.PrimitivesSubmitted += c.PrimitivesSubmitted;
            }
            void Unmap() {
                if (UniformData) Uniform.Unmap();
                if (UploadData) Upload.Unmap();
                UniformData = UploadData = nullptr;
            }
            ~FrameSlot() { Unmap(); }
            RHIFrameRange Write(RHIBuffer& buffer, unsigned char* destination, uint64_t& used,
                                const void* data, uint64_t size, uint32_t alignment) {
                auto* activeCmd = CurrentCommands();
                if (!Active || !activeCmd || !activeCmd->IsRecording() || !destination || !data || !size || !alignment ||
                    used > UINT64_MAX - (alignment - 1)) return {};
                const uint64_t offset = (used + alignment - 1) / alignment * alignment;
                if (offset > buffer.GetDesc().Size || size > buffer.GetDesc().Size - offset) return {};
                std::memcpy(destination + offset, data, static_cast<size_t>(size));
                used = offset + size;
                return {buffer.GetNative(), buffer.GetCBV(), offset, size};
            }
        };
        std::vector<std::unique_ptr<FrameSlot>> Slots;
        size_t ActiveSlot = 0;
        bool HasBegun = false;
        FrameSlot& Active() { return *Slots[ActiveSlot]; }
        const FrameSlot& Active() const { return *Slots[ActiveSlot]; }
    };
    RHIFrameContext::RHIFrameContext() = default;
    RHIFrameContext::~RHIFrameContext() = default;
    RHIFrameContext::RHIFrameContext(RHIFrameContext&&) noexcept = default;
    RHIFrameContext& RHIFrameContext::operator=(RHIFrameContext&&) noexcept = default;
    bool RHIFrameContext::Init(uint32_t uniformBytes, uint32_t uploadBytes, uint32_t framesInFlight) {
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources() || !uniformBytes || !uploadBytes) return false;
        auto candidate = std::make_unique<Storage>();
        const auto& desc = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice());
        if (uniformBytes > desc.memory.constantBufferMaxRange) return false;
        const uint32_t slotCount = std::max(1u, framesInFlight);
        candidate->Slots.reserve(slotCount);
        for (uint32_t i = 0; i < slotCount; ++i) {
            auto slot = std::make_unique<Storage::FrameSlot>();
            slot->UniformAlignment = desc.memoryAlignment.constantBufferOffset;
            RHIDescriptorRingDesc ringDesc{};
            ringDesc.PoolDesc = RHIDescriptorPoolDesc{};
            ringDesc.MinSlots = 2;
            ringDesc.MaxSlots = 4;
            ringDesc.LinearResetOnAcquire = true;
            ringDesc.DebugName = slotCount > 1
                ? ("FrameDescriptorRing_S" + std::to_string(i))
                : "FrameDescriptorRing";
            RHIBufferDesc upload;
            upload.Size = uploadBytes;
            upload.MemoryLocation = RHIMemoryLocation::HostUpload;
            upload.DebugName = "Frame uploads";
            if (!slot->Commands.Init() || !slot->Descriptors.Init(ringDesc) ||
                !slot->Uniform.Init(RHIBufferDesc::Constant(uniformBytes, RHIMemoryLocation::HostUpload, "Frame uniforms")) ||
                !slot->Upload.Init(upload)) {
                return false;
            }
            candidate->Slots.push_back(std::move(slot));
        }
        m_Storage = std::move(candidate); return true;
    }
    bool RHIFrameContext::Begin(uint32_t timeoutMilliseconds) {
        auto& device = RHIDevice::Get();
        if (!m_Storage || m_Storage->Slots.empty() || m_Storage->Active().Active || !device.CanSubmit()) return false;
        if (m_Storage->Slots.size() == 1) {
            auto& frame = *m_Storage->Slots[0];
            if (!frame.WaitAllTokens(device, timeoutMilliseconds)) return false;
        } else {
            device.PollCompletedSubmissions();
            const size_t startStep = m_Storage->HasBegun ? 1 : 0;
            size_t chosen = m_Storage->Slots.size();
            for (size_t offset = 0; offset < m_Storage->Slots.size(); ++offset) {
                const size_t idx = (m_Storage->ActiveSlot + startStep + offset) % m_Storage->Slots.size();
                const auto& candidate = *m_Storage->Slots[idx];
                if (!candidate.Active && candidate.AllTokensCompleted(device)) {
                    chosen = idx;
                    break;
                }
            }
            if (chosen == m_Storage->Slots.size()) {
                chosen = (m_Storage->ActiveSlot + startStep) % m_Storage->Slots.size();
                auto& candidate = *m_Storage->Slots[chosen];
                if (candidate.Active || !candidate.WaitAllTokens(device, timeoutMilliseconds)) {
                    return false;
                }
            }
            m_Storage->ActiveSlot = chosen;
        }
        m_Storage->HasBegun = true;
        auto& frame = m_Storage->Active();
        if (!frame.ResetAllCommands()) return false;
        frame.UsedExtraGraphics = 0;
        frame.UsedComputeBatches = 0;
        frame.ActiveQueue = RHIQueueType::Graphics;
        frame.AccumulatedCounters = {};
        frame.AsyncComputeBatchCount = 0;
        frame.CrossQueueFenceWaits = 0;
        frame.FrameTokens.clear();
        frame.LastAsyncComputeToken = {};
        frame.LastGraphicsWaitedComputeValue = 0;
        for (auto& pw : frame.PendingWaits) pw.clear();
        frame.UniformViews.clear();
        device.GetResources().CollectAfterDrain();
        if (!frame.Descriptors.EnsureIdleSlot(true)) return false;
        auto* activeDescriptors = frame.Descriptors.GetActivePool();
        if (!activeDescriptors || !activeDescriptors->IsValid()) return false;
        if (!device.GetResources().SetBufferState(frame.Uniform.AcquireLease(), {nri::AccessBits::HOST_WRITE, nri::StageBits::HOST}) ||
            !device.GetResources().SetBufferState(frame.Upload.AcquireLease(), {nri::AccessBits::HOST_WRITE, nri::StageBits::HOST})) return false;
        frame.UniformData = static_cast<unsigned char*>(frame.Uniform.Map());
        frame.UploadData = static_cast<unsigned char*>(frame.Upload.Map());
        if (!frame.UniformData || !frame.UploadData || !frame.Commands.Begin(activeDescriptors->GetNative())) {
            frame.Unmap(); return false;
        }
        frame.UniformUsed = frame.UploadUsed = 0;
        frame.SubmissionFloor = device.GetLastSubmittedToken(RHIQueueType::Graphics);
        frame.Completion = {}; frame.Active = true; frame.Sealed = false; return true;
    }
    RHIFrameRange RHIFrameContext::WriteUniform(const void* data, uint64_t size) {
        if (!m_Storage) return {};
        auto& frame = m_Storage->Active();
        auto range = frame.Write(frame.Uniform, frame.UniformData, frame.UniformUsed, data, size, frame.UniformAlignment);
        if (!range) return {};
        const auto alignment = frame.UniformAlignment;
        const auto viewSize = (size + alignment - 1) / alignment * alignment;
        if (viewSize > frame.Uniform.GetDesc().Size - range.Offset) return {};
        frame.UniformUsed = range.Offset + viewSize;
        nri::BufferViewDesc desc{}; desc.buffer = range.Buffer; desc.type = nri::BufferView::CONSTANT_BUFFER;
        desc.offset = range.Offset; desc.size = viewSize;
        auto& device = RHIDevice::Get(); const auto core = device.GetNRICore();
        nri::Descriptor* view = nullptr;
        if (ScopedRHIFault::Invoke("CreateFrameUniformView", [&] { return core.CreateBufferView(desc, view); }) != nri::Result::SUCCESS || !view) return {};
        auto lease = device.GetResources().PublishBufferCBV("Frame uniform range",view,frame.Uniform.AcquireLease(),
            [core, view] { core.DestroyDescriptor(view); });
        if (!lease) { core.DestroyDescriptor(view); return {}; }
        frame.UniformViews.push_back(std::move(lease)); range.Descriptor = view; return range;
    }
    RHIFrameRange RHIFrameContext::WriteUpload(const void* data, uint64_t size, uint32_t alignment) {
        if (!m_Storage) return {};
        auto& frame = m_Storage->Active();
        return frame.Write(frame.Upload, frame.UploadData, frame.UploadUsed, data, size, alignment);
    }
    void RHIFrameContext::AddPendingWaits(RHIQueueType queue, const std::vector<RHIQueueWaitDesc>& waits) {
        if (!m_Storage || waits.empty()) return;
        const RHIQueueType normalized = (queue == RHIQueueType::AsyncCompute) ? RHIQueueType::AsyncCompute : RHIQueueType::Graphics;
        auto& dst = m_Storage->Active().PendingWaits[static_cast<size_t>(normalized)];
        dst.insert(dst.end(), waits.begin(), waits.end());
    }

    RHICommandBuffer* RHIFrameContext::SwitchQueue(RHIQueueType targetQueue,
                                                   const std::vector<RHIQueueWaitDesc>& waits,
                                                   RHICompletionToken* outSubmittedPrevToken) {
        if (outSubmittedPrevToken) *outSubmittedPrevToken = {};
        if (!m_Storage || !m_Storage->Active().Active) return nullptr;
        auto& frame = m_Storage->Active();
        auto& device = RHIDevice::Get();
        RHIQueueType effectiveTarget = (targetQueue == RHIQueueType::AsyncCompute && device.HasHardwareComputeQueue())
            ? RHIQueueType::AsyncCompute
            : RHIQueueType::Graphics;

        auto* activeCmd = frame.CurrentCommands();
        if (!activeCmd || !activeCmd->IsRecording()) return nullptr;
        frame.AccumulateCountersFrom(*activeCmd);
        if (!activeCmd->End()) return nullptr;

        const size_t curIdx = static_cast<size_t>(frame.ActiveQueue);
        for (const auto& w : frame.PendingWaits[curIdx]) {
            if (frame.ActiveQueue == RHIQueueType::Graphics &&
                w.Fence == device.GetQueueTimelineFence(RHIQueueType::AsyncCompute) &&
                w.Value > frame.LastGraphicsWaitedComputeValue) {
                frame.LastGraphicsWaitedComputeValue = w.Value;
            }
        }
        RHICompletionToken prevToken{};
        if (!device.SubmitWithWaits({activeCmd->GetNative()}, device.GetQueue(frame.ActiveQueue), frame.PendingWaits[curIdx], &prevToken)) {
            return nullptr;
        }
        frame.CrossQueueFenceWaits += static_cast<uint32_t>(frame.PendingWaits[curIdx].size());
        frame.PendingWaits[curIdx].clear();
        if (frame.ActiveQueue == RHIQueueType::AsyncCompute) {
            ++frame.AsyncComputeBatchCount;
            if (prevToken.Value > frame.LastAsyncComputeToken.Value) {
                frame.LastAsyncComputeToken = prevToken;
            }
        }
        frame.FrameTokens.push_back(prevToken);
        if (outSubmittedPrevToken) *outSubmittedPrevToken = prevToken;

        AddPendingWaits(effectiveTarget, waits);

        RHICommandBuffer* nextCmd = nullptr;
        if (effectiveTarget == RHIQueueType::AsyncCompute) {
            ++frame.UsedComputeBatches;
            if (frame.UsedComputeBatches > frame.ComputeBatches.size()) {
                RHICommandBuffer cb;
                if (!cb.Init(device.GetComputeQueue())) return nullptr;
                frame.ComputeBatches.push_back(std::move(cb));
            }
            nextCmd = &frame.ComputeBatches[frame.UsedComputeBatches - 1];
        } else {
            ++frame.UsedExtraGraphics;
            if (frame.UsedExtraGraphics > frame.ExtraGraphicsBatches.size()) {
                RHICommandBuffer cb;
                if (!cb.Init(device.GetGraphicsQueue())) return nullptr;
                frame.ExtraGraphicsBatches.push_back(std::move(cb));
            }
            nextCmd = &frame.ExtraGraphicsBatches[frame.UsedExtraGraphics - 1];
        }
        if (!nextCmd->Reset(false)) return nullptr;
        auto* activeDescriptors = frame.Descriptors.GetActivePool();
        if (!nextCmd->Begin(activeDescriptors ? activeDescriptors->GetNative() : nullptr)) return nullptr;
        frame.ActiveQueue = effectiveTarget;
        return nextCmd;
    }

    RHICommandBuffer* RHIFrameContext::FlushCurrentBatchAndWait(const std::vector<RHIQueueWaitDesc>& waits,
                                                                RHICompletionToken* outSubmittedToken) {
        if (!m_Storage || !m_Storage->Active().Active) return nullptr;
        return SwitchQueue(m_Storage->Active().ActiveQueue, waits, outSubmittedToken);
    }

    bool RHIFrameContext::End() {
        if (!m_Storage || !m_Storage->Active().Active) return false;
        auto& frame = m_Storage->Active();
        auto* activeCmd = frame.CurrentCommands();
        if (!activeCmd) return false;
        frame.Unmap();
        frame.Active = false;
        frame.AccumulateCountersFrom(*activeCmd);
        frame.Sealed = activeCmd->End();
        return frame.Sealed;
    }
    bool RHIFrameContext::Submit() {
        if (!m_Storage || !m_Storage->Active().Sealed) return false;
        auto& frame = m_Storage->Active();
        auto* activeCmd = frame.CurrentCommands();
        if (!activeCmd || !activeCmd->IsExecutable()) return false;
        auto& device = RHIDevice::Get();
        const size_t curIdx = static_cast<size_t>(frame.ActiveQueue);
        auto* compFence = (frame.ActiveQueue == RHIQueueType::Graphics)
            ? device.GetQueueTimelineFence(RHIQueueType::AsyncCompute)
            : nullptr;
        if (compFence) {
            for (const auto& w : frame.PendingWaits[curIdx]) {
                if (w.Fence == compFence && w.Value > frame.LastGraphicsWaitedComputeValue) {
                    frame.LastGraphicsWaitedComputeValue = w.Value;
                }
            }
            if (frame.LastAsyncComputeToken &&
                frame.LastAsyncComputeToken.Value > frame.LastGraphicsWaitedComputeValue) {
                frame.PendingWaits[curIdx].push_back({compFence, frame.LastAsyncComputeToken.Value, nri::StageBits::ALL});
                frame.LastGraphicsWaitedComputeValue = frame.LastAsyncComputeToken.Value;
            }
        }
        RHICompletionToken finalToken{};
        if (!device.SubmitWithWaits({activeCmd->GetNative()}, device.GetQueue(frame.ActiveQueue), frame.PendingWaits[curIdx], &finalToken)) {
            return false;
        }
        frame.CrossQueueFenceWaits += static_cast<uint32_t>(frame.PendingWaits[curIdx].size());
        frame.PendingWaits[curIdx].clear();
        if (frame.ActiveQueue == RHIQueueType::AsyncCompute) {
            ++frame.AsyncComputeBatchCount;
            if (finalToken.Value > frame.LastAsyncComputeToken.Value) {
                frame.LastAsyncComputeToken = finalToken;
            }
        }
        frame.FrameTokens.push_back(finalToken);
        if (finalToken && finalToken.Queue != RHIQueueType::Graphics) {
            RHICompletionToken gfxSyncToken{};
            if (auto* waitFence = device.GetQueueTimelineFence(finalToken.Queue)) {
                if (device.SubmitWithWaits({}, device.GetGraphicsQueue(), {{waitFence, finalToken.Value, nri::StageBits::ALL}}, &gfxSyncToken)) {
                    frame.LastGraphicsWaitedComputeValue = std::max(frame.LastGraphicsWaitedComputeValue, finalToken.Value);
                    frame.FrameTokens.push_back(gfxSyncToken);
                    finalToken = gfxSyncToken;
                }
            }
        }
        return AdoptSubmission(finalToken);
    }
    bool RHIFrameContext::AdoptSubmission(RHICompletionToken token) {
        auto& device = RHIDevice::Get();
        if (!m_Storage || !m_Storage->Active().Sealed || !token || token.Epoch != device.GetEpoch()) return false;
        auto& frame = m_Storage->Active();
        auto* activeCmd = frame.CurrentCommands();
        if (!activeCmd || activeCmd->IsExecutable()) return false;
        frame.Completion = token; frame.Sealed = false;
        frame.Descriptors.StampActiveCompletion(token);
        return true;
    }
    bool RHIFrameContext::Abandon() {
        if (!m_Storage) return true;
        auto& frame = m_Storage->Active();
        frame.Unmap();
        auto& device = RHIDevice::Get();
        bool result = true;
        if (!device.CanSubmit()) {
            if (!device.WaitIdle()) return false;
            for (auto& slot : m_Storage->Slots) {
                slot->Commands.Shutdown();
                for (auto& cb : slot->ExtraGraphicsBatches) cb.Shutdown();
                for (auto& cb : slot->ComputeBatches) cb.Shutdown();
            }
        } else {
            (void)frame.WaitAllTokens(device, 5000u);
            frame.FrameTokens.clear();
            frame.Completion = {};
            frame.LastAsyncComputeToken = {};
            frame.LastGraphicsWaitedComputeValue = 0;
            for (auto& pw : frame.PendingWaits) pw.clear();
            frame.UsedExtraGraphics = 0;
            frame.UsedComputeBatches = 0;
            frame.ActiveQueue = RHIQueueType::Graphics;
            result = frame.ResetAllCommands();
            if (!result) {
                (void)device.WaitIdle();
                result = frame.ResetAllCommands();
            }
        }
        frame.Active = frame.Sealed = false;
        return result;
    }
    RHICommandBuffer* RHIFrameContext::GetCommands() { return m_Storage ? m_Storage->Active().CurrentCommands() : nullptr; }
    RHIQueueType RHIFrameContext::GetActiveQueueType() const { return m_Storage ? m_Storage->Active().ActiveQueue : RHIQueueType::Graphics; }
    RHICommandCounters RHIFrameContext::GetTotalCounters() const {
        if (!m_Storage) return {};
        const auto& frame = m_Storage->Active();
        RHICommandCounters total = frame.AccumulatedCounters;
        if (frame.Active) {
            if (const auto* cur = frame.CurrentCommands()) {
                const auto& c = cur->GetCounters();
                total.DrawCalls += c.DrawCalls;
                total.IndirectDrawCalls += c.IndirectDrawCalls;
                total.Dispatches += c.Dispatches;
                total.TrianglesSubmitted += c.TrianglesSubmitted;
                total.PrimitivesSubmitted += c.PrimitivesSubmitted;
            }
        }
        return total;
    }
    uint32_t RHIFrameContext::GetAsyncComputeBatchCount() const { return m_Storage ? m_Storage->Active().AsyncComputeBatchCount : 0u; }
    uint32_t RHIFrameContext::GetCrossQueueFenceWaits() const { return m_Storage ? m_Storage->Active().CrossQueueFenceWaits : 0u; }
    RHIDescriptorPool* RHIFrameContext::GetDescriptors() { return m_Storage ? m_Storage->Active().Descriptors.GetActivePool() : nullptr; }
    RHICompletionToken RHIFrameContext::GetCompletion() const { return m_Storage ? m_Storage->Active().Completion : RHICompletionToken{}; }
    uint32_t RHIFrameContext::GetSlotCount() const { return m_Storage ? static_cast<uint32_t>(m_Storage->Slots.size()) : 0u; }
    uint32_t RHIFrameContext::GetActiveSlotIndex() const { return m_Storage ? static_cast<uint32_t>(m_Storage->ActiveSlot) : 0u; }
}
