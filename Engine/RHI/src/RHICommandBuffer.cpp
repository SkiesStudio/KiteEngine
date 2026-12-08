#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIAccelerationStructure.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIStreamer.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#if defined(_WIN32)
#include <d3d12.h>
#endif

namespace Kite::RHI {

    namespace {
        void ResolveDescriptorReadBufferTransition(const RHIResourceService& resources,
                                                   const nri::Buffer* buffer,
                                                   RHIAccess& outAccess,
                                                   RHIPipelineStage& outStage) {
            const auto lease = resources.AcquireNative(buffer);
            if (lease.IsLive() && resources.IsAccelerationStructure(lease)) {
                outAccess = RHIAccess::AccelerationStructureRead;
                outStage = GetDefaultStageForBufferAccess(outAccess);
            } else {
                outAccess = RHIAccess::ConstantBuffer;
                outStage = RHIPipelineStage::AllShaders;
            }
        }

        bool TransitionDescriptorReadRetained(nri::CommandBuffer* cmdBuf,
                                              RHIQueueType queueType,
                                              const void* descriptor,
                                              std::vector<nri::Texture*>& readTextures,
                                              std::vector<nri::Buffer*>& readBuffers,
                                              std::vector<nri::GlobalBarrierDesc>& scratchGlobals,
                                              std::vector<nri::BufferBarrierDesc>& nriBuffers,
                                              std::vector<nri::TextureBarrierDesc>& nriTextures) {
            auto& rhiDevice = RHIDevice::Get();
            auto& resources = rhiDevice.GetResources();
            readTextures.clear();
            readBuffers.clear();
            if (!resources.CollectDescriptorReadTargets(
                    descriptor, !resources.HasAccessValidator(cmdBuf), readTextures, readBuffers)) {
                return true; // explicitly borrowed native adapter
            }
            if (readTextures.empty() && readBuffers.empty()) {
                return true;
            }
            const auto& core = rhiDevice.GetNRICore();
            if (!core.CmdBarrier) {
                return true;
            }
            nriBuffers.clear();
            nriTextures.clear();
            for (auto* buffer : readBuffers) {
                RHIAccess bufAccess = RHIAccess::ConstantBuffer;
                RHIPipelineStage bufStage = RHIPipelineStage::AllShaders;
                ResolveDescriptorReadBufferTransition(resources, buffer, bufAccess, bufStage);
                if (!resources.BuildBufferBarrier(
                        cmdBuf,
                        RHIBufferBarrier(buffer, RHIAccess::None, bufAccess,
                                         RHIPipelineStage::None, bufStage).ToNRIDesc(),
                        nriBuffers)) {
                    resources.EndRecording(cmdBuf, false);
                    rhiDevice.ObserveResult(nri::Result::INVALID_ARGUMENT, "BufferState", "unregistered resource or invalid recording");
                    return false;
                }
            }
            for (auto* texture : readTextures) {
                if (!resources.BuildTextureBarriers(
                        cmdBuf,
                        RHITextureBarrier(texture, RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource).ToNRIDesc(),
                        nriTextures)) {
                    resources.EndRecording(cmdBuf, false);
                    rhiDevice.ObserveResult(nri::Result::INVALID_ARGUMENT, "TextureState", "invalid resource range or queue ownership transfer");
                    return false;
                }
            }
            if (nriBuffers.empty() && nriTextures.empty()) {
                return true;
            }
            scratchGlobals.clear();
            RHICommandBuffer::SanitizeBarriersForQueue(queueType, scratchGlobals, nriBuffers, nriTextures);
            nri::BarrierDesc desc = {};
            desc.buffers = nriBuffers.empty() ? nullptr : nriBuffers.data();
            desc.bufferNum = static_cast<uint32_t>(nriBuffers.size());
            desc.textures = nriTextures.empty() ? nullptr : nriTextures.data();
            desc.textureNum = static_cast<uint32_t>(nriTextures.size());
#if defined(_WIN32)
            if (rhiDevice.GetBackend() == RHIType::Direct3D12 && !core.GetDeviceDesc(*rhiDevice.GetNRIDevice()).features.enhancedBarriers) {
                if (desc.bufferNum) {
                    nri::BarrierDesc bufOnly{};
                    bufOnly.buffers = desc.buffers;
                    bufOnly.bufferNum = desc.bufferNum;
                    core.CmdBarrier(*cmdBuf, bufOnly);
                }
                for (const auto& texture : nriTextures) {
                    nri::BarrierDesc single{};
                    single.textures = &texture;
                    single.textureNum = 1;
                    core.CmdBarrier(*cmdBuf, single);
                }
                return true;
            }
#endif
            core.CmdBarrier(*cmdBuf, desc);
            return true;
        }
    } // namespace

    RHICommandBuffer::~RHICommandBuffer() {
        Shutdown();
    }

    RHICommandBuffer::RHICommandBuffer(RHICommandBuffer&& other) noexcept
        : m_Lease(std::move(other.m_Lease))
        , m_CommandBuffer(other.m_CommandBuffer)
        , m_CommandAllocator(other.m_CommandAllocator)
        , m_Queue(other.m_Queue)
        , m_QueueType(other.m_QueueType)
        , m_OwnsAllocator(other.m_OwnsAllocator)
        , m_IsRecording(other.m_IsRecording)
        , m_IsExecutable(other.m_IsExecutable)
        , m_NeedsRecreation(other.m_NeedsRecreation)
        , m_Counters(other.m_Counters)
        , m_ScratchGlobalBarriers(std::move(other.m_ScratchGlobalBarriers))
        , m_ScratchBufferBarriers(std::move(other.m_ScratchBufferBarriers))
        , m_ScratchTextureBarriers(std::move(other.m_ScratchTextureBarriers))
        , m_ScratchReadTextures(std::move(other.m_ScratchReadTextures))
        , m_ScratchReadBuffers(std::move(other.m_ScratchReadBuffers))
        , m_ScratchBarrierGroup(std::move(other.m_ScratchBarrierGroup))
    {
        other.m_CommandBuffer = nullptr;
        other.m_CommandAllocator = nullptr;
        other.m_Queue = nullptr;
        other.m_QueueType = RHIQueueType::Graphics;
        other.m_OwnsAllocator = false;
        other.m_IsRecording = false;
        other.m_IsExecutable = false;
        other.m_NeedsRecreation = false;
        other.m_Counters = {};
    }

    RHICommandBuffer& RHICommandBuffer::operator=(RHICommandBuffer&& other) noexcept {
        if (this != &other) {
            Shutdown();
            m_Lease = std::move(other.m_Lease);
            m_CommandBuffer = other.m_CommandBuffer;
            m_CommandAllocator = other.m_CommandAllocator;
            m_Queue = other.m_Queue;
            m_QueueType = other.m_QueueType;
            m_OwnsAllocator = other.m_OwnsAllocator;
            m_IsRecording = other.m_IsRecording;
            m_IsExecutable = other.m_IsExecutable;
            m_NeedsRecreation = other.m_NeedsRecreation;
            m_Counters = other.m_Counters;
            m_ScratchGlobalBarriers = std::move(other.m_ScratchGlobalBarriers);
            m_ScratchBufferBarriers = std::move(other.m_ScratchBufferBarriers);
            m_ScratchTextureBarriers = std::move(other.m_ScratchTextureBarriers);
            m_ScratchReadTextures = std::move(other.m_ScratchReadTextures);
            m_ScratchReadBuffers = std::move(other.m_ScratchReadBuffers);
            m_ScratchBarrierGroup = std::move(other.m_ScratchBarrierGroup);

            other.m_CommandBuffer = nullptr;
            other.m_CommandAllocator = nullptr;
            other.m_Queue = nullptr;
            other.m_QueueType = RHIQueueType::Graphics;
            other.m_OwnsAllocator = false;
            other.m_IsRecording = false;
            other.m_IsExecutable = false;
            other.m_NeedsRecreation = false;
            other.m_Counters = {};
        }
        return *this;
    }

    bool RHICommandBuffer::Init(nri::CommandAllocator* allocator) {
        auto& device = RHIDevice::Get();
        if (!allocator || !device.CanCreateResources()) return false;
        RHICommandBuffer candidate;
        candidate.m_CommandAllocator = allocator;
        candidate.m_Queue = device.GetGraphicsQueue();
        candidate.m_QueueType = RHIQueueType::Graphics;
        const auto result = ScopedRHIFault::Invoke("CreateCommandBuffer", [&] { return device.GetNRICore().CreateCommandBuffer(*allocator, candidate.m_CommandBuffer); });
        if (result != nri::Result::SUCCESS || !candidate.m_CommandBuffer) return false;
        if (!candidate.Publish()) return false;
        *this = std::move(candidate);
        return true;
    }

    bool RHICommandBuffer::Init(nri::Queue* queue) {
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources()) return false;
        if (!queue) queue = device.GetGraphicsQueue();
        RHICommandBuffer candidate;
        const auto& core = device.GetNRICore();
        candidate.m_Queue = queue;
        candidate.m_QueueType = device.ResolveQueueType(queue);
        candidate.m_OwnsAllocator = true;
        auto result = ScopedRHIFault::Invoke("CreateCommandAllocator", [&] { return core.CreateCommandAllocator(*queue, candidate.m_CommandAllocator); });
        if (result != nri::Result::SUCCESS || !candidate.m_CommandAllocator) return false;
        result = ScopedRHIFault::Invoke("CreateCommandBuffer", [&] { return core.CreateCommandBuffer(*candidate.m_CommandAllocator, candidate.m_CommandBuffer); });
        if (result != nri::Result::SUCCESS || !candidate.m_CommandBuffer) return false;
        if (!candidate.Publish()) return false;
        *this = std::move(candidate);
        return true;
    }

    bool RHICommandBuffer::Publish() {
        auto& device = RHIDevice::Get();
        const auto core = device.GetNRICore();
        auto commands = m_CommandBuffer; auto allocator = m_OwnsAllocator ? m_CommandAllocator : nullptr;
        std::vector<RHIResourceLease> dependencies;
        if (!m_OwnsAllocator) {
            auto owner = device.GetResources().AcquireNative(m_CommandAllocator);
            if (owner.IsLive()) dependencies.push_back(std::move(owner));
        }
        m_Lease = device.GetResources().Publish(RHIResourceKind::Commands, "Commands", {commands, allocator},
            [core, commands, allocator] {
                core.DestroyCommandBuffer(commands);
                if (allocator) core.DestroyCommandAllocator(allocator);
            }, std::move(dependencies));
        return m_Lease.IsLive();
    }

    void RHICommandBuffer::Shutdown() {
        auto& device = RHIDevice::Get();
        if (m_Lease) m_Lease.Reset();
        else if (device.IsNativeReady()) {
            const auto core = device.GetNRICore();
            auto commands = m_CommandBuffer;
            auto allocator = m_OwnsAllocator ? m_CommandAllocator : nullptr;
            device.ReleaseNative([core, commands, allocator] {
                if (commands) core.DestroyCommandBuffer(commands);
                if (allocator) core.DestroyCommandAllocator(allocator);
            });
        }
        m_CommandBuffer = nullptr; m_CommandAllocator = nullptr;
        m_Queue = nullptr; m_QueueType = RHIQueueType::Graphics;
        m_OwnsAllocator = m_IsRecording = m_IsExecutable = m_NeedsRecreation = false;
        m_Counters = {};
    }

    bool RHICommandBuffer::Begin(nri::DescriptorPool* descriptorPool) {
        if (!IsValid() || m_IsRecording || !RHIDevice::Get().CanSubmit()) return false;
        if (!RHIDevice::Get().GetResources().BeginRecording(m_CommandBuffer)) return false;
        m_IsExecutable = false;
        m_Counters = {};

        auto& rhiDevice = RHIDevice::Get();
        const auto& core = rhiDevice.GetNRICore();

        nri::Result res = ScopedRHIFault::Invoke("BeginCommandBuffer", [&] { return core.BeginCommandBuffer(*m_CommandBuffer, descriptorPool); });
        m_IsRecording = (res == nri::Result::SUCCESS);
        m_NeedsRecreation = true;
        if (!m_IsRecording) {
            rhiDevice.GetResources().EndRecording(m_CommandBuffer, false);
            KITE_CORE_ERROR("RHICommandBuffer::Begin failed with code {0}!", static_cast<uint32_t>(res));
        }
        return m_IsRecording && (!descriptorPool || RetainNative(descriptorPool));
    }

    bool RHICommandBuffer::End() {
        if (!CanRecord()) return false;

        auto& rhiDevice = RHIDevice::Get();
        if (rhiDevice.GetResources().HasAccessValidator(m_CommandBuffer)) {
            rhiDevice.GetResources().EndRecording(m_CommandBuffer,false);
            m_NeedsRecreation=true;
            return false;
        }
        const auto& core = rhiDevice.GetNRICore();

        nri::Result res = ScopedRHIFault::Invoke("EndCommandBuffer", [&] { return core.EndCommandBuffer(*m_CommandBuffer); });
        m_IsRecording = false;
        m_IsExecutable = rhiDevice.GetResources().EndRecording(m_CommandBuffer, res == nri::Result::SUCCESS);
        m_NeedsRecreation = !m_IsExecutable;
        if (res != nri::Result::SUCCESS) {
            KITE_CORE_ERROR("RHICommandBuffer::End failed with code {0}!", static_cast<uint32_t>(res));
            return false;
        }
        return m_IsExecutable;
    }

    bool RHICommandBuffer::KeepAlive(const RHIResourceLease& resource) {
        return CanRecord() && RHIDevice::Get().GetResources().RecordUse(m_CommandBuffer, resource);
    }
    bool RHICommandBuffer::RetainNative(const void* native) {
        return CanRecord() && RHIDevice::Get().GetResources().RecordNativeUse(m_CommandBuffer, native);
    }
    bool RHICommandBuffer::DeclareDescriptorRead(const void* descriptor) {
        auto& resources = RHIDevice::Get().GetResources();
        m_ScratchReadTextures.clear();
        m_ScratchReadBuffers.clear();
        if (!resources.CollectDescriptorReadTargets(
                descriptor, !resources.HasAccessValidator(m_CommandBuffer), m_ScratchReadTextures, m_ScratchReadBuffers)) {
            return true; // explicitly borrowed native adapter
        }
        if (m_ScratchReadTextures.empty() && m_ScratchReadBuffers.empty()) {
            return true;
        }
        m_ScratchBarrierGroup.Clear();
        for (auto* texture : m_ScratchReadTextures) {
            m_ScratchBarrierGroup.AddTexture(texture, RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource);
        }
        for (auto* buffer : m_ScratchReadBuffers) {
            RHIAccess bufAccess = RHIAccess::ConstantBuffer;
            RHIPipelineStage bufStage = RHIPipelineStage::AllShaders;
            ResolveDescriptorReadBufferTransition(resources, buffer, bufAccess, bufStage);
            m_ScratchBarrierGroup.AddBuffer(buffer, RHIAccess::None, bufAccess,
                                            RHIPipelineStage::None, bufStage);
        }
        PipelineBarrier(m_ScratchBarrierGroup);
        return CanRecord();
    }

    void RHICommandBuffer::SanitizeBarriersForQueue(RHIQueueType queueType,
                                                   std::vector<nri::GlobalBarrierDesc>& globals,
                                                   std::vector<nri::BufferBarrierDesc>& buffers,
                                                   std::vector<nri::TextureBarrierDesc>& textures) {
        if (queueType == RHIQueueType::Graphics) return;

        const uint32_t allowedStages = (queueType == RHIQueueType::AsyncCompute)
            ? static_cast<uint32_t>(
                nri::StageBits::COMPUTE_SHADER |
                nri::StageBits::COPY |
                nri::StageBits::CLEAR_STORAGE |
                nri::StageBits::INDIRECT |
                nri::StageBits::ACCELERATION_STRUCTURE)
            : static_cast<uint32_t>(nri::StageBits::COPY);

        const uint32_t allowedAccess = (queueType == RHIQueueType::AsyncCompute)
            ? static_cast<uint32_t>(
                nri::AccessBits::CONSTANT_BUFFER |
                nri::AccessBits::ARGUMENT_BUFFER |
                nri::AccessBits::SHADER_RESOURCE |
                nri::AccessBits::SHADER_RESOURCE_STORAGE |
                nri::AccessBits::COPY_SOURCE |
                nri::AccessBits::COPY_DESTINATION |
                nri::AccessBits::CLEAR_STORAGE |
                nri::AccessBits::ACCELERATION_STRUCTURE_READ |
                nri::AccessBits::ACCELERATION_STRUCTURE_WRITE)
            : static_cast<uint32_t>(
                nri::AccessBits::COPY_SOURCE |
                nri::AccessBits::COPY_DESTINATION);

        const nri::StageBits fallbackStage = (queueType == RHIQueueType::AsyncCompute)
            ? nri::StageBits::COMPUTE_SHADER
            : nri::StageBits::COPY;

        auto sanitizeState = [&](nri::AccessBits& access, nri::StageBits& stages, bool isBefore) {
            const nri::AccessBits origAccess = access;
            const bool wasAllStages = (stages == nri::StageBits::ALL);
            // In NRI, StageBits::ALL == 0 and StageBits::NONE == 0x7FFFFFFF.
            if (stages == nri::StageBits::NONE) {
                access = nri::AccessBits::NONE;
                return;
            }
            if (wasAllStages) {
                stages = static_cast<nri::StageBits>(allowedStages);
            } else {
                const uint32_t filteredStages = static_cast<uint32_t>(stages) & allowedStages;
                if (filteredStages != 0u) {
                    stages = static_cast<nri::StageBits>(filteredStages);
                } else if (isBefore) {
                    stages = nri::StageBits::NONE;
                } else {
                    stages = fallbackStage;
                }
            }

            if (stages == nri::StageBits::NONE) {
                access = nri::AccessBits::NONE;
                return;
            }

            const uint32_t s = static_cast<uint32_t>(stages);
            uint32_t a = static_cast<uint32_t>(access) & allowedAccess;
            if ((s & static_cast<uint32_t>(nri::StageBits::INDIRECT)) == 0u) {
                a &= ~static_cast<uint32_t>(nri::AccessBits::ARGUMENT_BUFFER);
            }
            if ((s & static_cast<uint32_t>(nri::StageBits::COMPUTE_SHADER)) == 0u) {
                a &= ~static_cast<uint32_t>(nri::AccessBits::CONSTANT_BUFFER | nri::AccessBits::SHADER_RESOURCE);
            }
            if ((s & static_cast<uint32_t>(nri::StageBits::COMPUTE_SHADER | nri::StageBits::CLEAR_STORAGE)) == 0u) {
                a &= ~static_cast<uint32_t>(nri::AccessBits::SHADER_RESOURCE_STORAGE);
            }
            if ((s & static_cast<uint32_t>(nri::StageBits::CLEAR_STORAGE)) == 0u) {
                a &= ~static_cast<uint32_t>(nri::AccessBits::CLEAR_STORAGE);
            }
            if ((s & static_cast<uint32_t>(nri::StageBits::COPY)) == 0u) {
                a &= ~static_cast<uint32_t>(nri::AccessBits::COPY_SOURCE | nri::AccessBits::COPY_DESTINATION);
            }
            if ((s & static_cast<uint32_t>(nri::StageBits::COMPUTE_SHADER | nri::StageBits::ACCELERATION_STRUCTURE)) == 0u) {
                a &= ~static_cast<uint32_t>(nri::AccessBits::ACCELERATION_STRUCTURE_READ | nri::AccessBits::ACCELERATION_STRUCTURE_WRITE);
            }

            access = static_cast<nri::AccessBits>(a);
            if (isBefore && access == nri::AccessBits::NONE) {
                stages = nri::StageBits::NONE;
                return;
            }
            if (!isBefore && access == nri::AccessBits::NONE && origAccess != nri::AccessBits::NONE) {
                if (queueType == RHIQueueType::AsyncCopy) {
                    access = nri::AccessBits::COPY_DESTINATION;
                    stages = nri::StageBits::COPY;
                } else {
                    access = nri::AccessBits::SHADER_RESOURCE_STORAGE;
                    stages = nri::StageBits::COMPUTE_SHADER;
                }
                return;
            }

            if (a != 0u) {
                uint32_t compatibleStages = 0u;
                if (a & static_cast<uint32_t>(nri::AccessBits::ARGUMENT_BUFFER)) {
                    compatibleStages |= static_cast<uint32_t>(nri::StageBits::INDIRECT);
                }
                if (a & static_cast<uint32_t>(nri::AccessBits::CONSTANT_BUFFER |
                                              nri::AccessBits::SHADER_RESOURCE |
                                              nri::AccessBits::SHADER_RESOURCE_STORAGE)) {
                    compatibleStages |= static_cast<uint32_t>(nri::StageBits::COMPUTE_SHADER);
                }
                if (!wasAllStages && (a & static_cast<uint32_t>(nri::AccessBits::SHADER_RESOURCE_STORAGE |
                                                                nri::AccessBits::CLEAR_STORAGE))) {
                    compatibleStages |= static_cast<uint32_t>(nri::StageBits::CLEAR_STORAGE);
                } else if (a & static_cast<uint32_t>(nri::AccessBits::CLEAR_STORAGE)) {
                    compatibleStages |= static_cast<uint32_t>(nri::StageBits::CLEAR_STORAGE);
                }
                if (a & static_cast<uint32_t>(nri::AccessBits::COPY_SOURCE | nri::AccessBits::COPY_DESTINATION)) {
                    compatibleStages |= static_cast<uint32_t>(nri::StageBits::COPY);
                }
                if (!wasAllStages && (a & static_cast<uint32_t>(nri::AccessBits::ACCELERATION_STRUCTURE_READ |
                                                                nri::AccessBits::ACCELERATION_STRUCTURE_WRITE))) {
                    compatibleStages |= static_cast<uint32_t>(nri::StageBits::ACCELERATION_STRUCTURE);
                }
                const uint32_t narrowedStages = s & compatibleStages;
                if (narrowedStages != 0u) {
                    stages = static_cast<nri::StageBits>(narrowedStages);
                }
            }
        };

        for (auto& g : globals) {
            sanitizeState(g.before.access, g.before.stages, true);
            sanitizeState(g.after.access, g.after.stages, false);
        }
        for (auto& b : buffers) {
            sanitizeState(b.before.access, b.before.stages, true);
            sanitizeState(b.after.access, b.after.stages, false);
        }
        for (auto& t : textures) {
            sanitizeState(t.before.access, t.before.stages, true);
            sanitizeState(t.after.access, t.after.stages, false);
        }
    }

    void RHICommandBuffer::PipelineBarrier(const RHIBarrierGroup& barrierGroup) {
        if (!CanRecord() || barrierGroup.IsEmpty()) return;

        auto& rhiDevice = RHIDevice::Get();
        const auto& core = rhiDevice.GetNRICore();
        if (!core.CmdBarrier) return;

        auto& nriGlobals = m_ScratchGlobalBarriers;
        auto& nriBuffers = m_ScratchBufferBarriers;
        auto& nriTextures = m_ScratchTextureBarriers;
        nriGlobals.clear();
        nriBuffers.clear();
        nriTextures.clear();

        nriGlobals.reserve(barrierGroup.GetGlobalCount());
        for (const auto& g : barrierGroup.GetGlobals()) {
            nriGlobals.push_back(g.ToNRIDesc());
        }

        nriBuffers.reserve(barrierGroup.GetBufferCount());
        for (const auto& b : barrierGroup.GetBuffers()) {
            if (!RetainNative(b.Buffer)) return;
            if (!rhiDevice.GetResources().BuildBufferBarrier(m_CommandBuffer, b.ToNRIDesc(), nriBuffers)) {
                rhiDevice.GetResources().EndRecording(m_CommandBuffer, false);
                rhiDevice.ObserveResult(nri::Result::INVALID_ARGUMENT, "BufferState", "unregistered resource or invalid recording");
                return;
            }
        }

        nriTextures.reserve(barrierGroup.GetTextureCount());
        for (const auto& t : barrierGroup.GetTextures()) {
            if (!RetainNative(t.Texture)) return;
            if (!rhiDevice.GetResources().BuildTextureBarriers(m_CommandBuffer, t.ToNRIDesc(), nriTextures)) {
                rhiDevice.GetResources().EndRecording(m_CommandBuffer, false);
                rhiDevice.ObserveResult(nri::Result::INVALID_ARGUMENT, "TextureState", "invalid resource range or queue ownership transfer");
                return;
            }
        }

        if (nriGlobals.empty() && nriBuffers.empty() && nriTextures.empty()) return;

        SanitizeBarriersForQueue(m_QueueType, nriGlobals, nriBuffers, nriTextures);

        nri::BarrierDesc desc = {};
        desc.globals = nriGlobals.empty() ? nullptr : nriGlobals.data();
        desc.globalNum = static_cast<uint32_t>(nriGlobals.size());
        desc.buffers = nriBuffers.empty() ? nullptr : nriBuffers.data();
        desc.bufferNum = static_cast<uint32_t>(nriBuffers.size());
        desc.textures = nriTextures.empty() ? nullptr : nriTextures.data();
        desc.textureNum = static_cast<uint32_t>(nriTextures.size());

#if defined(_WIN32)
        if (rhiDevice.GetBackend() == RHIType::Direct3D12 && !core.GetDeviceDesc(*rhiDevice.GetNRIDevice()).features.enhancedBarriers) {
            auto common = desc; common.textureNum = 0; common.textures = nullptr;
            if (common.globalNum || common.bufferNum) core.CmdBarrier(*m_CommandBuffer, common);
            for (const auto& texture : nriTextures) {
                nri::BarrierDesc single{}; single.textures = &texture; single.textureNum = 1;
                core.CmdBarrier(*m_CommandBuffer, single);
                if (texture.before.layout == nri::Layout::UNDEFINED &&
                    (texture.after.layout == nri::Layout::COLOR_ATTACHMENT || texture.after.layout == nri::Layout::DEPTH_STENCIL_ATTACHMENT)) {
                    const auto& info = core.GetTextureDesc(*texture.texture);
                    const uint16_t mipCount = texture.mipNum == nri::REMAINING
                        ? static_cast<uint16_t>(info.mipNum - texture.mipOffset)
                        : texture.mipNum;
                    const uint16_t layerCount = texture.layerNum == nri::REMAINING
                        ? static_cast<uint16_t>(info.layerNum - texture.layerOffset)
                        : texture.layerNum;
                    auto* native = static_cast<ID3D12GraphicsCommandList*>(core.GetCommandBufferNativeObject(m_CommandBuffer));
                    auto* d3dRes = reinterpret_cast<ID3D12Resource*>(core.GetTextureNativeObject(texture.texture));
                    const uint8_t reqPlanes = static_cast<uint8_t>(texture.planes);
                    const bool hasDepthPlane = info.format == nri::Format::D32_SFLOAT || info.format == nri::Format::D24_UNORM_S8_UINT;
                    const bool doColorOrDepth = !hasDepthPlane || texture.planes == nri::PlaneBits::ALL || (reqPlanes & static_cast<uint8_t>(nri::PlaneBits::DEPTH));
                    const bool doStencil = info.format == nri::Format::D24_UNORM_S8_UINT && (texture.planes == nri::PlaneBits::ALL || (reqPlanes & static_cast<uint8_t>(nri::PlaneBits::STENCIL)));
                    for (uint16_t l = 0; l < layerCount; ++l) {
                        D3D12_DISCARD_REGION discard{};
                        discard.FirstSubresource = texture.mipOffset + static_cast<uint32_t>(texture.layerOffset + l) * info.mipNum;
                        discard.NumSubresources = mipCount;
                        if (doColorOrDepth) {
                            native->DiscardResource(d3dRes, &discard);
                        }
                        if (doStencil) {
                            discard.FirstSubresource += info.mipNum * info.layerNum;
                            native->DiscardResource(d3dRes, &discard);
                        }
                    }
                }
            }
            return;
        }
#endif
        if (desc.globalNum || desc.bufferNum || desc.textureNum) core.CmdBarrier(*m_CommandBuffer, desc);
    }

    void RHICommandBuffer::TransitionTexture(nri::Texture* texture, RHIResourceLayout before, RHIResourceLayout after) {
        if (!texture || !CanRecord()) return;
        m_ScratchBarrierGroup.Clear();
        m_ScratchBarrierGroup.AddTexture(texture, before, after);
        PipelineBarrier(m_ScratchBarrierGroup);
    }

    bool RHICommandBuffer::TransitionTexture(RHIResourceStateTracker& tracker, nri::Texture* texture, RHIResourceLayout targetLayout) {
        // The standalone CPU scratch tracker cannot publish native queue state.
        if (!texture || !CanRecord()) return false;
        TransitionTexture(texture, RHIResourceLayout::Undefined, targetLayout);
        return CanRecord();
    }

    void RHICommandBuffer::TransitionBuffer(nri::Buffer* buffer, RHIAccess beforeAccess, RHIAccess afterAccess,
                                            RHIPipelineStage beforeStage, RHIPipelineStage afterStage)
    {
        if (!buffer || !CanRecord()) return;
        m_ScratchBarrierGroup.Clear();
        m_ScratchBarrierGroup.AddBuffer(buffer, beforeAccess, afterAccess, beforeStage, afterStage);
        PipelineBarrier(m_ScratchBarrierGroup);
    }

    bool RHICommandBuffer::TransitionBuffer(RHIResourceStateTracker& tracker, nri::Buffer* buffer, RHIAccess access, RHIPipelineStage stage) {
        if (!buffer || !CanRecord()) return false;
        TransitionBuffer(buffer, RHIAccess::None, access, RHIPipelineStage::None, stage);
        return CanRecord();
    }

    void RHICommandBuffer::CopyStreamedData(RHIStreamer& streamer, uint64_t copyBatch) {
        if (!CanRecord() || copyBatch == 0) return;
        streamer.CmdCopyStreamedData(*m_CommandBuffer, copyBatch);
    }

    void RHICommandBuffer::TransitionRegion(nri::Texture* texture, RHIResourceLayout layout, const nri::TextureRegionDesc* region) {
        RHITextureBarrier barrier(texture, RHIResourceLayout::Undefined, layout);
        if (region) {
            barrier.MipOffset = region->mipOffset; barrier.MipNum = 1;
            barrier.LayerOffset = region->layerOffset; barrier.LayerNum = 1; barrier.Planes = region->planes;
        }
        m_ScratchBarrierGroup.Clear();
        m_ScratchBarrierGroup.AddTexture(barrier);
        PipelineBarrier(m_ScratchBarrierGroup);
    }
    void RHICommandBuffer::CopyBuffer(nri::Buffer& dst, uint64_t dstOffset, const nri::Buffer& src, uint64_t srcOffset, uint64_t size) {
        if (!CanRecord() || !RetainNative(&dst) || !RetainNative(&src)) return;
        TransitionBuffer(&dst, RHIAccess::None, RHIAccess::CopyDest, RHIPipelineStage::None, RHIPipelineStage::Copy);
        TransitionBuffer(const_cast<nri::Buffer*>(&src), RHIAccess::None, RHIAccess::CopySource, RHIPipelineStage::None, RHIPipelineStage::Copy);
        if (CanRecord()) RHIDevice::Get().GetNRICore().CmdCopyBuffer(*m_CommandBuffer, dst, dstOffset, src, srcOffset, size);
    }
    void RHICommandBuffer::CopyTexture(nri::Texture& dst, const nri::TextureRegionDesc* dstRegion, const nri::Texture& src, const nri::TextureRegionDesc* srcRegion) {
        if (!CanRecord() || !RetainNative(&dst) || !RetainNative(&src)) return;
        TransitionRegion(&dst, RHIResourceLayout::CopyDest, dstRegion);
        TransitionRegion(const_cast<nri::Texture*>(&src), RHIResourceLayout::CopySource, srcRegion);
        if (CanRecord()) RHIDevice::Get().GetNRICore().CmdCopyTexture(*m_CommandBuffer, dst, dstRegion, src, srcRegion);
    }
    void RHICommandBuffer::ReadbackTextureToBuffer(nri::Buffer& dst, const nri::TextureDataLayoutDesc& layout, const nri::Texture& src, const nri::TextureRegionDesc& region) {
        if (!CanRecord() || !RetainNative(&dst) || !RetainNative(&src)) return;
        TransitionBuffer(&dst, RHIAccess::None, RHIAccess::CopyDest, RHIPipelineStage::None, RHIPipelineStage::Copy);
        TransitionRegion(const_cast<nri::Texture*>(&src), RHIResourceLayout::CopySource, &region);
        if (CanRecord()) RHIDevice::Get().GetNRICore().CmdReadbackTextureToBuffer(*m_CommandBuffer, dst, layout, src, region);
    }
    void RHICommandBuffer::UploadBufferToTexture(nri::Texture& dst, const nri::TextureRegionDesc& region, const nri::Buffer& src, const nri::TextureDataLayoutDesc& layout) {
        if (!CanRecord() || !RetainNative(&dst) || !RetainNative(&src)) return;
        TransitionRegion(&dst, RHIResourceLayout::CopyDest, &region);
        TransitionBuffer(const_cast<nri::Buffer*>(&src), RHIAccess::None, RHIAccess::CopySource, RHIPipelineStage::None, RHIPipelineStage::Copy);
        if (CanRecord()) RHIDevice::Get().GetNRICore().CmdUploadBufferToTexture(*m_CommandBuffer, dst, region, src, layout);
    }

    void RHICommandBuffer::SetPipeline(nri::Pipeline* pipeline) {
        if (!CanRecord() || !pipeline) return;
        if (!RetainNative(pipeline)) return;
        auto& rhiDevice = RHIDevice::Get();
        rhiDevice.GetNRICore().CmdSetPipeline(*m_CommandBuffer, *pipeline);
    }

    void RHICommandBuffer::SetPipelineLayout(nri::BindPoint bindPoint, const RHIPipelineLayout& layout) {
        if (!CanRecord() || !layout.IsValid()) return;
        if (!KeepAlive(layout.AcquireLease())) return;
        auto& rhiDevice = RHIDevice::Get();
        rhiDevice.GetNRICore().CmdSetPipelineLayout(*m_CommandBuffer, bindPoint, *layout.GetNative());
    }

    void RHICommandBuffer::SetDescriptorPool(nri::DescriptorPool* descriptorPool) {
        if (!CanRecord() || !descriptorPool) return;
        auto& rhiDevice = RHIDevice::Get();
        bool alreadyBound = false;
        if (!rhiDevice.GetResources().RecordDescriptorPoolBind(m_CommandBuffer, descriptorPool, alreadyBound)) return;
        if (!alreadyBound) {
            rhiDevice.GetNRICore().CmdSetDescriptorPool(*m_CommandBuffer, *descriptorPool);
        }
    }

    void RHICommandBuffer::SetDescriptorSet(nri::BindPoint bindPoint, uint32_t setIndex, nri::DescriptorSet* descriptorSet) {
        if (!CanRecord() || !descriptorSet) return;
        if (!RHIDevice::Get().GetResources().RecordDescriptorSetUse(m_CommandBuffer,descriptorSet)) return;
        if (!TransitionDescriptorReadRetained(
                m_CommandBuffer, m_QueueType, descriptorSet,
                m_ScratchReadTextures, m_ScratchReadBuffers,
                m_ScratchGlobalBarriers, m_ScratchBufferBarriers, m_ScratchTextureBarriers)) return;
        nri::SetDescriptorSetDesc desc = {};
        desc.bindPoint = bindPoint;
        desc.setIndex = setIndex;
        desc.descriptorSet = descriptorSet;
        RHIDevice::Get().GetNRICore().CmdSetDescriptorSet(*m_CommandBuffer, desc);
    }

    void RHICommandBuffer::SetRootConstants(uint32_t rootConstantIndex, const void* data, uint32_t size, nri::BindPoint bindPoint) {
        if (!CanRecord() || !data || size == 0) return;
        nri::SetRootConstantsDesc desc = {};
        desc.rootConstantIndex = rootConstantIndex;
        desc.data = data;
        desc.size = size;
        desc.offset = 0;
        desc.bindPoint = bindPoint;
        RHIDevice::Get().GetNRICore().CmdSetRootConstants(*m_CommandBuffer, desc);
    }

    void RHICommandBuffer::SetRootDescriptor(uint32_t rootDescriptorIndex, nri::Descriptor* descriptor, uint32_t offset, nri::BindPoint bindPoint) {
        if (!CanRecord() || !descriptor) return;
        if (!RHIDevice::Get().GetResources().RecordDescriptorUse(m_CommandBuffer,descriptor)) return;
        if (!TransitionDescriptorReadRetained(
                m_CommandBuffer, m_QueueType, descriptor,
                m_ScratchReadTextures, m_ScratchReadBuffers,
                m_ScratchGlobalBarriers, m_ScratchBufferBarriers, m_ScratchTextureBarriers)) return;
        auto& rhiDevice = RHIDevice::Get();
        const auto& core = rhiDevice.GetNRICore();
        if (!core.CmdSetRootDescriptor) return;

        nri::SetRootDescriptorDesc desc = {};
        desc.rootDescriptorIndex = rootDescriptorIndex;
        desc.descriptor = descriptor;
        desc.offset = offset;
        desc.bindPoint = bindPoint;
        core.CmdSetRootDescriptor(*m_CommandBuffer, desc);
    }

    void RHICommandBuffer::SetVertexBuffers(uint32_t baseSlot, const nri::VertexBufferDesc* vertexBufferDescs, uint32_t count) {
        if (!CanRecord() || !vertexBufferDescs || count == 0) return;
        for (uint32_t i = 0; i < count; ++i) if (!RetainNative(vertexBufferDescs[i].buffer)) return;
        for (uint32_t i = 0; i < count; ++i)
            TransitionBuffer(const_cast<nri::Buffer*>(vertexBufferDescs[i].buffer), RHIAccess::None, RHIAccess::VertexBuffer, RHIPipelineStage::None, RHIPipelineStage::VertexShader);
        if (!CanRecord()) return;
        RHIDevice::Get().GetNRICore().CmdSetVertexBuffers(*m_CommandBuffer, baseSlot, vertexBufferDescs, count);
    }

    void RHICommandBuffer::SetVertexBuffer(uint32_t slot, const nri::Buffer* buffer, uint64_t offset, uint32_t stride) {
        if (!CanRecord() || !buffer) return;
        if (!RetainNative(buffer)) return;
        TransitionBuffer(const_cast<nri::Buffer*>(buffer), RHIAccess::None, RHIAccess::VertexBuffer, RHIPipelineStage::None, RHIPipelineStage::VertexShader);
        if (!CanRecord()) return;
        nri::VertexBufferDesc desc = {};
        desc.buffer = buffer;
        desc.offset = offset;
        desc.stride = stride;
        RHIDevice::Get().GetNRICore().CmdSetVertexBuffers(*m_CommandBuffer, slot, &desc, 1);
    }

    void RHICommandBuffer::SetVertexBuffer(uint32_t slot, const RHIBuffer& buffer, uint64_t offset, uint32_t stride) {
        SetVertexBuffer(slot, buffer.GetNative(), offset, stride);
    }

    void RHICommandBuffer::SetIndexBuffer(const nri::Buffer* buffer, uint64_t offset, nri::IndexType indexType) {
        if (!CanRecord() || !buffer) return;
        if (!RetainNative(buffer)) return;
        TransitionBuffer(const_cast<nri::Buffer*>(buffer), RHIAccess::None, RHIAccess::IndexBuffer, RHIPipelineStage::None, RHIPipelineStage::IndexInput);
        if (!CanRecord()) return;
        RHIDevice::Get().GetNRICore().CmdSetIndexBuffer(*m_CommandBuffer, *buffer, offset, indexType);
    }

    void RHICommandBuffer::SetIndexBuffer(const RHIBuffer& buffer, uint64_t offset, nri::IndexType indexType) {
        SetIndexBuffer(buffer.GetNative(), offset, indexType);
    }

    void RHICommandBuffer::SetViewports(const nri::Viewport* viewports, uint32_t count) {
        if (!CanRecord() || !viewports || count == 0) return;
        RHIDevice::Get().GetNRICore().CmdSetViewports(*m_CommandBuffer, viewports, count);
    }

    void RHICommandBuffer::SetViewport(const nri::Viewport& viewport) {
        SetViewports(&viewport, 1);
    }

    void RHICommandBuffer::SetScissors(const nri::Rect* rects, uint32_t count) {
        if (!CanRecord() || !rects || count == 0) return;
        RHIDevice::Get().GetNRICore().CmdSetScissors(*m_CommandBuffer, rects, count);
    }

    void RHICommandBuffer::SetScissor(const nri::Rect& rect) {
        SetScissors(&rect, 1);
    }

    bool RHICommandBuffer::BuildBottomLevelAccelerationStructure(RHIAccelerationStructure& dst,
                                                                 std::span<const RHIBottomLevelGeometryDesc> geometries,
                                                                 const RHIBuffer& scratchBuffer,
                                                                 uint64_t scratchOffset,
                                                                 const RHIAccelerationStructure* srcForUpdate) {
        auto& device = RHIDevice::Get();
        if (!CanRecord() || !device.HasRayTracingInterface() || !dst.IsValid() ||
            dst.GetType() != RHIAccelerationStructureType::BottomLevel ||
            !scratchBuffer.IsValid() || geometries.empty()) {
            return false;
        }
        const auto& nriRT = device.GetNRIRayTracing();
        if (!nriRT.CmdBuildBottomLevelAccelerationStructures) return false;
        if (srcForUpdate && (!srcForUpdate->IsValid() || !srcForUpdate->IsBuilt())) return false;

        if (!KeepAlive(dst.AcquireLease()) || !KeepAlive(scratchBuffer.AcquireLease())) return false;
        if (srcForUpdate && !KeepAlive(srcForUpdate->AcquireLease())) return false;

        std::vector<nri::BottomLevelGeometryDesc> nriGeoms;
        nriGeoms.reserve(geometries.size());
        m_ScratchBarrierGroup.Clear();
        m_ScratchBarrierGroup.AddBuffer(dst.GetBackingBuffer(), RHIAccess::None, RHIAccess::AccelerationStructureWrite,
                                        RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
        m_ScratchBarrierGroup.AddBuffer(scratchBuffer.GetNative(), RHIAccess::None, RHIAccess::Scratch,
                                        RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
        if (srcForUpdate && srcForUpdate->GetBackingBuffer() != dst.GetBackingBuffer()) {
            m_ScratchBarrierGroup.AddBuffer(srcForUpdate->GetBackingBuffer(), RHIAccess::None, RHIAccess::AccelerationStructureRead,
                                            RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
        }
        for (const auto& geom : geometries) {
            if (geom.Type == nri::BottomLevelGeometryType::TRIANGLES) {
                if (geom.Triangles.VertexBuffer) {
                    if (!RetainNative(geom.Triangles.VertexBuffer)) return false;
                    m_ScratchBarrierGroup.AddBuffer(const_cast<nri::Buffer*>(geom.Triangles.VertexBuffer),
                        RHIAccess::None, RHIAccess::ShaderResourceRead, RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
                }
                if (geom.Triangles.IndexBuffer) {
                    if (!RetainNative(geom.Triangles.IndexBuffer)) return false;
                    m_ScratchBarrierGroup.AddBuffer(const_cast<nri::Buffer*>(geom.Triangles.IndexBuffer),
                        RHIAccess::None, RHIAccess::ShaderResourceRead, RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
                }
                if (geom.Triangles.TransformBuffer) {
                    if (!RetainNative(geom.Triangles.TransformBuffer)) return false;
                    m_ScratchBarrierGroup.AddBuffer(const_cast<nri::Buffer*>(geom.Triangles.TransformBuffer),
                        RHIAccess::None, RHIAccess::ShaderResourceRead, RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
                }
            } else if (geom.Aabbs.buffer) {
                if (!RetainNative(geom.Aabbs.buffer)) return false;
                m_ScratchBarrierGroup.AddBuffer(const_cast<nri::Buffer*>(geom.Aabbs.buffer),
                    RHIAccess::None, RHIAccess::ShaderResourceRead, RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
            }
            nriGeoms.push_back(ToNRIBottomLevelGeometryDesc(geom));
        }

        PipelineBarrier(m_ScratchBarrierGroup);
        if (!CanRecord()) return false;

        nri::BuildBottomLevelAccelerationStructureDesc buildDesc = {};
        buildDesc.dst = dst.GetNative();
        buildDesc.src = srcForUpdate ? srcForUpdate->GetNative() : nullptr;
        buildDesc.geometries = nriGeoms.data();
        buildDesc.geometryNum = static_cast<uint32_t>(nriGeoms.size());
        buildDesc.scratchBuffer = scratchBuffer.GetNative();
        buildDesc.scratchOffset = scratchOffset;

        nriRT.CmdBuildBottomLevelAccelerationStructures(*m_CommandBuffer, &buildDesc, 1u);
        dst.MarkBuilt(true);
        return true;
    }

    bool RHICommandBuffer::BuildTopLevelAccelerationStructure(RHIAccelerationStructure& dst,
                                                              const RHIBuffer& instanceBuffer,
                                                              uint64_t instanceOffset,
                                                              uint32_t instanceCount,
                                                              const RHIBuffer& scratchBuffer,
                                                              uint64_t scratchOffset,
                                                              const RHIAccelerationStructure* srcForUpdate) {
        auto& device = RHIDevice::Get();
        if (!CanRecord() || !device.HasRayTracingInterface() || !dst.IsValid() ||
            dst.GetType() != RHIAccelerationStructureType::TopLevel ||
            !instanceBuffer.IsValid() || !scratchBuffer.IsValid() ||
            instanceCount > dst.GetGeometryOrInstanceCapacity()) {
            return false;
        }
        const auto& nriRT = device.GetNRIRayTracing();
        if (!nriRT.CmdBuildTopLevelAccelerationStructures) return false;
        if (srcForUpdate && (!srcForUpdate->IsValid() || !srcForUpdate->IsBuilt())) return false;

        if (!KeepAlive(dst.AcquireLease()) || !KeepAlive(instanceBuffer.AcquireLease()) ||
            !KeepAlive(scratchBuffer.AcquireLease())) {
            return false;
        }
        if (srcForUpdate && !KeepAlive(srcForUpdate->AcquireLease())) return false;

        m_ScratchBarrierGroup.Clear();
        m_ScratchBarrierGroup.AddBuffer(dst.GetBackingBuffer(), RHIAccess::None, RHIAccess::AccelerationStructureWrite,
                                        RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
        m_ScratchBarrierGroup.AddBuffer(instanceBuffer.GetNative(), RHIAccess::None, RHIAccess::ShaderResourceRead,
                                        RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
        m_ScratchBarrierGroup.AddBuffer(scratchBuffer.GetNative(), RHIAccess::None, RHIAccess::Scratch,
                                        RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
        if (srcForUpdate && srcForUpdate->GetBackingBuffer() != dst.GetBackingBuffer()) {
            m_ScratchBarrierGroup.AddBuffer(srcForUpdate->GetBackingBuffer(), RHIAccess::None, RHIAccess::AccelerationStructureRead,
                                            RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
        }
        PipelineBarrier(m_ScratchBarrierGroup);
        if (!CanRecord()) return false;

        nri::BuildTopLevelAccelerationStructureDesc buildDesc = {};
        buildDesc.dst = dst.GetNative();
        buildDesc.src = srcForUpdate ? srcForUpdate->GetNative() : nullptr;
        buildDesc.instanceNum = instanceCount;
        buildDesc.instanceBuffer = instanceBuffer.GetNative();
        buildDesc.instanceOffset = instanceOffset;
        buildDesc.scratchBuffer = scratchBuffer.GetNative();
        buildDesc.scratchOffset = scratchOffset;

        nriRT.CmdBuildTopLevelAccelerationStructures(*m_CommandBuffer, &buildDesc, 1u);
        dst.MarkBuilt(true);
        return true;
    }

    bool RHICommandBuffer::CopyAccelerationStructure(RHIAccelerationStructure& dst,
                                                     const RHIAccelerationStructure& src,
                                                     nri::CopyMode mode) {
        auto& device = RHIDevice::Get();
        if (!CanRecord() || !device.HasRayTracingInterface() || !dst.IsValid() || !src.IsValid() || !src.IsBuilt()) {
            return false;
        }
        const auto& nriRT = device.GetNRIRayTracing();
        if (!nriRT.CmdCopyAccelerationStructure) return false;
        if (!KeepAlive(dst.AcquireLease()) || !KeepAlive(src.AcquireLease())) return false;

        m_ScratchBarrierGroup.Clear();
        m_ScratchBarrierGroup.AddBuffer(src.GetBackingBuffer(), RHIAccess::None, RHIAccess::AccelerationStructureRead,
                                        RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
        m_ScratchBarrierGroup.AddBuffer(dst.GetBackingBuffer(), RHIAccess::None, RHIAccess::AccelerationStructureWrite,
                                        RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
        PipelineBarrier(m_ScratchBarrierGroup);
        if (!CanRecord()) return false;

        nriRT.CmdCopyAccelerationStructure(*m_CommandBuffer, *dst.GetNative(), *src.GetNative(), mode);
        dst.MarkBuilt(true);
        return true;
    }

    bool RHICommandBuffer::WriteAccelerationStructureSizes(std::span<const RHIAccelerationStructure* const> srcAS,
                                                           nri::QueryPool& queryPool,
                                                           uint32_t queryOffset) {
        auto& device = RHIDevice::Get();
        if (!CanRecord() || !device.HasRayTracingInterface() || srcAS.empty()) return false;
        const auto& nriRT = device.GetNRIRayTracing();
        if (!nriRT.CmdWriteAccelerationStructureSizes) return false;

        std::vector<nri::AccelerationStructure*> nativeList;
        nativeList.reserve(srcAS.size());
        m_ScratchBarrierGroup.Clear();
        for (const auto* as : srcAS) {
            if (!as || !as->IsValid() || !as->IsBuilt()) return false;
            if (!KeepAlive(as->AcquireLease())) return false;
            m_ScratchBarrierGroup.AddBuffer(as->GetBackingBuffer(), RHIAccess::None, RHIAccess::AccelerationStructureRead,
                                            RHIPipelineStage::None, RHIPipelineStage::AccelerationStructure);
            nativeList.push_back(as->GetNative());
        }
        PipelineBarrier(m_ScratchBarrierGroup);
        if (!CanRecord()) return false;

        nriRT.CmdWriteAccelerationStructureSizes(*m_CommandBuffer, nativeList.data(), static_cast<uint32_t>(nativeList.size()), queryPool, queryOffset);
        return true;
    }

    bool RHICommandBuffer::DispatchRays(const nri::DispatchRaysDesc& desc) {
        auto& device = RHIDevice::Get();
        if (!CanRecord() || !device.GetCapabilities().SupportsRayTracingPipeline || !desc.raygenShaderRecord.buffer) {
            return false;
        }
        const auto& nriRT = device.GetNRIRayTracing();
        if (!nriRT.CmdDispatchRays) return false;
        if (!RetainNative(desc.raygenShaderRecord.buffer)) return false;
        if (desc.missShaderBindingTable.buffer && !RetainNative(desc.missShaderBindingTable.buffer)) return false;
        if (desc.hitShaderBindingTable.buffer && !RetainNative(desc.hitShaderBindingTable.buffer)) return false;
        if (desc.callableShaderBindingTable.buffer && !RetainNative(desc.callableShaderBindingTable.buffer)) return false;

        nriRT.CmdDispatchRays(*m_CommandBuffer, desc);
        ++m_Counters.Dispatches;
        return true;
    }

} // namespace Kite::RHI
