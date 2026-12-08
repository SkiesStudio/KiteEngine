#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <NRI.h>

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#undef min
#undef max
#endif

namespace Kite::RHI {

    // =========================================================================
    // Modern Cross-API Resource Layout & State Enums (Vulkan Sync2 / D3D12 Enhanced)
    // =========================================================================

    enum class RHIResourceLayout : uint8_t {
        Undefined = 0,
        General,
        Present,
        ColorAttachment,
        DepthStencilWrite,
        DepthStencilRead,
        DepthReadonlyStencilAttachment,
        DepthAttachmentStencilReadonly,
        ShaderResource,
        ShaderResourceStorage, // UAV / Read-Write
        CopySource,
        CopyDest,
        ResolveSource,
        ResolveDest
    };

    enum class RHIAccess : uint32_t {
        None                            = 0,
        IndexBuffer                     = 1 << 0,
        VertexBuffer                    = 1 << 1,
        ConstantBuffer                  = 1 << 2,
        ArgumentBuffer                  = 1 << 3,
        ColorAttachmentRead             = 1 << 4,
        ColorAttachmentWrite            = 1 << 5,
        ColorAttachment                 = ColorAttachmentRead | ColorAttachmentWrite,
        DepthStencilAttachmentRead      = 1 << 6,
        DepthStencilAttachmentWrite     = 1 << 7,
        DepthStencilAttachment          = DepthStencilAttachmentRead | DepthStencilAttachmentWrite,
        ShaderResourceRead              = 1 << 8,
        ShaderResourceStorage           = 1 << 9, // UAV Read/Write
        CopySource                      = 1 << 10,
        CopyDest                        = 1 << 11,
        ResolveSource                   = 1 << 12,
        ResolveDest                     = 1 << 13,
        HostRead                        = 1 << 14,
        HostWrite                       = 1 << 15,
        AccelerationStructureRead       = 1 << 16,
        AccelerationStructureWrite      = 1 << 17,
        AccelerationStructure           = AccelerationStructureRead | AccelerationStructureWrite,
        Scratch                         = 1 << 18
    };

    inline constexpr RHIAccess operator|(RHIAccess a, RHIAccess b) {
        return static_cast<RHIAccess>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
    }
    inline constexpr RHIAccess operator&(RHIAccess a, RHIAccess b) {
        return static_cast<RHIAccess>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
    }
    inline constexpr RHIAccess operator~(RHIAccess a) {
        return static_cast<RHIAccess>(~static_cast<uint32_t>(a));
    }
    inline RHIAccess& operator|=(RHIAccess& a, RHIAccess b) {
        a = a | b;
        return a;
    }
    inline RHIAccess& operator&=(RHIAccess& a, RHIAccess b) {
        a = a & b;
        return a;
    }

    enum class RHIPipelineStage : uint32_t {
        None                    = 0,
        IndexInput              = 1 << 0,
        VertexShader            = 1 << 1,
        FragmentShader          = 1 << 2,
        DepthStencilAttachment  = 1 << 3,
        ColorAttachment         = 1 << 4,
        ComputeShader           = 1 << 5,
        RayTracing              = 1 << 6,
        Copy                    = 1 << 7,
        Resolve                 = 1 << 8,
        Host                    = 1 << 9,
        Indirect                = 1 << 10,
        AccelerationStructure   = 1 << 11,
        AllGraphics             = IndexInput | VertexShader | FragmentShader | DepthStencilAttachment | ColorAttachment,
        AllShaders              = VertexShader | FragmentShader | ComputeShader | RayTracing,
        AllCommands             = 0x7FFFFFFF
    };

    inline constexpr RHIPipelineStage operator|(RHIPipelineStage a, RHIPipelineStage b) {
        return static_cast<RHIPipelineStage>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
    }
    inline constexpr RHIPipelineStage operator&(RHIPipelineStage a, RHIPipelineStage b) {
        return static_cast<RHIPipelineStage>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
    }
    inline constexpr RHIPipelineStage operator~(RHIPipelineStage a) {
        return static_cast<RHIPipelineStage>(~static_cast<uint32_t>(a));
    }
    inline RHIPipelineStage& operator|=(RHIPipelineStage& a, RHIPipelineStage b) {
        a = a | b;
        return a;
    }
    inline RHIPipelineStage& operator&=(RHIPipelineStage& a, RHIPipelineStage b) {
        a = a & b;
        return a;
    }

    // =========================================================================
    // NRI Native Mapping & Default Layout Deductions
    // =========================================================================

    KITE_API nri::Layout ToNRILayout(RHIResourceLayout layout);
    KITE_API nri::AccessBits ToNRIAccessBits(RHIAccess access);
    KITE_API nri::StageBits ToNRIStageBits(RHIPipelineStage stage);

    KITE_API RHIAccess GetDefaultAccessForLayout(RHIResourceLayout layout);
    KITE_API RHIPipelineStage GetDefaultStageForLayout(RHIResourceLayout layout);
    KITE_API RHIPipelineStage GetDefaultStageForBufferAccess(RHIAccess access);

    // =========================================================================
    // Subresource Range (Mip / Array Slice / Plane)
    // =========================================================================

    struct RHISubresourceRange {
        uint16_t MipOffset = 0;
        uint16_t MipNum = nri::REMAINING;
        uint16_t LayerOffset = 0;
        uint16_t LayerNum = nri::REMAINING;
        nri::PlaneBits Planes = nri::PlaneBits::ALL;

        bool operator==(const RHISubresourceRange&) const = default;

        bool IsWholeResource() const {
            return MipOffset == 0 && MipNum == nri::REMAINING &&
                   LayerOffset == 0 && LayerNum == nri::REMAINING &&
                   Planes == nri::PlaneBits::ALL;
        }

        static RHISubresourceRange Whole(nri::PlaneBits planes = nri::PlaneBits::ALL) {
            return { 0, nri::REMAINING, 0, nri::REMAINING, planes };
        }

        static RHISubresourceRange Mip(uint16_t mip,
                                       uint16_t layerOffset = 0,
                                       uint16_t layerNum = nri::REMAINING,
                                       nri::PlaneBits planes = nri::PlaneBits::ALL) {
            return { mip, 1, layerOffset, layerNum, planes };
        }

        static RHISubresourceRange MipRange(uint16_t mipOffset,
                                            uint16_t mipNum,
                                            uint16_t layerOffset = 0,
                                            uint16_t layerNum = nri::REMAINING,
                                            nri::PlaneBits planes = nri::PlaneBits::ALL) {
            return { mipOffset, mipNum, layerOffset, layerNum, planes };
        }

        static RHISubresourceRange Layer(uint16_t layer,
                                         uint16_t mipOffset = 0,
                                         uint16_t mipNum = nri::REMAINING,
                                         nri::PlaneBits planes = nri::PlaneBits::ALL) {
            return { mipOffset, mipNum, layer, 1, planes };
        }
    };

    inline bool SubresourceRangesOverlap(const RHISubresourceRange& a, const RHISubresourceRange& b) {
        const uint32_t aMipEnd = (a.MipNum == nri::REMAINING) ? UINT32_MAX : (static_cast<uint32_t>(a.MipOffset) + a.MipNum);
        const uint32_t bMipEnd = (b.MipNum == nri::REMAINING) ? UINT32_MAX : (static_cast<uint32_t>(b.MipOffset) + b.MipNum);
        if (static_cast<uint32_t>(a.MipOffset) >= aMipEnd || static_cast<uint32_t>(b.MipOffset) >= bMipEnd) return false;
        if (aMipEnd <= b.MipOffset || bMipEnd <= a.MipOffset) return false;

        const uint32_t aLayerEnd = (a.LayerNum == nri::REMAINING) ? UINT32_MAX : (static_cast<uint32_t>(a.LayerOffset) + a.LayerNum);
        const uint32_t bLayerEnd = (b.LayerNum == nri::REMAINING) ? UINT32_MAX : (static_cast<uint32_t>(b.LayerOffset) + b.LayerNum);
        if (static_cast<uint32_t>(a.LayerOffset) >= aLayerEnd || static_cast<uint32_t>(b.LayerOffset) >= bLayerEnd) return false;
        if (aLayerEnd <= b.LayerOffset || bLayerEnd <= a.LayerOffset) return false;

        if (a.Planes == nri::PlaneBits::ALL || b.Planes == nri::PlaneBits::ALL) return true;
        return (static_cast<uint32_t>(a.Planes) & static_cast<uint32_t>(b.Planes)) != 0u;
    }

    // =========================================================================
    // Texture, Buffer, and Global Barriers
    // =========================================================================

    struct RHITextureBarrier {
        nri::Texture* Texture = nullptr;
        RHIResourceLayout BeforeLayout = RHIResourceLayout::Undefined;
        RHIResourceLayout AfterLayout = RHIResourceLayout::Undefined;
        RHIAccess BeforeAccess = RHIAccess::None;
        RHIAccess AfterAccess = RHIAccess::None;
        RHIPipelineStage BeforeStage = RHIPipelineStage::None;
        RHIPipelineStage AfterStage = RHIPipelineStage::None;
        uint16_t MipOffset = 0;
        uint16_t MipNum = nri::REMAINING;
        uint16_t LayerOffset = 0;
        uint16_t LayerNum = nri::REMAINING;
        nri::PlaneBits Planes = nri::PlaneBits::ALL;

        RHITextureBarrier() = default;

        // Auto-deduce access bits and pipeline stages from before/after layouts
        RHITextureBarrier(nri::Texture* texture, RHIResourceLayout before, RHIResourceLayout after)
            : Texture(texture)
            , BeforeLayout(before)
            , AfterLayout(after)
            , BeforeAccess(GetDefaultAccessForLayout(before))
            , AfterAccess(GetDefaultAccessForLayout(after))
            , BeforeStage(GetDefaultStageForLayout(before))
            , AfterStage(GetDefaultStageForLayout(after))
        {}

        RHITextureBarrier(nri::Texture* texture, RHIResourceLayout before, RHIResourceLayout after,
                          const RHISubresourceRange& range)
            : Texture(texture)
            , BeforeLayout(before)
            , AfterLayout(after)
            , BeforeAccess(GetDefaultAccessForLayout(before))
            , AfterAccess(GetDefaultAccessForLayout(after))
            , BeforeStage(GetDefaultStageForLayout(before))
            , AfterStage(GetDefaultStageForLayout(after))
            , MipOffset(range.MipOffset)
            , MipNum(range.MipNum)
            , LayerOffset(range.LayerOffset)
            , LayerNum(range.LayerNum)
            , Planes(range.Planes)
        {}

        // Fully explicit constructor
        RHITextureBarrier(nri::Texture* texture,
                          RHIResourceLayout before, RHIResourceLayout after,
                          RHIAccess beforeAccess, RHIAccess afterAccess,
                          RHIPipelineStage beforeStage, RHIPipelineStage afterStage,
                          uint16_t mipOffset = 0, uint16_t mipNum = nri::REMAINING,
                          uint16_t layerOffset = 0, uint16_t layerNum = nri::REMAINING,
                          nri::PlaneBits planes = nri::PlaneBits::ALL)
            : Texture(texture)
            , BeforeLayout(before)
            , AfterLayout(after)
            , BeforeAccess(beforeAccess)
            , AfterAccess(afterAccess)
            , BeforeStage(beforeStage)
            , AfterStage(afterStage)
            , MipOffset(mipOffset)
            , MipNum(mipNum)
            , LayerOffset(layerOffset)
            , LayerNum(layerNum)
            , Planes(planes)
        {}

        nri::TextureBarrierDesc ToNRIDesc() const;
    };

    struct RHIBufferBarrier {
        nri::Buffer* Buffer = nullptr;
        RHIAccess BeforeAccess = RHIAccess::None;
        RHIAccess AfterAccess = RHIAccess::None;
        RHIPipelineStage BeforeStage = RHIPipelineStage::None;
        RHIPipelineStage AfterStage = RHIPipelineStage::None;

        RHIBufferBarrier() = default;

        RHIBufferBarrier(nri::Buffer* buffer,
                         RHIAccess beforeAccess, RHIAccess afterAccess,
                         RHIPipelineStage beforeStage, RHIPipelineStage afterStage)
            : Buffer(buffer)
            , BeforeAccess(beforeAccess)
            , AfterAccess(afterAccess)
            , BeforeStage(beforeStage)
            , AfterStage(afterStage)
        {}

        nri::BufferBarrierDesc ToNRIDesc() const;
    };

    struct RHIGlobalBarrier {
        RHIAccess BeforeAccess = RHIAccess::None;
        RHIAccess AfterAccess = RHIAccess::None;
        RHIPipelineStage BeforeStage = RHIPipelineStage::None;
        RHIPipelineStage AfterStage = RHIPipelineStage::None;

        RHIGlobalBarrier() = default;

        RHIGlobalBarrier(RHIAccess beforeAccess, RHIAccess afterAccess,
                         RHIPipelineStage beforeStage, RHIPipelineStage afterStage)
            : BeforeAccess(beforeAccess)
            , AfterAccess(afterAccess)
            , BeforeStage(beforeStage)
            , AfterStage(afterStage)
        {}

        nri::GlobalBarrierDesc ToNRIDesc() const;
    };

    // =========================================================================
    // Barrier Group Builder
    // =========================================================================

    class RHIBarrierGroup {
    public:
        RHIBarrierGroup() = default;

        RHIBarrierGroup& AddTexture(const RHITextureBarrier& barrier) {
            m_Textures.push_back(barrier);
            return *this;
        }

        RHIBarrierGroup& AddTexture(nri::Texture* texture, RHIResourceLayout before, RHIResourceLayout after) {
            m_Textures.emplace_back(texture, before, after);
            return *this;
        }

        RHIBarrierGroup& AddTexture(nri::Texture* texture, RHIResourceLayout before, RHIResourceLayout after,
                                    const RHISubresourceRange& range) {
            m_Textures.emplace_back(texture, before, after, range);
            return *this;
        }

        RHIBarrierGroup& AddBuffer(const RHIBufferBarrier& barrier) {
            m_Buffers.push_back(barrier);
            return *this;
        }

        RHIBarrierGroup& AddBuffer(nri::Buffer* buffer,
                                   RHIAccess beforeAccess, RHIAccess afterAccess,
                                   RHIPipelineStage beforeStage, RHIPipelineStage afterStage) {
            m_Buffers.emplace_back(buffer, beforeAccess, afterAccess, beforeStage, afterStage);
            return *this;
        }

        RHIBarrierGroup& AddGlobal(const RHIGlobalBarrier& barrier) {
            m_Globals.push_back(barrier);
            return *this;
        }

        RHIBarrierGroup& AddGlobal(RHIAccess beforeAccess, RHIAccess afterAccess,
                                   RHIPipelineStage beforeStage, RHIPipelineStage afterStage) {
            m_Globals.emplace_back(beforeAccess, afterAccess, beforeStage, afterStage);
            return *this;
        }

        void Clear() {
            m_Textures.clear();
            m_Buffers.clear();
            m_Globals.clear();
        }

        bool IsEmpty() const {
            return m_Textures.empty() && m_Buffers.empty() && m_Globals.empty();
        }

        size_t GetTextureCount() const { return m_Textures.size(); }
        size_t GetBufferCount() const { return m_Buffers.size(); }
        size_t GetGlobalCount() const { return m_Globals.size(); }

        const std::vector<RHITextureBarrier>& GetTextures() const { return m_Textures; }
        const std::vector<RHIBufferBarrier>& GetBuffers() const { return m_Buffers; }
        const std::vector<RHIGlobalBarrier>& GetGlobals() const { return m_Globals; }

    private:
        std::vector<RHITextureBarrier> m_Textures;
        std::vector<RHIBufferBarrier> m_Buffers;
        std::vector<RHIGlobalBarrier> m_Globals;
    };

    // =========================================================================
    // Explicit Resource State Machine & Redundant Barrier Elision Tracker
    // =========================================================================

    struct RHIBufferState {
        RHIAccess Access = RHIAccess::None;
        RHIPipelineStage Stage = RHIPipelineStage::None;
    };

    class RHIResourceStateTracker {
    public:
        RHIResourceStateTracker() = default;

        // Register initial known state of a texture
        KITE_API void TrackTexture(nri::Texture* texture, RHIResourceLayout initialLayout = RHIResourceLayout::Undefined);
        KITE_API void TrackTextureSubresources(nri::Texture* texture, uint16_t mipCount, uint16_t layerCount,
                                               RHIResourceLayout initialLayout = RHIResourceLayout::Undefined);

        // Query current tracked layout of a texture
        KITE_API RHIResourceLayout GetTextureState(nri::Texture* texture) const;
        KITE_API RHIResourceLayout GetTextureSubresourceState(nri::Texture* texture, uint16_t mip, uint16_t layer = 0) const;

        // Transition a texture to target layout:
        // Automatically elides redundant transitions if the texture is already in targetLayout.
        // Returns true if a barrier was generated and added to outBarriers, false if elided.
        KITE_API bool TransitionTexture(nri::Texture* texture, RHIResourceLayout targetLayout, RHIBarrierGroup& outBarriers);
        KITE_API bool TransitionTextureSubresource(nri::Texture* texture, const RHISubresourceRange& range,
                                                   RHIResourceLayout targetLayout, RHIBarrierGroup& outBarriers);

        // Register initial known state of a buffer
        KITE_API void TrackBuffer(nri::Buffer* buffer, RHIAccess initialAccess = RHIAccess::None, RHIPipelineStage initialStage = RHIPipelineStage::None);

        // Query current tracked access and stage of a buffer
        KITE_API RHIAccess GetBufferAccess(nri::Buffer* buffer) const;
        KITE_API RHIPipelineStage GetBufferStage(nri::Buffer* buffer) const;

        // Transition a buffer to target access & stage:
        // Automatically elides redundant transitions if the buffer is already in targetAccess & targetStage.
        // Returns true if a barrier was generated and added to outBarriers, false if elided.
        KITE_API bool TransitionBuffer(nri::Buffer* buffer, RHIAccess targetAccess, RHIPipelineStage targetStage, RHIBarrierGroup& outBarriers);

        // Reset all tracked states
        KITE_API void Reset();

    private:
        struct TextureSubresourceState {
            uint16_t MipCount = 1;
            uint16_t LayerCount = 1;
            std::vector<RHIResourceLayout> Layouts;
        };
        std::unordered_map<nri::Texture*, RHIResourceLayout> m_TextureStates;
        std::unordered_map<nri::Texture*, TextureSubresourceState> m_SubresourceStates;
        std::unordered_map<nri::Buffer*, RHIBufferState> m_BufferStates;
    };

}
