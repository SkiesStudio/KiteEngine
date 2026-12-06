#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIStreamer.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#if defined(_WIN32)
#include <d3d12.h>
#endif

namespace Kite::RHI {

    namespace {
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
                if (!resources.BuildBufferBarrier(
                        cmdBuf,
                        RHIBufferBarrier(buffer, RHIAccess::None, RHIAccess::ConstantBuffer,
                                         RHIPipelineStage::None, RHIPipelineStage::AllShaders).ToNRIDesc(),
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
            m_ScratchBarrierGroup.AddBuffer(buffer, RHIAccess::None, RHIAccess::ConstantBuffer,
                                            RHIPipelineStage::None, RHIPipelineStage::AllShaders);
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

    void RHICommandBuffer::BeginRendering(const nri::RenderingDesc& renderingDesc) {
        if (!CanRecord()) return;
        auto retainAttachment = [&](const nri::AttachmentDesc& attachment) {
            return RetainNative(attachment.descriptor) && RetainNative(attachment.resolveDst);
        };
        if (renderingDesc.colorNum && !renderingDesc.colors) return;
        for (uint32_t i = 0; i < renderingDesc.colorNum; ++i) if (!retainAttachment(renderingDesc.colors[i])) return;
        if (!retainAttachment(renderingDesc.depth) || !retainAttachment(renderingDesc.stencil) || !RetainNative(renderingDesc.shadingRate)) return;
        auto& resources = RHIDevice::Get().GetResources();
        m_ScratchBarrierGroup.Clear();
        for (uint32_t i = 0; i < renderingDesc.colorNum; ++i) {
            if (auto* texture = resources.GetTextureForAlias(renderingDesc.colors[i].descriptor))
                m_ScratchBarrierGroup.AddTexture(texture, RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
            if (auto* texture = resources.GetTextureForAlias(renderingDesc.colors[i].resolveDst))
                m_ScratchBarrierGroup.AddTexture(texture, RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);
        }
        if (auto* texture = resources.GetTextureForAlias(renderingDesc.depth.descriptor))
            m_ScratchBarrierGroup.AddTexture(texture, RHIResourceLayout::Undefined, RHIResourceLayout::DepthStencilWrite);
        if (!m_ScratchBarrierGroup.IsEmpty()) {
            PipelineBarrier(m_ScratchBarrierGroup);
        }
        if (!CanRecord()) return;
        if (!RHIDevice::Get().GetResources().SetRendering(m_CommandBuffer, true)) return;
        RHIDevice::Get().GetNRICore().CmdBeginRendering(*m_CommandBuffer, renderingDesc);
    }

    void RHICommandBuffer::EndRendering() {
        if (!CanRecord()) return;
        if (!RHIDevice::Get().GetResources().SetRendering(m_CommandBuffer, false)) return;
        RHIDevice::Get().GetNRICore().CmdEndRendering(*m_CommandBuffer);
    }

    void RHICommandBuffer::ClearAttachments(const nri::ClearAttachmentDesc* clearDescs, uint32_t clearDescNum, const nri::Rect* rects, uint32_t rectNum) {
        if (!CanRecord() || !clearDescs || clearDescNum == 0) return;
        RHIDevice::Get().GetNRICore().CmdClearAttachments(*m_CommandBuffer, clearDescs, clearDescNum, rects, rectNum);
    }

    void RHICommandBuffer::ResolveTexture(nri::Texture* dstTexture, const nri::Texture* srcTexture, nri::ResolveOp resolveOp) {
        if (!CanRecord() || !dstTexture || !srcTexture) return;
        if (!RetainNative(dstTexture) || !RetainNative(srcTexture)) return;
        TransitionTexture(dstTexture, RHIResourceLayout::Undefined, RHIResourceLayout::ResolveDest);
        TransitionTexture(const_cast<nri::Texture*>(srcTexture), RHIResourceLayout::Undefined, RHIResourceLayout::ResolveSource);
        if (!CanRecord()) return;
        RHIDevice::Get().GetNRICore().CmdResolveTexture(*m_CommandBuffer, *dstTexture, nullptr, *srcTexture, nullptr, resolveOp);
    }

    void RHICommandBuffer::Draw(const nri::DrawDesc& drawDesc) {
        if (!CanRecord()) return;
        RHIDevice::Get().GetNRICore().CmdDraw(*m_CommandBuffer, drawDesc);
        ++m_Counters.DrawCalls;
        const uint64_t instances = drawDesc.instanceNum > 0u ? static_cast<uint64_t>(drawDesc.instanceNum) : 1ull;
        const uint64_t primitives = static_cast<uint64_t>(drawDesc.vertexNum / 3u) * instances;
        m_Counters.TrianglesSubmitted += primitives;
        m_Counters.PrimitivesSubmitted += primitives;
    }

    void RHICommandBuffer::Draw(uint32_t vertexNum, uint32_t instanceNum, uint32_t baseVertex, uint32_t baseInstance) {
        nri::DrawDesc desc = {};
        desc.vertexNum = vertexNum;
        desc.instanceNum = instanceNum;
        desc.baseVertex = baseVertex;
        desc.baseInstance = baseInstance;
        Draw(desc);
    }

    void RHICommandBuffer::DrawIndexed(const nri::DrawIndexedDesc& drawIndexedDesc) {
        if (!CanRecord()) return;
        RHIDevice::Get().GetNRICore().CmdDrawIndexed(*m_CommandBuffer, drawIndexedDesc);
        ++m_Counters.DrawCalls;
        const uint64_t instances = drawIndexedDesc.instanceNum > 0u ? static_cast<uint64_t>(drawIndexedDesc.instanceNum) : 1ull;
        const uint64_t primitives = static_cast<uint64_t>(drawIndexedDesc.indexNum / 3u) * instances;
        m_Counters.TrianglesSubmitted += primitives;
        m_Counters.PrimitivesSubmitted += primitives;
    }

    void RHICommandBuffer::DrawIndexed(uint32_t indexNum, uint32_t instanceNum, uint32_t baseIndex, int32_t baseVertex, uint32_t baseInstance) {
        nri::DrawIndexedDesc desc = {};
        desc.indexNum = indexNum;
        desc.instanceNum = instanceNum;
        desc.baseIndex = baseIndex;
        desc.baseVertex = baseVertex;
        desc.baseInstance = baseInstance;
        DrawIndexed(desc);
    }

    void RHICommandBuffer::Dispatch(const nri::DispatchDesc& dispatchDesc) {
        if (!CanRecord()) return;
        RHIDevice::Get().GetNRICore().CmdDispatch(*m_CommandBuffer, dispatchDesc);
        ++m_Counters.Dispatches;
    }

    void RHICommandBuffer::Dispatch(uint32_t x, uint32_t y, uint32_t z) {
        nri::DispatchDesc desc = {};
        desc.workGroupNumX = x;
        desc.workGroupNumY = y;
        desc.workGroupNumZ = z;
        Dispatch(desc);
    }

    void RHICommandBuffer::DrawIndirect(const nri::Buffer& buffer, uint64_t offset, uint32_t drawNum, uint32_t stride, const nri::Buffer* countBuffer, uint64_t countBufferOffset) {
        if (!CanRecord() || drawNum == 0) return;
        if (!RetainNative(&buffer) || !RetainNative(countBuffer)) return;
        TransitionBuffer(const_cast<nri::Buffer*>(&buffer), RHIAccess::None, RHIAccess::ArgumentBuffer);
        if (countBuffer) TransitionBuffer(const_cast<nri::Buffer*>(countBuffer), RHIAccess::None, RHIAccess::ArgumentBuffer);
        if (!CanRecord()) return;
        auto& rhiDevice = RHIDevice::Get();
        const auto& core = rhiDevice.GetNRICore();
        if (core.CmdDrawIndirect) {
            core.CmdDrawIndirect(*m_CommandBuffer, buffer, offset, drawNum, stride, countBuffer, countBufferOffset);
            ++m_Counters.DrawCalls;
            ++m_Counters.IndirectDrawCalls;
        }
    }

    void RHICommandBuffer::DrawIndirect(const RHIBuffer& buffer, uint64_t offset, uint32_t drawNum, uint32_t stride, const RHIBuffer* countBuffer, uint64_t countBufferOffset) {
        if (!buffer.GetNative()) return;
        DrawIndirect(*buffer.GetNative(), offset, drawNum, stride, countBuffer ? countBuffer->GetNative() : nullptr, countBufferOffset);
    }

    void RHICommandBuffer::DrawIndirect(const RHIStreamedBuffer& streamBuffer, uint32_t drawNum, uint32_t stride) {
        if (!streamBuffer.Buffer) return;
        DrawIndirect(*streamBuffer.Buffer, streamBuffer.Offset, drawNum, stride);
    }

    void RHICommandBuffer::DrawIndexedIndirect(const nri::Buffer& buffer, uint64_t offset, uint32_t drawNum, uint32_t stride, const nri::Buffer* countBuffer, uint64_t countBufferOffset) {
        if (!CanRecord() || drawNum == 0) return;
        if (!RetainNative(&buffer) || !RetainNative(countBuffer)) return;
        TransitionBuffer(const_cast<nri::Buffer*>(&buffer), RHIAccess::None, RHIAccess::ArgumentBuffer);
        if (countBuffer) TransitionBuffer(const_cast<nri::Buffer*>(countBuffer), RHIAccess::None, RHIAccess::ArgumentBuffer);
        if (!CanRecord()) return;
        auto& rhiDevice = RHIDevice::Get();
        const auto& core = rhiDevice.GetNRICore();
        if (core.CmdDrawIndexedIndirect) {
            core.CmdDrawIndexedIndirect(*m_CommandBuffer, buffer, offset, drawNum, stride, countBuffer, countBufferOffset);
            ++m_Counters.DrawCalls;
            ++m_Counters.IndirectDrawCalls;
        }
    }

    void RHICommandBuffer::DrawIndexedIndirect(const RHIBuffer& buffer, uint64_t offset, uint32_t drawNum, uint32_t stride, const RHIBuffer* countBuffer, uint64_t countBufferOffset) {
        if (!buffer.GetNative()) return;
        DrawIndexedIndirect(*buffer.GetNative(), offset, drawNum, stride, countBuffer ? countBuffer->GetNative() : nullptr, countBufferOffset);
    }

    void RHICommandBuffer::DrawIndexedIndirect(const RHIStreamedBuffer& streamBuffer, uint32_t drawNum, uint32_t stride) {
        if (!streamBuffer.Buffer) return;
        DrawIndexedIndirect(*streamBuffer.Buffer, streamBuffer.Offset, drawNum, stride);
    }

    void RHICommandBuffer::DispatchIndirect(const nri::Buffer& buffer, uint64_t offset) {
        if (!CanRecord()) return;
        if (!RetainNative(&buffer)) return;
        TransitionBuffer(const_cast<nri::Buffer*>(&buffer), RHIAccess::None, RHIAccess::ArgumentBuffer);
        if (!CanRecord()) return;
        auto& rhiDevice = RHIDevice::Get();
        const auto& core = rhiDevice.GetNRICore();
        if (core.CmdDispatchIndirect) {
            core.CmdDispatchIndirect(*m_CommandBuffer, buffer, offset);
            ++m_Counters.Dispatches;
        }
    }

    void RHICommandBuffer::DispatchIndirect(const RHIBuffer& buffer, uint64_t offset) {
        if (!buffer.GetNative()) return;
        DispatchIndirect(*buffer.GetNative(), offset);
    }

    void RHICommandBuffer::DispatchIndirect(const RHIStreamedBuffer& streamBuffer) {
        if (!streamBuffer.Buffer) return;
        DispatchIndirect(*streamBuffer.Buffer, streamBuffer.Offset);
    }

    bool RHICommandBuffer::DrawMeshTasks(uint32_t x, uint32_t y, uint32_t z) {
        const auto& device = RHIDevice::Get();
        if (!CanRecord() || !device.GetCapabilities().SupportsMeshShaderInterface || !x || !y || !z) return false;

        // Use the common dispatch domain for pipelines with and without a task stage.
        const auto& stages = device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).shaderStage;
        if (x > (std::min)(stages.task.dispatchMaxDim[0], stages.mesh.dispatchMaxDim[0]) ||
            y > (std::min)(stages.task.dispatchMaxDim[1], stages.mesh.dispatchMaxDim[1]) ||
            z > (std::min)(stages.task.dispatchMaxDim[2], stages.mesh.dispatchMaxDim[2])) return false;
        const uint64_t maxGroups = (std::min)(stages.task.dispatchWorkGroupMaxNum, stages.mesh.dispatchWorkGroupMaxNum);
        if (static_cast<uint64_t>(x) * y > maxGroups / z) return false;

        device.GetNRIMeshShader().CmdDrawMeshTasks(*m_CommandBuffer, { x, y, z });
        ++m_Counters.DrawCalls;
        return true;
    }

    namespace {
        bool ValidateAndRetainIndirectDraw(nri::CommandBuffer* commandBuffer,
                                           RHICommandBuffer& owner,
                                           const RHIBuffer& argBuffer,
                                           uint64_t argOffset,
                                           uint32_t maxDrawNum,
                                           uint32_t stride,
                                           uint32_t commandSize,
                                           const RHIBuffer* countBuffer,
                                           uint64_t countOffset) {
            auto& rhiDevice = RHIDevice::Get();
            const auto& caps = rhiDevice.GetCapabilities();
            if (!argBuffer.IsValid() || !argBuffer.GetNative() ||
                (argOffset % 4u) != 0 || (stride % 4u) != 0 || stride < commandSize) {
                return false;
            }
            if (caps.MaxDrawIndirectCount > 0 && maxDrawNum > caps.MaxDrawIndirectCount) {
                return false;
            }
            const uint64_t requiredBytes = maxDrawNum == 0
                ? 0ull
                : static_cast<uint64_t>(commandSize) +
                      static_cast<uint64_t>(maxDrawNum - 1u) * static_cast<uint64_t>(stride);
            if (argOffset > argBuffer.GetSize() || requiredBytes > argBuffer.GetSize() - argOffset) {
                return false;
            }
            if (countBuffer) {
                if (!caps.SupportsDrawIndirectCount || !countBuffer->IsValid() || !countBuffer->GetNative() ||
                    (countOffset % 4u) != 0 || countOffset > countBuffer->GetSize() ||
                    sizeof(uint32_t) > countBuffer->GetSize() - countOffset) {
                    return false;
                }
            }
            if (maxDrawNum == 0) {
                return true;
            }
            auto& resources = rhiDevice.GetResources();
            if (!resources.ValidateBufferReadyForAccess(commandBuffer, argBuffer.GetNative(), nri::AccessBits::ARGUMENT_BUFFER)) {
                return false;
            }
            if (countBuffer &&
                !resources.ValidateBufferReadyForAccess(commandBuffer, countBuffer->GetNative(), nri::AccessBits::ARGUMENT_BUFFER)) {
                return false;
            }
            if (!owner.KeepAlive(argBuffer.AcquireLease())) return false;
            if (countBuffer && !owner.KeepAlive(countBuffer->AcquireLease())) return false;
            return true;
        }
    } // namespace

    bool RHICommandBuffer::RecordDrawIndirect(const RHIBuffer& argBuffer, uint64_t argOffset, uint32_t maxDrawNum,
                                              uint32_t stride, const RHIBuffer* countBuffer, uint64_t countOffset) {
        if (!CanRecord()) return false;
        if (!ValidateAndRetainIndirectDraw(m_CommandBuffer, *this, argBuffer, argOffset, maxDrawNum,
                                           stride, sizeof(nri::DrawDesc), countBuffer, countOffset)) {
            return false;
        }
        if (maxDrawNum == 0) return true;
        const auto& core = RHIDevice::Get().GetNRICore();
        if (!core.CmdDrawIndirect) return false;
        core.CmdDrawIndirect(*m_CommandBuffer, *argBuffer.GetNative(), argOffset, maxDrawNum, stride,
                             countBuffer ? countBuffer->GetNative() : nullptr, countOffset);
        ++m_Counters.DrawCalls;
        ++m_Counters.IndirectDrawCalls;
        return true;
    }

    bool RHICommandBuffer::RecordDrawIndexedIndirect(const RHIBuffer& argBuffer, uint64_t argOffset, uint32_t maxDrawNum,
                                                     uint32_t stride, const RHIBuffer* countBuffer, uint64_t countOffset) {
        if (!CanRecord()) return false;
        if (!ValidateAndRetainIndirectDraw(m_CommandBuffer, *this, argBuffer, argOffset, maxDrawNum,
                                           stride, sizeof(nri::DrawIndexedDesc), countBuffer, countOffset)) {
            return false;
        }
        if (maxDrawNum == 0) return true;
        const auto& core = RHIDevice::Get().GetNRICore();
        if (!core.CmdDrawIndexedIndirect) return false;
        core.CmdDrawIndexedIndirect(*m_CommandBuffer, *argBuffer.GetNative(), argOffset, maxDrawNum, stride,
                                    countBuffer ? countBuffer->GetNative() : nullptr, countOffset);
        ++m_Counters.DrawCalls;
        ++m_Counters.IndirectDrawCalls;
        return true;
    }

    bool RHICommandBuffer::DrawMeshTasksIndirect(const RHIBuffer& argBuffer, uint64_t argOffset, uint32_t maxDrawNum,
                                                 uint32_t stride, const RHIBuffer* countBuffer, uint64_t countOffset) {
        if (!CanRecord()) return false;
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.GetCapabilities().SupportsMeshShaderInterface) return false;
        if (!ValidateAndRetainIndirectDraw(m_CommandBuffer, *this, argBuffer, argOffset, maxDrawNum,
                                           stride, sizeof(nri::DrawMeshTasksDesc), countBuffer, countOffset)) {
            return false;
        }
        if (maxDrawNum == 0) return true;
        const auto& meshShader = rhiDevice.GetNRIMeshShader();
        meshShader.CmdDrawMeshTasksIndirect(*m_CommandBuffer, *argBuffer.GetNative(), argOffset, maxDrawNum, stride,
                                            countBuffer ? countBuffer->GetNative() : nullptr, countOffset);
        ++m_Counters.DrawCalls;
        ++m_Counters.IndirectDrawCalls;
        return true;
    }

    bool RHICommandBuffer::RecordDispatchIndirect(const RHIBuffer& argBuffer, uint64_t argOffset) {
        if (!CanRecord()) return false;
        auto& rhiDevice = RHIDevice::Get();
        if (!argBuffer.IsValid() || !argBuffer.GetNative() || (argOffset % 4u) != 0 ||
            argOffset > argBuffer.GetSize() || sizeof(nri::DispatchDesc) > argBuffer.GetSize() - argOffset) {
            return false;
        }
        if (!rhiDevice.GetResources().ValidateBufferReadyForAccess(m_CommandBuffer, argBuffer.GetNative(), nri::AccessBits::ARGUMENT_BUFFER)) {
            return false;
        }
        if (!KeepAlive(argBuffer.AcquireLease())) return false;
        const auto& core = rhiDevice.GetNRICore();
        if (!core.CmdDispatchIndirect) return false;
        core.CmdDispatchIndirect(*m_CommandBuffer, *argBuffer.GetNative(), argOffset);
        ++m_Counters.Dispatches;
        return true;
    }

    bool RHICommandBuffer::Submit(nri::Queue* queue, nri::Fence* waitFence, uint64_t waitValue, nri::Fence* signalFence, uint64_t signalValue) {
        if (!IsExecutable() || m_IsRecording) return false;
        const nri::CommandBuffer* commands = m_CommandBuffer;
        return SubmitBatch(&commands, 1, queue ? queue : m_Queue, waitFence, waitValue, signalFence, signalValue);
    }

    bool RHICommandBuffer::SubmitAsync(RHICompletionToken& outToken, nri::Queue* queue) {
        outToken = {};
        if (!IsExecutable() || m_IsRecording || !m_CommandBuffer) return false;
        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanSubmit()) return false;
        nri::Queue* targetQueue = queue ? queue : (m_Queue ? m_Queue : rhiDevice.GetGraphicsQueue());
        if (!targetQueue) return false;
        const nri::CommandBuffer* commands = m_CommandBuffer;
        nri::QueueSubmitDesc submitDesc = {};
        submitDesc.commandBuffers = &commands;
        submitDesc.commandBufferNum = 1;
        return rhiDevice.Submit(submitDesc, targetQueue, &outToken);
    }

    bool RHICommandBuffer::SubmitBatch(const std::vector<RHICommandBuffer*>& commandBuffers,
                                       nri::Queue* queue,
                                       nri::Fence* waitFence, uint64_t waitValue,
                                       nri::Fence* signalFence, uint64_t signalValue) {
        if (commandBuffers.empty()) return true;

        std::vector<const nri::CommandBuffer*> nativeCmdBuffers;
        nativeCmdBuffers.reserve(commandBuffers.size());
        for (const auto* cb : commandBuffers) {
            if (!cb || !cb->IsValid() || cb->IsRecording() || !cb->IsExecutable()) return false;
            nativeCmdBuffers.push_back(cb->GetNative());
        }
        if (nativeCmdBuffers.empty()) return true;

        return SubmitBatch(nativeCmdBuffers.data(), static_cast<uint32_t>(nativeCmdBuffers.size()),
                           queue, waitFence, waitValue, signalFence, signalValue);
    }

    bool RHICommandBuffer::SubmitBatch(const nri::CommandBuffer* const* commandBuffers, uint32_t count,
                                       nri::Queue* queue,
                                       nri::Fence* waitFence, uint64_t waitValue,
                                       nri::Fence* signalFence, uint64_t signalValue) {
        if (!count) return true;
        if (!commandBuffers) return false;
        for (uint32_t i = 0; i < count; ++i) if (!commandBuffers[i]) return false;
        if (!RHIDevice::Get().CanSubmit()) return false;

        auto& rhiDevice = RHIDevice::Get();
        const auto& core = rhiDevice.GetNRICore();
        if (!queue) {
            queue = rhiDevice.GetGraphicsQueue();
        }
        if (!queue || !core.QueueSubmit) return false;

        nri::FenceSubmitDesc waitDesc = {};
        if (waitFence) {
            waitDesc.fence = waitFence;
            waitDesc.value = waitValue;
            waitDesc.stages = nri::StageBits::ALL;
        }

        nri::FenceSubmitDesc signalDesc = {};
        if (signalFence) {
            signalDesc.fence = signalFence;
            signalDesc.value = signalValue;
            signalDesc.stages = nri::StageBits::ALL;
        }

        nri::QueueSubmitDesc submitDesc = {};
        submitDesc.commandBuffers = commandBuffers;
        submitDesc.commandBufferNum = count;
        if (waitFence) {
            submitDesc.waitFences = &waitDesc;
            submitDesc.waitFenceNum = 1;
        }
        if (signalFence) {
            submitDesc.signalFences = &signalDesc;
            submitDesc.signalFenceNum = 1;
        }

        return rhiDevice.Submit(submitDesc, queue);
    }

    bool RHICommandBuffer::Reset(bool waitForIdle) {
        if (!IsValid() || !m_CommandAllocator) return false;
        auto& rhiDevice = RHIDevice::Get();
        if (rhiDevice.GetResources().HasAccessValidator(m_CommandBuffer)) return false;
        if (!rhiDevice.CanSubmit()) return false;

        const auto& core = rhiDevice.GetNRICore();
        if (waitForIdle && !rhiDevice.WaitIdle()) return false;
        if (!waitForIdle && rhiDevice.GetResources().IsInUse(m_Lease)) {
            rhiDevice.PollCompletedSubmissions();
            if (rhiDevice.GetResources().IsInUse(m_Lease)) return false;
        }
        if (m_NeedsRecreation) {
            const bool initialized = m_OwnsAllocator ? Init(m_Queue) : Init(m_CommandAllocator);
            if (!initialized) return false;
        }
        if (m_OwnsAllocator && core.ResetCommandAllocator) {
            core.ResetCommandAllocator(*m_CommandAllocator);
        }
        rhiDevice.GetResources().AbandonRecording(m_CommandBuffer);
        rhiDevice.GetResources().CollectAfterDrain();
        m_IsRecording = false;
        m_IsExecutable = false;
        return true;
    }

}
