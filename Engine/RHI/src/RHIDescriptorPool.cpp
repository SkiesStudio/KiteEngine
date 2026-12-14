#include <array>
#include <Kite/Profiler.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Log.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <algorithm>

namespace Kite::RHI {
    namespace {
        std::vector<std::pair<nri::DescriptorType,uint32_t>> SetRanges(const RHIPipelineLayout& layout,uint32_t index,uint32_t variableNum) {
            std::vector<std::pair<nri::DescriptorType,uint32_t>> ranges;
            const auto& set=layout.GetDescriptorSets()[index];
            for(uint32_t i=0;i<set.rangeNum;++i) {
                const auto& range=set.ranges[i];
                ranges.emplace_back(range.descriptorType,(range.flags & nri::DescriptorRangeBits::VARIABLE_SIZED_ARRAY)?variableNum:range.descriptorNum);
            }
            return ranges;
        }
    }


    RHIDescriptorPool::~RHIDescriptorPool() {
        Shutdown();
    }

    RHIDescriptorPool::RHIDescriptorPool(RHIDescriptorPool&& other) noexcept
        : m_Desc(other.m_Desc)
        , m_Lease(std::move(other.m_Lease))
        , m_Sets(std::move(other.m_Sets))
        , m_Pool(other.m_Pool)
        , m_AllocatedSets(other.m_AllocatedSets)
    {
        other.m_Pool = nullptr;
        other.m_AllocatedSets = 0;
    }

    RHIDescriptorPool& RHIDescriptorPool::operator=(RHIDescriptorPool&& other) noexcept {
        if (this != &other) {
            Shutdown();
            m_Lease = std::move(other.m_Lease);
            m_Sets = std::move(other.m_Sets);
            m_Desc = other.m_Desc;
            m_Pool = other.m_Pool;
            m_AllocatedSets = other.m_AllocatedSets;
            other.m_Pool = nullptr;
            other.m_AllocatedSets = 0;
        }
        return *this;
    }

    bool RHIDescriptorPool::Init(const RHIDescriptorPoolDesc& desc) {
        ScopedRHIOperation operation(desc.DebugName);
        if (!desc.MaxDescriptorSets) return false;
        RHIDescriptorPool candidate;

        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanCreateResources()) {
            KITE_CORE_ERROR("RHIDescriptorPool::Init failed: RHIDevice is not initialized!");
            return false;
        }

        auto* nativeDevice = rhiDevice.GetNRIDevice();
        const auto& nriCore = rhiDevice.GetNRICore();
        if (!nativeDevice) return false;

        candidate.m_Desc = desc;

        nri::DescriptorPoolDesc poolDesc = {};
        poolDesc.descriptorSetMaxNum = candidate.m_Desc.MaxDescriptorSets;
        poolDesc.textureMaxNum = candidate.m_Desc.MaxTextures;
        poolDesc.samplerMaxNum = candidate.m_Desc.MaxSamplers;
        poolDesc.constantBufferMaxNum = candidate.m_Desc.MaxConstantBuffers;
        poolDesc.storageTextureMaxNum = candidate.m_Desc.MaxStorageTextures;
        poolDesc.bufferMaxNum = candidate.m_Desc.MaxBuffers;
        poolDesc.storageBufferMaxNum = candidate.m_Desc.MaxStorageBuffers;
        poolDesc.structuredBufferMaxNum = candidate.m_Desc.MaxStructuredBuffers;
        poolDesc.storageStructuredBufferMaxNum = std::max(candidate.m_Desc.MaxStorageStructuredBuffers, candidate.m_Desc.MaxStructuredBuffers);
        if (rhiDevice.GetCapabilities().IsRayTracingSupported) {
            poolDesc.accelerationStructureMaxNum = candidate.m_Desc.MaxAccelerationStructures;
        }
        poolDesc.flags = candidate.m_Desc.Flags;

        nri::Result res = ScopedRHIFault::Invoke("CreateDescriptorPool", [&] { return nriCore.CreateDescriptorPool(*nativeDevice, poolDesc, candidate.m_Pool); });
        if (res != nri::Result::SUCCESS || !candidate.m_Pool) {
            KITE_CORE_ERROR("RHIDescriptorPool::Init: CreateDescriptorPool failed for '{0}' with code {1}!",
                candidate.m_Desc.DebugName, static_cast<uint32_t>(res));
            return false;
        }

        candidate.m_AllocatedSets = 0;
        const auto functions = nriCore; auto pool = candidate.m_Pool;
        candidate.m_Lease = rhiDevice.GetResources().Publish(RHIResourceKind::Pool, desc.DebugName, {pool},
            [functions, pool] { functions.DestroyDescriptorPool(pool); });
        if (!candidate.m_Lease.IsLive()) return false;
        *this = std::move(candidate);
        return true;
    }

    void RHIDescriptorPool::Shutdown() {
        m_Sets.clear();
        if (m_Lease) { m_Lease.Reset(); m_Pool = nullptr; }
        else if (m_Pool) {
            auto& rhiDevice = RHIDevice::Get();
            if (rhiDevice.IsNativeReady()) {
                auto core = rhiDevice.GetNRICore(); auto pool = m_Pool;
                rhiDevice.ReleaseNative([core, pool] { core.DestroyDescriptorPool(pool); });
            }
            m_Pool = nullptr;
        }
        m_AllocatedSets = 0;
    }

    nri::DescriptorSet* RHIDescriptorPool::AllocateDescriptorSet(const RHIPipelineLayout& layout, uint32_t setIndex, uint32_t variableNum) {
        if (!IsValid() || !layout.IsValid() || m_AllocatedSets >= m_Desc.MaxDescriptorSets || setIndex >= layout.GetDescriptorSets().size()) return nullptr;

        auto& rhiDevice = RHIDevice::Get();
        const auto& nriCore = rhiDevice.GetNRICore();

        nri::DescriptorSet* set = nullptr;
        nri::Result res = nriCore.AllocateDescriptorSets(*m_Pool, *layout.GetNative(), setIndex, &set, 1, variableNum);
        if (res != nri::Result::SUCCESS || !set) {
            KITE_CORE_ERROR("RHIDescriptorPool: AllocateDescriptorSets failed for setIndex {0} with code {1}!",
                setIndex, static_cast<uint32_t>(res));
            return nullptr;
        }

        m_AllocatedSets++;
        auto lease = rhiDevice.GetResources().Publish(RHIResourceKind::DescriptorSet, "DescriptorSet", {set}, {}, {m_Lease, layout.AcquireLease()});
        if (!lease.IsLive() || !rhiDevice.GetResources().MarkDescriptorSet(lease,SetRanges(layout,setIndex,variableNum))) return nullptr;
        m_Sets.push_back(std::move(lease));
        return set;
    }

    std::vector<nri::DescriptorSet*> RHIDescriptorPool::AllocateDescriptorSets(const RHIPipelineLayout& layout, uint32_t setIndex, uint32_t count, uint32_t variableNum) {
        std::vector<nri::DescriptorSet*> sets;
        if (!IsValid() || !layout.IsValid() || !count || count > m_Desc.MaxDescriptorSets - m_AllocatedSets || setIndex >= layout.GetDescriptorSets().size()) return sets;

        sets.resize(count, nullptr);
        auto& rhiDevice = RHIDevice::Get();
        const auto& nriCore = rhiDevice.GetNRICore();

        nri::Result res = nriCore.AllocateDescriptorSets(*m_Pool, *layout.GetNative(), setIndex, sets.data(), count, variableNum);
        if (res != nri::Result::SUCCESS) {
            KITE_CORE_ERROR("RHIDescriptorPool: AllocateDescriptorSets batch failed with code {0}!", static_cast<uint32_t>(res));
            sets.clear();
            return sets;
        }

        m_AllocatedSets += count;
        for (auto* set : sets) {
            auto lease = rhiDevice.GetResources().Publish(RHIResourceKind::DescriptorSet, "DescriptorSet", {set}, {}, {m_Lease, layout.AcquireLease()});
            if (!lease.IsLive() || !rhiDevice.GetResources().MarkDescriptorSet(lease,SetRanges(layout,setIndex,variableNum))) return {};
            m_Sets.push_back(std::move(lease));
        }
        return sets;
    }

    bool RHIDescriptorPool::UpdateDescriptorRangeSpan(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot, nri::Descriptor* const* descriptors, uint32_t count) {
        KITE_PROFILE_SCOPE_CAT("RHI::DescriptorUpdate", "Render");
        if (!IsValid() || !set || !descriptors || count == 0u) return false;

        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanCreateResources()) return false;
        const auto& nriCore = rhiDevice.GetNRICore();
        auto setLease = rhiDevice.GetResources().AcquireNative(set);
        if (!setLease.IsLive() || std::none_of(m_Sets.rbegin(), m_Sets.rend(), [&](const auto& owned) {
            return owned.GetHandle() == setLease.GetHandle();
        })) return false;
        // A descriptor set becomes immutable for the lifetime of a recording as
        // soon as the command buffer binds it. Reconfiguration must happen
        // after completion/Reset, never against an in-flight generation.
        if (rhiDevice.GetResources().IsInUse(setLease)) return false;
        if (rhiDevice.GetResources().IsDescriptorRangeUnchanged(setLease, rangeIndex, baseSlot, descriptors, count)) {
            return true;
        }
        nri::UpdateDescriptorRangeDesc updateDesc = {};
        updateDesc.descriptorSet = set;
        updateDesc.rangeIndex = rangeIndex;
        updateDesc.baseDescriptor = baseSlot;
        updateDesc.descriptors = descriptors;
        updateDesc.descriptorNum = count;

        struct NativeUpdateCtx {
            const nri::CoreInterface* Core = nullptr;
            const nri::UpdateDescriptorRangeDesc* Desc = nullptr;
        } updateCtx{ &nriCore, &updateDesc };
        auto nativeUpdateThunk = [](void* ctx) -> bool {
            const auto* c = static_cast<const NativeUpdateCtx*>(ctx);
            // NRI's update entry point is void. Reject an injected failure before
            // touching native state, then publish the validated dependency map.
            return ScopedRHIFault::Invoke("UpdateDescriptorRanges", [&] {
                c->Core->UpdateDescriptorRanges(c->Desc, 1);
                return nri::Result::SUCCESS;
            }) == nri::Result::SUCCESS;
        };

        auto& resourcesSvc = rhiDevice.GetResources();
        if (count <= 32u) {
            std::array<RHIResourceLease, 32> stackResources;
            std::array<const void*, 32> stackAliases;
            for (uint32_t i = 0; i < count; ++i) {
                auto* descriptor = descriptors[i];
                auto lease = resourcesSvc.AcquireNative(descriptor);
                if (!lease.IsLive()) return false;
                stackResources[i] = std::move(lease);
                stackAliases[i] = descriptor;
            }
            return resourcesSvc.ReplaceDescriptorRangeSpan(
                setLease, rangeIndex, baseSlot,
                std::span<const RHIResourceLease>(stackResources.data(), count),
                std::span<const void* const>(stackAliases.data(), count),
                nativeUpdateThunk, &updateCtx);
        }

        std::vector<RHIResourceLease> resources;
        resources.reserve(count);
        std::vector<const void*> aliases;
        aliases.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            auto* descriptor = descriptors[i];
            auto lease = resourcesSvc.AcquireNative(descriptor);
            if (!lease.IsLive()) return false;
            resources.push_back(std::move(lease));
            aliases.push_back(descriptor);
        }
        return resourcesSvc.ReplaceDescriptorRangeSpan(
            setLease, rangeIndex, baseSlot,
            resources, aliases,
            nativeUpdateThunk, &updateCtx);
    }

    bool RHIDescriptorPool::UpdateSingleDescriptorRanges(nri::DescriptorSet* set,
                                                         std::span<const RHISingleDescriptorRangeUpdate> updates) {
        KITE_PROFILE_SCOPE_CAT("RHI::DescriptorUpdate", "Render");
        if (!IsValid() || !set || updates.empty()) return false;

        auto& rhiDevice = RHIDevice::Get();
        if (!rhiDevice.CanCreateResources()) return false;
        const auto& nriCore = rhiDevice.GetNRICore();
        auto& resourcesSvc = rhiDevice.GetResources();
        auto setLease = resourcesSvc.AcquireNative(set);
        if (!setLease.IsLive() || std::none_of(m_Sets.rbegin(), m_Sets.rend(), [&](const auto& owned) {
            return owned.GetHandle() == setLease.GetHandle();
        })) return false;
        if (resourcesSvc.IsInUse(setLease)) return false;

        struct NativeBatchUpdateCtx {
            const nri::CoreInterface* Core = nullptr;
            const nri::UpdateDescriptorRangeDesc* Descs = nullptr;
            uint32_t Count = 0u;
        };
        auto nativeUpdateThunk = [](void* ctx) -> bool {
            const auto* c = static_cast<const NativeBatchUpdateCtx*>(ctx);
            return ScopedRHIFault::Invoke("UpdateDescriptorRanges", [&] {
                c->Core->UpdateDescriptorRanges(c->Descs, c->Count);
                return nri::Result::SUCCESS;
            }) == nri::Result::SUCCESS;
        };

        const size_t count = updates.size();
        if (count <= 32u) {
            std::array<nri::UpdateDescriptorRangeDesc, 32> descs{};
            std::array<uint32_t, 32> ranges{};
            std::array<RHIResourceLease, 32> resources{};
            std::array<const void*, 32> aliases{};
            for (size_t i = 0; i < count; ++i) {
                nri::Descriptor* desc = updates[i].Descriptor;
                if (!desc) return false;
                auto lease = resourcesSvc.AcquireNative(desc);
                if (!lease.IsLive()) return false;
                ranges[i] = updates[i].RangeIndex;
                resources[i] = std::move(lease);
                aliases[i] = desc;
                descs[i] = { set, updates[i].RangeIndex, 0u, &updates[i].Descriptor, 1u };
            }
            NativeBatchUpdateCtx ctx{ &nriCore, descs.data(), static_cast<uint32_t>(count) };
            return resourcesSvc.ReplaceSingleDescriptorRangesBatch(
                setLease,
                std::span<const uint32_t>(ranges.data(), count),
                std::span<const RHIResourceLease>(resources.data(), count),
                std::span<const void* const>(aliases.data(), count),
                nativeUpdateThunk, &ctx);
        }

        std::vector<nri::UpdateDescriptorRangeDesc> descs;
        std::vector<uint32_t> ranges;
        std::vector<RHIResourceLease> resources;
        std::vector<const void*> aliases;
        descs.resize(count);
        ranges.resize(count);
        resources.reserve(count);
        aliases.resize(count);
        for (size_t i = 0; i < count; ++i) {
            nri::Descriptor* desc = updates[i].Descriptor;
            if (!desc) return false;
            auto lease = resourcesSvc.AcquireNative(desc);
            if (!lease.IsLive()) return false;
            ranges[i] = updates[i].RangeIndex;
            resources.push_back(std::move(lease));
            aliases[i] = desc;
            descs[i] = { set, updates[i].RangeIndex, 0u, &updates[i].Descriptor, 1u };
        }
        NativeBatchUpdateCtx ctx{ &nriCore, descs.data(), static_cast<uint32_t>(count) };
        return resourcesSvc.ReplaceSingleDescriptorRangesBatch(
            setLease, ranges, resources, aliases, nativeUpdateThunk, &ctx);
    }

    bool RHIDescriptorPool::UpdateTextureRange(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot, std::span<nri::Descriptor* const> descriptors) {
        return UpdateDescriptorRangeSpan(set, rangeIndex, baseSlot, descriptors.data(), static_cast<uint32_t>(descriptors.size()));
    }

    bool RHIDescriptorPool::UpdateTexture(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t slot, nri::Descriptor* srv) {
        if (!set || !srv) return false;
        return UpdateDescriptorRangeSpan(set, rangeIndex, slot, &srv, 1u);
    }

    bool RHIDescriptorPool::UpdateStorageTexture(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t slot, nri::Descriptor* uav) {
        if (!set || !uav) return false;
        return UpdateDescriptorRangeSpan(set, rangeIndex, slot, &uav, 1u);
    }

    bool RHIDescriptorPool::UpdateSamplerRange(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot, std::span<nri::Descriptor* const> samplers) {
        return UpdateDescriptorRangeSpan(set, rangeIndex, baseSlot, samplers.data(), static_cast<uint32_t>(samplers.size()));
    }

    bool RHIDescriptorPool::UpdateSampler(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t slot, nri::Descriptor* sampler) {
        if (!set || !sampler) return false;
        return UpdateDescriptorRangeSpan(set, rangeIndex, slot, &sampler, 1u);
    }

    bool RHIDescriptorPool::UpdateBufferRange(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot, std::span<nri::Descriptor* const> descriptors) {
        return UpdateDescriptorRangeSpan(set, rangeIndex, baseSlot, descriptors.data(), static_cast<uint32_t>(descriptors.size()));
    }

    bool RHIDescriptorPool::UpdateStructuredBuffer(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t slot, nri::Descriptor* srv) {
        if (!set || !srv) return false;
        return UpdateDescriptorRangeSpan(set, rangeIndex, slot, &srv, 1u);
    }

    bool RHIDescriptorPool::UpdateAccelerationStructureRange(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t baseSlot, std::span<nri::Descriptor* const> descriptors) {
        return UpdateDescriptorRangeSpan(set, rangeIndex, baseSlot, descriptors.data(), static_cast<uint32_t>(descriptors.size()));
    }

    bool RHIDescriptorPool::UpdateAccelerationStructure(nri::DescriptorSet* set, uint32_t rangeIndex, uint32_t slot, nri::Descriptor* srv) {
        if (!set || !srv) return false;
        return UpdateDescriptorRangeSpan(set, rangeIndex, slot, &srv, 1u);
    }

    bool RHIDescriptorPool::IsInUse() const {
        if (!IsValid()) return false;
        const auto& resources = RHIDevice::Get().GetResources();
        if (resources.IsInUse(m_Lease)) return true;
        return std::any_of(m_Sets.begin(), m_Sets.end(), [&](const RHIResourceLease& setLease) {
            return resources.IsInUse(setLease);
        });
    }

    void RHIDescriptorPool::Reset() {
        auto& rhiDevice = RHIDevice::Get();
        rhiDevice.PollCompletedSubmissions();
        if (IsValid() && !IsInUse() && rhiDevice.GetNRICore().ResetDescriptorPool) {
            // Arena is completely idle across all recorded/submitted frames; reset
            // the native pool in-place instead of reallocating a descriptor heap.
            m_Sets.clear();
            m_AllocatedSets = 0;
            rhiDevice.GetNRICore().ResetDescriptorPool(*m_Pool);
            return;
        }
        // Replacing the arena preserves old descriptor-set generations and their
        // layout/dependency ownership for clients retaining leases.
        if (IsValid()) Init(m_Desc);
    }

    void RHIDescriptorPool::Bind(nri::CommandBuffer* cmdBuffer) {
        if (IsValid() && cmdBuffer) {
            auto& rhiDevice = RHIDevice::Get();
            bool alreadyBound = false;
            if (rhiDevice.CanSubmit() && rhiDevice.GetResources().RecordDescriptorPoolBind(cmdBuffer, m_Pool, alreadyBound)) {
                if (!alreadyBound) {
                    rhiDevice.GetNRICore().CmdSetDescriptorPool(*cmdBuffer, *m_Pool);
                }
            }
        }
    }

    void RHIDescriptorPool::BindDescriptorSet(nri::CommandBuffer* cmdBuffer, uint32_t setIndex, nri::DescriptorSet* set, nri::BindPoint bindPoint) {
        if (cmdBuffer && set) {
            auto& rhiDevice = RHIDevice::Get();
            if (rhiDevice.CanSubmit() && rhiDevice.GetResources().RecordDescriptorSetUse(cmdBuffer, set)) {
                nri::SetDescriptorSetDesc setDesc = {};
                setDesc.setIndex = setIndex;
                setDesc.descriptorSet = set;
                setDesc.bindPoint = bindPoint;
                rhiDevice.GetNRICore().CmdSetDescriptorSet(*cmdBuffer, setDesc);
            }
        }
    }

}
