#pragma once
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <NRI.h>

#include <vector>
#include <span>
#include <initializer_list>
#include <memory>
#include <string>
#include <cstdint>

namespace Kite::RHI {

    struct RHIDescriptorPoolDesc {
        uint32_t MaxDescriptorSets = 256;
        uint32_t MaxTextures = 2048;         // Tier 2 indexing capacity
        uint32_t MaxSamplers = 64;
        uint32_t MaxConstantBuffers = 256;
        uint32_t MaxStorageTextures = 256;
        uint32_t MaxBuffers = 256;
        uint32_t MaxStorageBuffers = 256;
        uint32_t MaxStructuredBuffers = 256;
        uint32_t MaxStorageStructuredBuffers = 256;
        uint32_t MaxAccelerationStructures = 0;
        nri::DescriptorPoolBits Flags = nri::DescriptorPoolBits::NONE;
        std::string DebugName = "RHIDescriptorPool";

        static RHIDescriptorPoolDesc Tier2Bindless(uint32_t maxTextures = 2048, uint32_t maxSets = 256) {
            RHIDescriptorPoolDesc desc;
            desc.MaxDescriptorSets = maxSets;
            desc.MaxTextures = maxTextures;
            desc.MaxSamplers = 64;
            desc.MaxConstantBuffers = 256;
            desc.DebugName = "DescriptorPool_Tier2Bindless";
            return desc;
        }
    };

    class RHIDescriptorPool {
    public:
        RHIDescriptorPool() = default;
        KITE_API ~RHIDescriptorPool();

        RHIDescriptorPool(const RHIDescriptorPool&) = delete;
        RHIDescriptorPool& operator=(const RHIDescriptorPool&) = delete;

        KITE_API RHIDescriptorPool(RHIDescriptorPool&& other) noexcept;
        KITE_API RHIDescriptorPool& operator=(RHIDescriptorPool&& other) noexcept;

        KITE_API bool Init(const RHIDescriptorPoolDesc& desc = RHIDescriptorPoolDesc());
        KITE_API void Shutdown();

        bool IsValid() const { return m_Pool && m_Lease.IsLive(); }
        KITE_API bool IsInUse() const;
        nri::DescriptorPool* GetNative() const { return IsValid() ? m_Pool : nullptr; }
        RHIResourceLease AcquireLease() const { return m_Lease; }
        const RHIDescriptorPoolDesc& GetDesc() const { return m_Desc; }
        uint32_t GetAllocatedSetCount() const { return m_AllocatedSets; }

        struct RHISingleDescriptorRangeUpdate {
            uint32_t RangeIndex = 0u;
            nri::Descriptor* Descriptor = nullptr;
        };

        KITE_API bool UpdateSingleDescriptorRanges(nri::DescriptorSet* set,
                                                   std::span<const RHISingleDescriptorRangeUpdate> updates);

        // Allocate a single descriptor set for a given layout & set index
        KITE_API nri::DescriptorSet* AllocateDescriptorSet(const RHIPipelineLayout& layout, uint32_t setIndex, uint32_t variableNum = 0);

        // Allocate multiple descriptor sets
        KITE_API std::vector<nri::DescriptorSet*> AllocateDescriptorSets(const RHIPipelineLayout& layout, uint32_t setIndex, uint32_t count, uint32_t variableNum = 0);

        // Update texture range within a descriptor set
        KITE_API bool UpdateTextureRange(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot, std::span<nri::Descriptor* const> descriptors);
        bool UpdateTextureRange(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot, std::initializer_list<nri::Descriptor*> descriptors) {
            return UpdateTextureRange(set, rangeIndex, baseSlot, std::span<nri::Descriptor* const>(descriptors.begin(), descriptors.size()));
        }
        KITE_API bool UpdateTexture(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t slot, nri::Descriptor* srv);
        KITE_API bool UpdateStorageTexture(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t slot, nri::Descriptor* uav);

        // Update sampler range within a descriptor set
        KITE_API bool UpdateSamplerRange(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot, std::span<nri::Descriptor* const> samplers);
        bool UpdateSamplerRange(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot, std::initializer_list<nri::Descriptor*> samplers) {
            return UpdateSamplerRange(set, rangeIndex, baseSlot, std::span<nri::Descriptor* const>(samplers.begin(), samplers.size()));
        }
        KITE_API bool UpdateSampler(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t slot, nri::Descriptor* sampler);

        // Update structured/storage buffer descriptor range within a descriptor set
        KITE_API bool UpdateBufferRange(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot, std::span<nri::Descriptor* const> descriptors);
        bool UpdateBufferRange(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot, std::initializer_list<nri::Descriptor*> descriptors) {
            return UpdateBufferRange(set, rangeIndex, baseSlot, std::span<nri::Descriptor* const>(descriptors.begin(), descriptors.size()));
        }
        KITE_API bool UpdateStructuredBuffer(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t slot, nri::Descriptor* srv);

        // Update ray-tracing acceleration structure descriptor range
        KITE_API bool UpdateAccelerationStructureRange(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot, std::span<nri::Descriptor* const> descriptors);
        KITE_API bool UpdateAccelerationStructure(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t slot, nri::Descriptor* srv);

        // Publish a fresh arena; outstanding leases retain the old descriptor sets.
        KITE_API void Reset();

        // Command Buffer binding helpers
        KITE_API void Bind(nri::CommandBuffer* cmdBuffer);
        KITE_API static void BindDescriptorSet(nri::CommandBuffer* cmdBuffer, uint32_t setIndex, nri::DescriptorSet* set, nri::BindPoint bindPoint = nri::BindPoint::GRAPHICS);

    private:
        bool UpdateDescriptorRangeSpan(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot,
                                       nri::Descriptor* const* descriptors, uint32_t count);

        RHIDescriptorPoolDesc m_Desc;
        RHIResourceLease m_Lease;
        std::vector<RHIResourceLease> m_Sets;
        nri::DescriptorPool* m_Pool = nullptr;
        uint32_t m_AllocatedSets = 0;
    };

}
