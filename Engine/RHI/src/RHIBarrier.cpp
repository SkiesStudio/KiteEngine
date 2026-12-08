#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Log.hpp>

namespace Kite::RHI {

    nri::Layout ToNRILayout(RHIResourceLayout layout) {
        switch (layout) {
            case RHIResourceLayout::Undefined:                      return nri::Layout::UNDEFINED;
            case RHIResourceLayout::General:                        return nri::Layout::GENERAL;
            case RHIResourceLayout::Present:                        return nri::Layout::PRESENT;
            case RHIResourceLayout::ColorAttachment:                return nri::Layout::COLOR_ATTACHMENT;
            case RHIResourceLayout::DepthStencilWrite:              return nri::Layout::DEPTH_STENCIL_ATTACHMENT;
            case RHIResourceLayout::DepthStencilRead:               return nri::Layout::DEPTH_STENCIL_READONLY;
            case RHIResourceLayout::DepthReadonlyStencilAttachment: return nri::Layout::DEPTH_READONLY_STENCIL_ATTACHMENT;
            case RHIResourceLayout::DepthAttachmentStencilReadonly: return nri::Layout::DEPTH_ATTACHMENT_STENCIL_READONLY;
            case RHIResourceLayout::ShaderResource:                 return nri::Layout::SHADER_RESOURCE;
            case RHIResourceLayout::ShaderResourceStorage:          return nri::Layout::SHADER_RESOURCE_STORAGE;
            case RHIResourceLayout::CopySource:                     return nri::Layout::COPY_SOURCE;
            case RHIResourceLayout::CopyDest:                       return nri::Layout::COPY_DESTINATION;
            case RHIResourceLayout::ResolveSource:                  return nri::Layout::RESOLVE_SOURCE;
            case RHIResourceLayout::ResolveDest:                    return nri::Layout::RESOLVE_DESTINATION;
            default:                                                return nri::Layout::UNDEFINED;
        }
    }

    nri::AccessBits ToNRIAccessBits(RHIAccess access) {
        uint32_t bits = 0;
        if ((access & RHIAccess::IndexBuffer) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::INDEX_BUFFER);
        if ((access & RHIAccess::VertexBuffer) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::VERTEX_BUFFER);
        if ((access & RHIAccess::ConstantBuffer) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::CONSTANT_BUFFER);
        if ((access & RHIAccess::ArgumentBuffer) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::ARGUMENT_BUFFER);
        if ((access & RHIAccess::ColorAttachmentRead) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::COLOR_ATTACHMENT_READ);
        if ((access & RHIAccess::ColorAttachmentWrite) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::COLOR_ATTACHMENT_WRITE);
        if ((access & RHIAccess::DepthStencilAttachmentRead) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_READ);
        if ((access & RHIAccess::DepthStencilAttachmentWrite) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE);
        if ((access & RHIAccess::ShaderResourceRead) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::SHADER_RESOURCE);
        if ((access & RHIAccess::ShaderResourceStorage) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::SHADER_RESOURCE_STORAGE);
        if ((access & RHIAccess::CopySource) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::COPY_SOURCE);
        if ((access & RHIAccess::CopyDest) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::COPY_DESTINATION);
        if ((access & RHIAccess::ResolveSource) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::RESOLVE_SOURCE);
        if ((access & RHIAccess::ResolveDest) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::RESOLVE_DESTINATION);
        if ((access & RHIAccess::HostRead) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::HOST_READ);
        if ((access & RHIAccess::HostWrite) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::HOST_WRITE);
        if ((access & RHIAccess::AccelerationStructureRead) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::ACCELERATION_STRUCTURE_READ);
        if ((access & RHIAccess::AccelerationStructureWrite) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::ACCELERATION_STRUCTURE_WRITE);
        if ((access & RHIAccess::Scratch) != RHIAccess::None) bits |= static_cast<uint32_t>(nri::AccessBits::SCRATCH_BUFFER);
        return static_cast<nri::AccessBits>(bits);
    }

    nri::StageBits ToNRIStageBits(RHIPipelineStage stage) {
        if (stage == RHIPipelineStage::None) return nri::StageBits::NONE;
        if (stage == RHIPipelineStage::AllCommands) return nri::StageBits::ALL;

        uint32_t bits = 0;
        if ((stage & RHIPipelineStage::IndexInput) != RHIPipelineStage::None) bits |= static_cast<uint32_t>(nri::StageBits::INDEX_INPUT);
        if ((stage & RHIPipelineStage::VertexShader) != RHIPipelineStage::None) bits |= static_cast<uint32_t>(nri::StageBits::VERTEX_SHADER);
        if ((stage & RHIPipelineStage::FragmentShader) != RHIPipelineStage::None) bits |= static_cast<uint32_t>(nri::StageBits::FRAGMENT_SHADER);
        if ((stage & RHIPipelineStage::DepthStencilAttachment) != RHIPipelineStage::None) bits |= static_cast<uint32_t>(nri::StageBits::DEPTH_STENCIL_ATTACHMENT);
        if ((stage & RHIPipelineStage::ColorAttachment) != RHIPipelineStage::None) bits |= static_cast<uint32_t>(nri::StageBits::COLOR_ATTACHMENT);
        if ((stage & RHIPipelineStage::ComputeShader) != RHIPipelineStage::None) bits |= static_cast<uint32_t>(nri::StageBits::COMPUTE_SHADER);
        if ((stage & RHIPipelineStage::RayTracing) != RHIPipelineStage::None) {
            const auto& caps = RHIDevice::Get().GetCapabilities();
            if (caps.SupportsRayTracingPipeline) {
                bits |= static_cast<uint32_t>(nri::StageBits::RAY_TRACING_SHADERS);
            }
        }
        if ((stage & RHIPipelineStage::AccelerationStructure) != RHIPipelineStage::None) {
            if (RHIDevice::Get().HasRayTracingInterface()) {
                bits |= static_cast<uint32_t>(nri::StageBits::ACCELERATION_STRUCTURE);
            }
        }
        if ((stage & RHIPipelineStage::Copy) != RHIPipelineStage::None) bits |= static_cast<uint32_t>(nri::StageBits::COPY);
        if ((stage & RHIPipelineStage::Resolve) != RHIPipelineStage::None) bits |= static_cast<uint32_t>(nri::StageBits::RESOLVE);
        if ((stage & RHIPipelineStage::Host) != RHIPipelineStage::None) bits |= static_cast<uint32_t>(nri::StageBits::HOST);
        if ((stage & RHIPipelineStage::Indirect) != RHIPipelineStage::None) bits |= static_cast<uint32_t>(nri::StageBits::INDIRECT);
        return static_cast<nri::StageBits>(bits);
    }

    RHIAccess GetDefaultAccessForLayout(RHIResourceLayout layout) {
        switch (layout) {
            case RHIResourceLayout::Undefined:
                return RHIAccess::None;
            case RHIResourceLayout::General:
                return RHIAccess::ShaderResourceRead | RHIAccess::ShaderResourceStorage;
            case RHIResourceLayout::Present:
                return RHIAccess::None;
            case RHIResourceLayout::ColorAttachment:
                return RHIAccess::ColorAttachment;
            case RHIResourceLayout::DepthStencilWrite:
                return RHIAccess::DepthStencilAttachment;
            case RHIResourceLayout::DepthStencilRead:
                return RHIAccess::DepthStencilAttachmentRead;
            case RHIResourceLayout::DepthReadonlyStencilAttachment:
                return RHIAccess::DepthStencilAttachmentRead | RHIAccess::DepthStencilAttachmentWrite;
            case RHIResourceLayout::DepthAttachmentStencilReadonly:
                return RHIAccess::DepthStencilAttachmentWrite | RHIAccess::DepthStencilAttachmentRead;
            case RHIResourceLayout::ShaderResource:
                return RHIAccess::ShaderResourceRead;
            case RHIResourceLayout::ShaderResourceStorage:
                return RHIAccess::ShaderResourceStorage;
            case RHIResourceLayout::CopySource:
                return RHIAccess::CopySource;
            case RHIResourceLayout::CopyDest:
                return RHIAccess::CopyDest;
            case RHIResourceLayout::ResolveSource:
                return RHIAccess::ResolveSource;
            case RHIResourceLayout::ResolveDest:
                return RHIAccess::ResolveDest;
            default:
                return RHIAccess::None;
        }
    }

    RHIPipelineStage GetDefaultStageForLayout(RHIResourceLayout layout) {
        switch (layout) {
            case RHIResourceLayout::Undefined:
                return RHIPipelineStage::None;
            case RHIResourceLayout::General:
                return RHIPipelineStage::AllShaders;
            case RHIResourceLayout::Present:
                return RHIPipelineStage::None;
            case RHIResourceLayout::ColorAttachment:
                return RHIPipelineStage::ColorAttachment;
            case RHIResourceLayout::DepthStencilWrite:
            case RHIResourceLayout::DepthStencilRead:
            case RHIResourceLayout::DepthReadonlyStencilAttachment:
            case RHIResourceLayout::DepthAttachmentStencilReadonly:
                return RHIPipelineStage::DepthStencilAttachment;
            case RHIResourceLayout::ShaderResource:
                return RHIPipelineStage::AllShaders;
            case RHIResourceLayout::ShaderResourceStorage:
                return RHIPipelineStage::ComputeShader | RHIPipelineStage::FragmentShader;
            case RHIResourceLayout::CopySource:
            case RHIResourceLayout::CopyDest:
                return RHIPipelineStage::Copy;
            case RHIResourceLayout::ResolveSource:
            case RHIResourceLayout::ResolveDest:
                return RHIPipelineStage::Resolve;
            default:
                return RHIPipelineStage::None;
        }
    }

    RHIPipelineStage GetDefaultStageForBufferAccess(RHIAccess access) {
        RHIPipelineStage stages = RHIPipelineStage::None;
        if ((access & RHIAccess::IndexBuffer) != RHIAccess::None) stages |= RHIPipelineStage::IndexInput;
        if ((access & RHIAccess::VertexBuffer) != RHIAccess::None) stages |= RHIPipelineStage::VertexShader;
        if ((access & (RHIAccess::ConstantBuffer | RHIAccess::ShaderResourceRead)) != RHIAccess::None) stages |= RHIPipelineStage::AllShaders;
        if ((access & RHIAccess::ArgumentBuffer) != RHIAccess::None) stages |= RHIPipelineStage::Indirect;
        if ((access & RHIAccess::ShaderResourceStorage) != RHIAccess::None) stages |= (RHIPipelineStage::ComputeShader | RHIPipelineStage::FragmentShader);
        if ((access & (RHIAccess::CopySource | RHIAccess::CopyDest)) != RHIAccess::None) stages |= RHIPipelineStage::Copy;
        if ((access & (RHIAccess::ResolveSource | RHIAccess::ResolveDest)) != RHIAccess::None) stages |= RHIPipelineStage::Resolve;
        if ((access & (RHIAccess::HostRead | RHIAccess::HostWrite)) != RHIAccess::None) stages |= RHIPipelineStage::Host;
        if ((access & RHIAccess::AccelerationStructureWrite) != RHIAccess::None) stages |= RHIPipelineStage::AccelerationStructure;
        if ((access & RHIAccess::AccelerationStructureRead) != RHIAccess::None) {
            stages |= (RHIPipelineStage::ComputeShader | RHIPipelineStage::RayTracing | RHIPipelineStage::AccelerationStructure);
        }
        if ((access & RHIAccess::Scratch) != RHIAccess::None) stages |= RHIPipelineStage::AccelerationStructure;
        return stages == RHIPipelineStage::None ? RHIPipelineStage::AllCommands : stages;
    }

    nri::TextureBarrierDesc RHITextureBarrier::ToNRIDesc() const {
        nri::TextureBarrierDesc desc = {};
        desc.texture = Texture;
        desc.before.layout = ToNRILayout(BeforeLayout);
        desc.before.access = ToNRIAccessBits(BeforeAccess);
        desc.before.stages = ToNRIStageBits(BeforeStage);

        desc.after.layout = ToNRILayout(AfterLayout);
        desc.after.access = ToNRIAccessBits(AfterAccess);
        desc.after.stages = ToNRIStageBits(AfterStage);

        desc.mipOffset = MipOffset;
        desc.mipNum = MipNum;
        desc.layerOffset = LayerOffset;
        desc.layerNum = LayerNum;
        desc.planes = Planes;
        return desc;
    }

    nri::BufferBarrierDesc RHIBufferBarrier::ToNRIDesc() const {
        nri::BufferBarrierDesc desc = {};
        desc.buffer = Buffer;
        desc.before.access = ToNRIAccessBits(BeforeAccess);
        desc.before.stages = ToNRIStageBits(BeforeStage);
        desc.after.access = ToNRIAccessBits(AfterAccess);
        desc.after.stages = ToNRIStageBits(AfterStage);
        return desc;
    }

    nri::GlobalBarrierDesc RHIGlobalBarrier::ToNRIDesc() const {
        nri::GlobalBarrierDesc desc = {};
        desc.before.access = ToNRIAccessBits(BeforeAccess);
        desc.before.stages = ToNRIStageBits(BeforeStage);
        desc.after.access = ToNRIAccessBits(AfterAccess);
        desc.after.stages = ToNRIStageBits(AfterStage);
        return desc;
    }

    // =========================================================================
    // RHIResourceStateTracker Implementation
    // =========================================================================

    void RHIResourceStateTracker::TrackTexture(nri::Texture* texture, RHIResourceLayout initialLayout) {
        if (!texture) return;
        m_TextureStates[texture] = initialLayout;
    }

    RHIResourceLayout RHIResourceStateTracker::GetTextureState(nri::Texture* texture) const {
        auto it = m_TextureStates.find(texture);
        if (it != m_TextureStates.end()) {
            return it->second;
        }
        return RHIResourceLayout::Undefined;
    }

    void RHIResourceStateTracker::TrackTextureSubresources(nri::Texture* texture, uint16_t mipCount, uint16_t layerCount,
                                                           RHIResourceLayout initialLayout) {
        if (!texture) return;
        const uint16_t mips = std::max<uint16_t>(1u, mipCount);
        const uint16_t layers = std::max<uint16_t>(1u, layerCount);
        auto& sub = m_SubresourceStates[texture];
        sub.MipCount = mips;
        sub.LayerCount = layers;
        sub.Layouts.assign(static_cast<size_t>(mips) * layers, initialLayout);
        m_TextureStates[texture] = initialLayout;
    }

    RHIResourceLayout RHIResourceStateTracker::GetTextureSubresourceState(nri::Texture* texture, uint16_t mip, uint16_t layer) const {
        auto it = m_SubresourceStates.find(texture);
        if (it != m_SubresourceStates.end()) {
            const auto& sub = it->second;
            if (mip < sub.MipCount && layer < sub.LayerCount) {
                return sub.Layouts[static_cast<size_t>(layer) * sub.MipCount + mip];
            }
            return RHIResourceLayout::Undefined;
        }
        return GetTextureState(texture);
    }

    bool RHIResourceStateTracker::TransitionTexture(nri::Texture* texture, RHIResourceLayout targetLayout, RHIBarrierGroup& outBarriers) {
        if (!texture) return false;
        if (m_SubresourceStates.find(texture) != m_SubresourceStates.end()) {
            return TransitionTextureSubresource(texture, RHISubresourceRange::Whole(), targetLayout, outBarriers);
        }

        RHIResourceLayout currentLayout = RHIResourceLayout::Undefined;
        auto it = m_TextureStates.find(texture);
        if (it != m_TextureStates.end()) {
            currentLayout = it->second;
        }

        // Redundant transition elision: if already in target layout, do nothing!
        if (currentLayout == targetLayout && currentLayout != RHIResourceLayout::Undefined) {
            return false;
        }

        // Add barrier
        outBarriers.AddTexture(texture, currentLayout, targetLayout);
        m_TextureStates[texture] = targetLayout;
        return true;
    }

    bool RHIResourceStateTracker::TransitionTextureSubresource(nri::Texture* texture,
                                                               const RHISubresourceRange& range,
                                                               RHIResourceLayout targetLayout,
                                                               RHIBarrierGroup& outBarriers) {
        if (!texture) return false;
        auto subIt = m_SubresourceStates.find(texture);
        if (subIt == m_SubresourceStates.end()) {
            if (range.IsWholeResource()) {
                return TransitionTexture(texture, targetLayout, outBarriers);
            }
            const uint16_t initMips = range.MipNum == nri::REMAINING
                ? std::max<uint16_t>(1u, range.MipOffset + 1u)
                : std::max<uint16_t>(1u, static_cast<uint16_t>(range.MipOffset + range.MipNum));
            const uint16_t initLayers = range.LayerNum == nri::REMAINING
                ? std::max<uint16_t>(1u, range.LayerOffset + 1u)
                : std::max<uint16_t>(1u, static_cast<uint16_t>(range.LayerOffset + range.LayerNum));
            const RHIResourceLayout baseLayout = GetTextureState(texture);
            TrackTextureSubresources(texture, initMips, initLayers, baseLayout);
            subIt = m_SubresourceStates.find(texture);
        }

        auto& sub = subIt->second;
        if (range.MipOffset >= sub.MipCount || range.LayerOffset >= sub.LayerCount) return false;
        const uint16_t mips = range.MipNum == nri::REMAINING
            ? static_cast<uint16_t>(sub.MipCount - range.MipOffset)
            : std::min<uint16_t>(range.MipNum, static_cast<uint16_t>(sub.MipCount - range.MipOffset));
        const uint16_t layers = range.LayerNum == nri::REMAINING
            ? static_cast<uint16_t>(sub.LayerCount - range.LayerOffset)
            : std::min<uint16_t>(range.LayerNum, static_cast<uint16_t>(sub.LayerCount - range.LayerOffset));
        if (mips == 0 || layers == 0) return false;

        std::vector<RHITextureBarrier> emitted;
        for (uint16_t layer = range.LayerOffset; layer < range.LayerOffset + layers; ++layer) {
            uint16_t runStart = 0;
            uint16_t runCount = 0;
            RHIResourceLayout runBefore = RHIResourceLayout::Undefined;
            auto flushRun = [&]() {
                if (runCount == 0) return;
                const RHISubresourceRange subRange = RHISubresourceRange::MipRange(
                    runStart, runCount, layer, 1, range.Planes);
                emitted.emplace_back(texture, runBefore, targetLayout, subRange);
                runCount = 0;
            };
            for (uint16_t mip = range.MipOffset; mip < range.MipOffset + mips; ++mip) {
                const size_t idx = static_cast<size_t>(layer) * sub.MipCount + mip;
                const RHIResourceLayout currentLayout = sub.Layouts[idx];
                const bool needsBarrier = !(currentLayout == targetLayout && currentLayout != RHIResourceLayout::Undefined);
                if (!needsBarrier) {
                    flushRun();
                    continue;
                }
                if (runCount == 0 || runBefore != currentLayout) {
                    flushRun();
                    runStart = mip;
                    runCount = 1;
                    runBefore = currentLayout;
                } else {
                    ++runCount;
                }
                sub.Layouts[idx] = targetLayout;
            }
            flushRun();
        }
        if (emitted.empty()) return false;

        // Coalesce contiguous layers that share identical before/after layout and mip span.
        std::vector<RHITextureBarrier> coalesced;
        coalesced.reserve(emitted.size());
        for (const auto& b : emitted) {
            if (!coalesced.empty()) {
                auto& prev = coalesced.back();
                if (prev.BeforeLayout == b.BeforeLayout && prev.AfterLayout == b.AfterLayout &&
                    prev.MipOffset == b.MipOffset && prev.MipNum == b.MipNum &&
                    prev.Planes == b.Planes &&
                    static_cast<uint32_t>(prev.LayerOffset) + prev.LayerNum == b.LayerOffset) {
                    prev.LayerNum = static_cast<uint16_t>(prev.LayerNum + b.LayerNum);
                    continue;
                }
            }
            coalesced.push_back(b);
        }
        for (auto& b : coalesced) {
            if (b.MipOffset == 0 && b.MipNum == sub.MipCount &&
                b.LayerOffset == 0 && b.LayerNum == sub.LayerCount) {
                b.MipNum = nri::REMAINING;
                b.LayerNum = nri::REMAINING;
            }
            outBarriers.AddTexture(b);
        }
        return true;
    }

    void RHIResourceStateTracker::TrackBuffer(nri::Buffer* buffer, RHIAccess initialAccess, RHIPipelineStage initialStage) {
        if (!buffer) return;
        m_BufferStates[buffer] = { initialAccess, initialStage };
    }

    RHIAccess RHIResourceStateTracker::GetBufferAccess(nri::Buffer* buffer) const {
        auto it = m_BufferStates.find(buffer);
        if (it != m_BufferStates.end()) {
            return it->second.Access;
        }
        return RHIAccess::None;
    }

    RHIPipelineStage RHIResourceStateTracker::GetBufferStage(nri::Buffer* buffer) const {
        auto it = m_BufferStates.find(buffer);
        if (it != m_BufferStates.end()) {
            return it->second.Stage;
        }
        return RHIPipelineStage::None;
    }

    bool RHIResourceStateTracker::TransitionBuffer(nri::Buffer* buffer, RHIAccess targetAccess, RHIPipelineStage targetStage, RHIBarrierGroup& outBarriers) {
        if (!buffer) return false;

        RHIAccess currentAccess = RHIAccess::None;
        RHIPipelineStage currentStage = RHIPipelineStage::None;
        auto it = m_BufferStates.find(buffer);
        if (it != m_BufferStates.end()) {
            currentAccess = it->second.Access;
            currentStage = it->second.Stage;
        }

        // Redundant transition elision: if already in target access and target stage, do nothing!
        if (currentAccess == targetAccess && currentStage == targetStage && currentAccess != RHIAccess::None) {
            return false;
        }

        outBarriers.AddBuffer(buffer, currentAccess, targetAccess, currentStage, targetStage);
        m_BufferStates[buffer] = { targetAccess, targetStage };
        return true;
    }

    void RHIResourceStateTracker::Reset() {
        m_TextureStates.clear();
        m_SubresourceStates.clear();
        m_BufferStates.clear();
    }

}
