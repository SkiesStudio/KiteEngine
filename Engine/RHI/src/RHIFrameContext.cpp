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
            RHIDescriptorRing Descriptors;
            RHIBuffer Uniform, Upload;
            unsigned char* UniformData = nullptr;
            unsigned char* UploadData = nullptr;
            uint64_t UniformUsed = 0, UploadUsed = 0;
            uint32_t UniformAlignment = 256;
            std::vector<RHIResourceLease> UniformViews;
            RHICompletionToken Completion, SubmissionFloor;
            bool Active = false, Sealed = false;
            void Unmap() {
                if (UniformData) Uniform.Unmap();
                if (UploadData) Upload.Unmap();
                UniformData = UploadData = nullptr;
            }
            ~FrameSlot() { Unmap(); }
            RHIFrameRange Write(RHIBuffer& buffer, unsigned char* destination, uint64_t& used,
                                const void* data, uint64_t size, uint32_t alignment) {
                if (!Active || !Commands.IsRecording() || !destination || !data || !size || !alignment ||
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
            if (frame.Completion && !device.WaitForCompletion(frame.Completion, timeoutMilliseconds)) return false;
        } else {
            device.PollCompletedSubmissions();
            const size_t startStep = m_Storage->HasBegun ? 1 : 0;
            size_t chosen = m_Storage->Slots.size();
            for (size_t offset = 0; offset < m_Storage->Slots.size(); ++offset) {
                const size_t idx = (m_Storage->ActiveSlot + startStep + offset) % m_Storage->Slots.size();
                const auto& candidate = *m_Storage->Slots[idx];
                if (!candidate.Active && (!candidate.Completion || device.IsCompleted(candidate.Completion))) {
                    chosen = idx;
                    break;
                }
            }
            if (chosen == m_Storage->Slots.size()) {
                chosen = (m_Storage->ActiveSlot + startStep) % m_Storage->Slots.size();
                auto& candidate = *m_Storage->Slots[chosen];
                if (candidate.Active || (candidate.Completion && !device.WaitForCompletion(candidate.Completion, timeoutMilliseconds))) {
                    return false;
                }
            }
            m_Storage->ActiveSlot = chosen;
        }
        m_Storage->HasBegun = true;
        auto& frame = m_Storage->Active();
        if (!frame.Commands.Reset(false)) return false;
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
        frame.SubmissionFloor = device.GetLastSubmittedToken();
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
    bool RHIFrameContext::End() {
        if (!m_Storage || !m_Storage->Active().Active) return false;
        auto& frame = m_Storage->Active();
        frame.Unmap(); frame.Active = false;
        frame.Sealed = frame.Commands.End(); return frame.Sealed;
    }
    bool RHIFrameContext::Submit() {
        if (!m_Storage || !m_Storage->Active().Sealed || !m_Storage->Active().Commands.Submit()) return false;
        return AdoptSubmission(RHIDevice::Get().GetLastSubmittedToken());
    }
    bool RHIFrameContext::AdoptSubmission(RHICompletionToken token) {
        auto& device = RHIDevice::Get();
        if (!m_Storage || !m_Storage->Active().Sealed || !token || token.Epoch != device.GetEpoch() ||
            token != device.GetLastSubmittedToken() || token.Value <= m_Storage->Active().SubmissionFloor.Value ||
            m_Storage->Active().Commands.IsExecutable()) return false;
        auto& frame = m_Storage->Active();
        frame.Completion = token; frame.Sealed = false;
        frame.Descriptors.StampActiveCompletion(token);
        return true;
    }
    bool RHIFrameContext::Abandon() {
        if (!m_Storage) return true;
        auto& frame = m_Storage->Active();
        frame.Unmap();
        if (!RHIDevice::Get().CanSubmit()) {
            if (!RHIDevice::Get().WaitIdle()) return false;
            for (auto& slot : m_Storage->Slots) slot->Commands.Shutdown();
        } else if (!frame.Commands.Reset()) return false;
        frame.Active = frame.Sealed = false; return true;
    }
    RHICommandBuffer* RHIFrameContext::GetCommands() { return m_Storage ? &m_Storage->Active().Commands : nullptr; }
    RHIDescriptorPool* RHIFrameContext::GetDescriptors() { return m_Storage ? m_Storage->Active().Descriptors.GetActivePool() : nullptr; }
    RHICompletionToken RHIFrameContext::GetCompletion() const { return m_Storage ? m_Storage->Active().Completion : RHICompletionToken{}; }
    uint32_t RHIFrameContext::GetSlotCount() const { return m_Storage ? static_cast<uint32_t>(m_Storage->Slots.size()) : 0u; }
    uint32_t RHIFrameContext::GetActiveSlotIndex() const { return m_Storage ? static_cast<uint32_t>(m_Storage->ActiveSlot) : 0u; }
}
