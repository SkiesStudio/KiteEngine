#include <Kite/RHI/RHITransientResources.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <algorithm>
#include <mutex>
#include <unordered_map>

namespace Kite::RHI {
    namespace {
        struct TransientReqCacheEntry {
            RHITransientDesc Desc;
            RHITransientRequirements Req;
        };

        struct TransientReqCacheState {
            std::mutex Mutex;
            uint64_t Epoch = 0;
            size_t Count = 0;
            std::unordered_map<uint64_t, std::vector<TransientReqCacheEntry>> Buckets;
        };

        TransientReqCacheState& GetTransientReqCache() {
            static TransientReqCacheState cache;
            return cache;
        }

        uint64_t MixHash(uint64_t seed, uint64_t val) {
            seed ^= val + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2);
            return seed;
        }

        uint64_t HashTransientDescription(const RHITransientDesc& desc) {
            uint64_t h = static_cast<uint64_t>(desc.index()) + 0x517cc1b727220a95ull;
            if (const auto* tex = std::get_if<RHITextureDesc>(&desc)) {
                h = MixHash(h, tex->Width);
                h = MixHash(h, tex->Height);
                h = MixHash(h, tex->Depth);
                h = MixHash(h, tex->Is3D() ? 1ull : 0ull);
                h = MixHash(h, tex->MipLevels);
                h = MixHash(h, tex->ArrayLayers);
                h = MixHash(h, tex->SampleCount);
                h = MixHash(h, tex->IsCubeMap ? 1ull : 0ull);
                h = MixHash(h, static_cast<uint64_t>(tex->Format));
                h = MixHash(h, static_cast<uint64_t>(tex->Usage));
            } else {
                const auto& buf = std::get<RHIBufferDesc>(desc);
                h = MixHash(h, buf.Size);
                h = MixHash(h, buf.StructureStride);
                h = MixHash(h, static_cast<uint64_t>(buf.Usage));
                h = MixHash(h, static_cast<uint64_t>(buf.MemoryLocation));
                h = MixHash(h, buf.ByteAddress ? 1ull : 0ull);
            }
            return h;
        }

        uint64_t AlignUpBytes(uint64_t value, uint64_t alignment) {
            const uint64_t effective = std::max<uint64_t>(1ull, alignment);
            const uint64_t rem = value % effective;
            if (rem == 0) return value;
            const uint64_t add = effective - rem;
            return value > UINT64_MAX - add ? UINT64_MAX : value + add;
        }

        bool ByteRangesOverlap(uint64_t offsetA, uint64_t sizeA, uint64_t offsetB, uint64_t sizeB) {
            if (sizeA == 0 || sizeB == 0) return false;
            const uint64_t endA = offsetA > UINT64_MAX - sizeA ? UINT64_MAX : offsetA + sizeA;
            const uint64_t endB = offsetB > UINT64_MAX - sizeB ? UINT64_MAX : offsetB + sizeB;
            return offsetA < endB && offsetB < endA;
        }

        RHITransientHeapCategory ClassifyHeapCategory(const RHIDevice& device, const RHITransientDesc& description) {
            if (device.GetCapabilities().MemoryHeapTier >= 1) return RHITransientHeapCategory::Default;
            if (const auto* texture = std::get_if<RHITextureDesc>(&description)) {
                const uint32_t attachmentMask = static_cast<uint32_t>(RHITextureUsage::ColorAttachment) |
                                                static_cast<uint32_t>(RHITextureUsage::DepthStencil);
                return (static_cast<uint32_t>(texture->Usage) & attachmentMask) != 0u
                    ? RHITransientHeapCategory::RenderTargetOrDepth
                    : RHITransientHeapCategory::Texture;
            }
            return RHITransientHeapCategory::Buffer;
        }

        RHITransientRequirements BuildTransientRequirements(const RHIDevice& device,
                                                            const RHITransientDesc& description,
                                                            const nri::MemoryDesc& memDesc) {
            RHITransientRequirements req{};
            req.SizeBytes = memDesc.size;
            req.Alignment = std::max<uint64_t>(1ull, memDesc.alignment);
            req.MemoryType = memDesc.type;
            req.MustBeDedicated = memDesc.mustBeDedicated;
            req.Granularity = std::max<uint64_t>(1ull, device.GetCapabilities().BufferTextureGranularity);
            req.HeapCategory = ClassifyHeapCategory(device, description);
            if (const auto* texture = std::get_if<RHITextureDesc>(&description)) {
                req.AllowMultisample = texture->SampleCount > 1;
            }
            return req;
        }
    }
    RHITransientView MakeTransientView(const RHITexture& texture) {
        return {texture.GetDesc(), texture.AcquireLease(), texture.GetNative(), nullptr,
            texture.GetSRV(), texture.GetRTV(), texture.GetDSV(), nullptr, texture.GetUAV()};
    }
    RHITransientView MakeTransientView(const RHIBuffer& buffer) {
        return {buffer.GetDesc(), buffer.AcquireLease(), nullptr, buffer.GetNative(),
            buffer.GetSRV(), nullptr, nullptr, buffer.GetCBV(), buffer.GetUAV()};
    }
    bool SameTransientDescription(const RHITransientDesc& a, const RHITransientDesc& b) {
        if (a.index() != b.index()) return false;
        if (const auto* x = std::get_if<RHITextureDesc>(&a)) {
            const auto& y = std::get<RHITextureDesc>(b);
            return x->Width == y.Width && x->Height == y.Height && x->Depth == y.Depth &&
                x->Is3D() == y.Is3D() &&
                x->MipLevels == y.MipLevels && x->ArrayLayers == y.ArrayLayers && x->SampleCount == y.SampleCount &&
                x->IsCubeMap == y.IsCubeMap && x->Format == y.Format && x->Usage == y.Usage;
        }
        const auto& x = std::get<RHIBufferDesc>(a); const auto& y = std::get<RHIBufferDesc>(b);
        return x.Size == y.Size && x.StructureStride == y.StructureStride && x.Usage == y.Usage &&
            x.MemoryLocation == y.MemoryLocation && x.ByteAddress == y.ByteAddress;
    }
    bool ValidateTransientView(const RHITransientView& view) {
        auto& device = RHIDevice::Get();
        if (!device.IsOwnerThread() || !view.IsLive() || view.Lease.GetHandle().Epoch != device.GetEpoch() ||
            bool(view.Texture) == bool(view.Buffer) || std::holds_alternative<RHITextureDesc>(view.Description) != bool(view.Texture)) return false;
        const auto handle = view.Lease.GetHandle();
        const void* native = view.Texture ? static_cast<const void*>(view.Texture) : view.Buffer;
        if (device.GetResources().AcquireNative(native).GetHandle() != handle) return false;
        for (auto* descriptor : {view.SRV, view.RTV, view.DSV, view.CBV, view.UAV})
            if (descriptor && device.GetResources().AcquireNative(descriptor).GetHandle() != handle) return false;
        if (view.Texture) {
            const auto& requested = std::get<RHITextureDesc>(view.Description);
            const auto& actual = device.GetNRICore().GetTextureDesc(*view.Texture);
            const auto expectedType = requested.Is3D() ? nri::TextureType::TEXTURE_3D : nri::TextureType::TEXTURE_2D;
            return actual.type == expectedType &&
                actual.width == requested.Width && actual.height == requested.Height && actual.depth == requested.Depth &&
                actual.mipNum == requested.MipLevels && actual.layerNum == requested.ArrayLayers && actual.sampleNum == requested.SampleCount &&
                actual.format == ToNRIFormat(requested.Format) && actual.usage == ToNRITextureUsage(requested.Usage);
        }
        const auto& requested = std::get<RHIBufferDesc>(view.Description);
        const auto& actual = device.GetNRICore().GetBufferDesc(*view.Buffer);
        return actual.size == requested.Size && actual.structureStride == requested.StructureStride &&
            actual.usage == ToNRIBufferUsage(requested.Usage) && actual.byteAddress == requested.ByteAddress;
    }
    struct RHITransientResources::Storage {
        struct Entry {
            RHITexture Texture;
            RHIBuffer Buffer;
            RHITransientView View;
            RHITransientRequirements Requirements;
            RHITransientPlacement Placement;
        };
        uint64_t Epoch = 0, AllocatedBytes = 0;
        std::vector<RHIResourceLease> MemoryBlocks;
        std::vector<Entry> Entries;
    };
    RHITransientResources::RHITransientResources() = default;
    RHITransientResources::~RHITransientResources() = default;
    RHITransientResources::RHITransientResources(RHITransientResources&&) noexcept = default;
    RHITransientResources& RHITransientResources::operator=(RHITransientResources&&) noexcept = default;

    bool RHITransientResources::InitCommitted(const std::vector<RHITransientDesc>& descriptions) {
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources() || descriptions.size() >= UINT32_MAX) return false;
        auto candidate = std::make_unique<Storage>(); candidate->Epoch = device.GetEpoch();
        candidate->Entries.resize(descriptions.size());
        for (size_t i = 0; i < descriptions.size(); ++i) {
            auto& entry = candidate->Entries[i];
            nri::MemoryDesc requirements{};
            if (const auto* texture = std::get_if<RHITextureDesc>(&descriptions[i])) {
                if (!entry.Texture.Init(*texture)) return false;
                entry.View = MakeTransientView(entry.Texture);
                device.GetNRICore().GetTextureMemoryDesc(*entry.View.Texture, nri::MemoryLocation::DEVICE, requirements);
            } else {
                const auto& buffer = std::get<RHIBufferDesc>(descriptions[i]);
                if (buffer.MemoryLocation != RHIMemoryLocation::Device || !entry.Buffer.Init(buffer)) return false;
                entry.View = MakeTransientView(entry.Buffer);
                device.GetNRICore().GetBufferMemoryDesc(*entry.View.Buffer, nri::MemoryLocation::DEVICE, requirements);
            }
            if (!requirements.size || !requirements.alignment ||
                candidate->AllocatedBytes > UINT64_MAX - requirements.size) return false;
            entry.Requirements = BuildTransientRequirements(device, descriptions[i], requirements);
            candidate->AllocatedBytes += requirements.size;
        }
        m_Storage = std::move(candidate);
        return true;
    }
    bool RHITransientResources::QueryRequirements(const RHITransientDesc& description, RHITransientRequirements& requirements) {
        auto& device = RHIDevice::Get();
        const uint64_t epoch = device.GetEpoch();
        const bool useCache = (epoch != 0ull) && !static_cast<bool>(ScopedRHIFault::CurrentHook());
        const uint64_t key = useCache ? HashTransientDescription(description) : 0ull;
        if (useCache) {
            auto& cache = GetTransientReqCache();
            std::lock_guard lock(cache.Mutex);
            if (cache.Epoch != epoch) {
                cache.Buckets.clear();
                cache.Count = 0;
                cache.Epoch = epoch;
            }
            if (const auto it = cache.Buckets.find(key); it != cache.Buckets.end()) {
                for (const auto& entry : it->second) {
                    if (SameTransientDescription(entry.Desc, description)) {
                        requirements = entry.Req;
                        return true;
                    }
                }
            }
        }
        nri::MemoryDesc queried{};
        const auto* texture = std::get_if<RHITextureDesc>(&description);
        const bool ok = texture ? RHITexture::QueryMemoryRequirements(*texture, queried) :
            RHIBuffer::QueryMemoryRequirements(std::get<RHIBufferDesc>(description), queried);
        if (!ok || !queried.size || !queried.alignment) return false;
        requirements = BuildTransientRequirements(device, description, queried);
        if (useCache) {
            auto& cache = GetTransientReqCache();
            std::lock_guard lock(cache.Mutex);
            if (cache.Epoch != epoch) {
                cache.Buckets.clear();
                cache.Count = 0;
                cache.Epoch = epoch;
            }
            if (cache.Count >= 512u) {
                cache.Buckets.clear();
                cache.Count = 0;
            }
            cache.Buckets[key].push_back({ description, requirements });
            ++cache.Count;
        }
        return true;
    }
    bool RHITransientResources::InitPlaced(const std::vector<RHITransientDesc>& descriptions, const std::vector<uint32_t>& blocks) {
        if (!blocks.empty() && blocks.size() != descriptions.size()) return false;
        std::vector<RHITransientPlacement> placements(descriptions.size());
        std::vector<uint32_t> firstPerBlock(descriptions.size(), UINT32_MAX);
        for (uint32_t i = 0; i < descriptions.size(); ++i) {
            const uint32_t block = blocks.empty() ? i : blocks[i];
            if (block >= descriptions.size()) return false;
            if (!blocks.empty()) {
                if (firstPerBlock[block] == UINT32_MAX) {
                    firstPerBlock[block] = i;
                } else if (!SameTransientDescription(descriptions[i], descriptions[firstPerBlock[block]])) {
                    return false;
                }
            }
            placements[i] = {block, 0ull};
        }
        return InitPlaced(descriptions, placements);
    }
    bool RHITransientResources::InitPlaced(const std::vector<RHITransientDesc>& descriptions,
                                           const std::vector<RHITransientPlacement>& placements) {
        auto& device = RHIDevice::Get();
        if (!device.CanCreateResources() || !device.GetCapabilities().HasPlacedResourcePrimitives ||
            descriptions.size() >= UINT32_MAX || placements.size() != descriptions.size()) return false;
        auto candidate = std::make_unique<Storage>(); candidate->Epoch = device.GetEpoch();
        candidate->Entries.resize(descriptions.size());
        struct Heap {
            bool Used = false;
            uint32_t MemoryType = 0;
            RHITransientHeapCategory HeapCategory = RHITransientHeapCategory::Default;
            bool MustBeDedicated = false;
            bool AllowMultisample = false;
            uint64_t SizeBytes = 0;
            uint64_t MaxAlignment = 1;
            nri::Memory* Native = nullptr;
            std::vector<uint32_t> Members;
        };
        std::vector<Heap> heaps(descriptions.size());
        for (uint32_t i = 0; i < descriptions.size(); ++i) {
            const auto& placement = placements[i];
            if (placement.HeapIndex >= descriptions.size()) return false;
            const auto* buffer = std::get_if<RHIBufferDesc>(&descriptions[i]);
            if (buffer && buffer->MemoryLocation != RHIMemoryLocation::Device) return false;
            auto& requirements = candidate->Entries[i].Requirements;
            if (!QueryRequirements(descriptions[i], requirements)) return false;
            if ((placement.OffsetBytes % requirements.Alignment) != 0 ||
                placement.OffsetBytes > UINT64_MAX - requirements.SizeBytes) return false;
            candidate->Entries[i].Placement = placement;

            auto& heap = heaps[placement.HeapIndex];
            if (!heap.Used) {
                heap.Used = true;
                heap.MemoryType = requirements.MemoryType;
                heap.HeapCategory = requirements.HeapCategory;
                heap.MustBeDedicated = requirements.MustBeDedicated;
                heap.AllowMultisample = requirements.AllowMultisample;
                heap.SizeBytes = placement.OffsetBytes + requirements.SizeBytes;
                heap.MaxAlignment = requirements.Alignment;
                if (heap.MustBeDedicated && placement.OffsetBytes != 0) return false;
                heap.Members.push_back(i);
            } else {
                if (requirements.MustBeDedicated || heap.MustBeDedicated ||
                    requirements.MemoryType != heap.MemoryType ||
                    (device.GetCapabilities().MemoryHeapTier == 0 && requirements.HeapCategory != heap.HeapCategory)) {
                    return false;
                }
                for (uint32_t existingIdx : heap.Members) {
                    const auto& existing = candidate->Entries[existingIdx];
                    if (ByteRangesOverlap(placement.OffsetBytes, requirements.SizeBytes,
                                          existing.Placement.OffsetBytes, existing.Requirements.SizeBytes) &&
                        !device.GetCapabilities().HasResourceAliasingFeature) {
                        return false;
                    }
                }
                heap.AllowMultisample = heap.AllowMultisample || requirements.AllowMultisample;
                heap.MaxAlignment = std::max(heap.MaxAlignment, requirements.Alignment);
                heap.SizeBytes = std::max(heap.SizeBytes, placement.OffsetBytes + requirements.SizeBytes);
                heap.Members.push_back(i);
            }
        }
        const auto core = device.GetNRICore();
        bool gap = false;
        for (auto& heap : heaps) {
            if (!heap.Used) { gap = true; continue; }
            if (gap) return false;
            uint64_t allocAlignment = heap.MaxAlignment;
            if (device.GetBackend() == RHIType::Direct3D12) {
                const uint64_t d3dMinHeapAlign = heap.AllowMultisample ? (4ull * 1024ull * 1024ull) : 65536ull;
                allocAlignment = std::max(allocAlignment, d3dMinHeapAlign);
            }
            const uint64_t alignedSize = AlignUpBytes(heap.SizeBytes, allocAlignment);
            if (alignedSize == UINT64_MAX || candidate->AllocatedBytes > UINT64_MAX - alignedSize) return false;
            nri::AllocateMemoryDesc allocation{};
            allocation.size = alignedSize;
            allocation.type = heap.MemoryType;
            allocation.allowMultisampleTextures = heap.AllowMultisample;
            if (ScopedRHIFault::Invoke("AllocateTransientMemory", [&] {
                return core.AllocateMemory(*device.GetNRIDevice(), allocation, heap.Native);
            }) != nri::Result::SUCCESS || !heap.Native) return false;
            const uint64_t allocSize = allocation.size;
            MemoryTelemetryRegistry::Get().RecordAlloc(MemoryDomain::RHI_MemoryBlocks, allocSize);
            auto* native = heap.Native;
            auto lease = device.GetResources().Publish(RHIResourceKind::Memory, "Transient heap", {native},
                [core, native, allocSize] {
                    core.FreeMemory(native);
                    if (allocSize > 0) {
                        MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::RHI_MemoryBlocks, allocSize);
                    }
                });
            if (!lease.IsLive()) {
                core.FreeMemory(heap.Native);
                if (allocSize > 0) {
                    MemoryTelemetryRegistry::Get().RecordFree(MemoryDomain::RHI_MemoryBlocks, allocSize);
                }
                return false;
            }
            candidate->MemoryBlocks.push_back(std::move(lease));
            candidate->AllocatedBytes += allocation.size;
        }
        for (uint32_t i = 0; i < descriptions.size(); ++i) {
            auto& entry = candidate->Entries[i];
            auto* backing = heaps[entry.Placement.HeapIndex].Native;
            if (const auto* texture = std::get_if<RHITextureDesc>(&descriptions[i])) {
                if (!entry.Texture.InitPlaced(*texture, backing, entry.Placement.OffsetBytes)) return false;
                entry.View = MakeTransientView(entry.Texture);
            } else {
                if (!entry.Buffer.InitPlaced(std::get<RHIBufferDesc>(descriptions[i]), backing, entry.Placement.OffsetBytes)) return false;
                entry.View = MakeTransientView(entry.Buffer);
            }
        }
        m_Storage = std::move(candidate);
        return true;
    }
    bool RHITransientResources::RecordAlias(RHICommandBuffer& commands, uint32_t previous, uint32_t next, RHIAccess nextAccess) {
        auto& device = RHIDevice::Get();
        const auto* before = Get(previous); const auto* after = Get(next);
        if (!before || !after || previous == next || !commands.IsRecording() ||
            !device.CanSubmit() || !device.GetCapabilities().HasResourceAliasingFeature ||
            (device.GetBackend() != RHIType::Vulkan &&
                !(device.GetBackend() == RHIType::Direct3D12 && device.GetCapabilities().IsEnhancedBarriersSupported)) ||
            !m_Storage || previous >= m_Storage->Entries.size() || next >= m_Storage->Entries.size()) return false;
        const auto& prevEntry = m_Storage->Entries[previous];
        const auto& nextEntry = m_Storage->Entries[next];
        if (prevEntry.Placement.HeapIndex == UINT32_MAX ||
            prevEntry.Placement.HeapIndex != nextEntry.Placement.HeapIndex ||
            !ByteRangesOverlap(prevEntry.Placement.OffsetBytes, prevEntry.Requirements.SizeBytes,
                               nextEntry.Placement.OffsetBytes, nextEntry.Requirements.SizeBytes) ||
            !device.GetResources().CanAliasAfterCopySource(commands.GetNative(), before->Lease, after->Lease) ||
            (nextAccess != RHIAccess::CopyDest && !(after->Texture && nextAccess == RHIAccess::ColorAttachment)) ||
            !commands.KeepAlive(before->Lease) || !commands.KeepAlive(after->Lease)) return false;
        RHIBarrierGroup barriers;
        // Previous writes have already transitioned to copy-read. This alias
        // boundary waits for those reads before the next full clear/copy. It
        // deliberately performs no texture layout transition or write flush.
        // D3D12 requires enhanced barriers: legacy NRI global barriers are UAV-only.
        barriers.AddGlobal(RHIAccess::CopySource, nextAccess, RHIPipelineStage::AllCommands, RHIPipelineStage::AllCommands);
        return ScopedRHIFault::Invoke("TransientAliasBarrier", [&] {
            commands.PipelineBarrier(barriers);
            return commands.IsRecording() ? nri::Result::SUCCESS : nri::Result::FAILURE;
        }) == nri::Result::SUCCESS;
    }
    bool RHITransientResources::RecordAlias(RHICommandBuffer& commands, uint32_t previous, uint32_t next,
                                            RHIAccess previousAccess, RHIAccess nextAccess) {
        auto& device = RHIDevice::Get();
        const auto* before = Get(previous); const auto* after = Get(next);
        if (!before || !after || previous == next || !commands.IsRecording() ||
            !device.CanSubmit() || !device.GetCapabilities().HasResourceAliasingFeature ||
            (device.GetBackend() != RHIType::Vulkan &&
                !(device.GetBackend() == RHIType::Direct3D12 && device.GetCapabilities().IsEnhancedBarriersSupported)) ||
            !m_Storage || previous >= m_Storage->Entries.size() || next >= m_Storage->Entries.size()) return false;
        const auto& prevEntry = m_Storage->Entries[previous];
        const auto& nextEntry = m_Storage->Entries[next];
        if (prevEntry.Placement.HeapIndex == UINT32_MAX ||
            prevEntry.Placement.HeapIndex != nextEntry.Placement.HeapIndex ||
            !ByteRangesOverlap(prevEntry.Placement.OffsetBytes, prevEntry.Requirements.SizeBytes,
                               nextEntry.Placement.OffsetBytes, nextEntry.Requirements.SizeBytes) ||
            previousAccess == RHIAccess::None || nextAccess == RHIAccess::None ||
            !device.GetResources().CanAliasAfterUse(commands.GetNative(), before->Lease, after->Lease) ||
            !commands.KeepAlive(before->Lease) || !commands.KeepAlive(after->Lease)) return false;
        RHIBarrierGroup barriers;
        // Synchronizes prior occupant access on shared placed backing before initializing next occupant.
        barriers.AddGlobal(previousAccess, nextAccess, RHIPipelineStage::AllCommands, RHIPipelineStage::AllCommands);
        return ScopedRHIFault::Invoke("TransientAliasBarrier", [&] {
            commands.PipelineBarrier(barriers);
            return commands.IsRecording() ? nri::Result::SUCCESS : nri::Result::FAILURE;
        }) == nri::Result::SUCCESS;
    }
    bool RHITransientResources::ResetTrackedStates() {
        auto& device = RHIDevice::Get();
        if (!device.IsOwnerThread() || !m_Storage || m_Storage->Epoch != device.GetEpoch()) return false;
        auto& resources = device.GetResources();
        for (const auto& entry : m_Storage->Entries) {
            if (!entry.View.IsLive() || resources.IsInUse(entry.View.Lease)) return false;
        }
        for (const auto& entry : m_Storage->Entries) {
            if (entry.View.Texture) {
                if (!resources.SetTextureState(entry.View.Lease,
                    {nri::AccessBits::NONE, nri::Layout::UNDEFINED, nri::StageBits::NONE},
                    0, nri::REMAINING, 0, nri::REMAINING, nri::PlaneBits::ALL)) return false;
            } else if (entry.View.Buffer) {
                if (!resources.SetBufferState(entry.View.Lease, {nri::AccessBits::NONE, nri::StageBits::NONE})) return false;
            }
        }
        return true;
    }
    bool RHITransientResources::KeepAliveAll(RHICommandBuffer& commands) const {
        auto& device = RHIDevice::Get();
        if (!device.IsOwnerThread() || !m_Storage || m_Storage->Epoch != device.GetEpoch() || !commands.IsRecording()) return false;
        for (const auto& blockLease : m_Storage->MemoryBlocks) {
            if (!commands.KeepAlive(blockLease)) return false;
        }
        for (const auto& entry : m_Storage->Entries) {
            if (!commands.KeepAlive(entry.View.Lease)) return false;
        }
        return true;
    }
    const RHITransientView* RHITransientResources::Get(uint32_t index) const {
        auto& device = RHIDevice::Get();
        if (!device.IsOwnerThread() || !m_Storage || m_Storage->Epoch != device.GetEpoch() || index >= m_Storage->Entries.size()) return nullptr;
        const auto& view = m_Storage->Entries[index].View;
        return view.IsLive() ? &view : nullptr;
    }
    RHITexture* RHITransientResources::GetTexture(uint32_t index) {
        auto& device = RHIDevice::Get();
        if (!device.IsOwnerThread() || !m_Storage || m_Storage->Epoch != device.GetEpoch() || index >= m_Storage->Entries.size()) return nullptr;
        auto& tex = m_Storage->Entries[index].Texture;
        return tex.IsValid() ? &tex : nullptr;
    }
    const RHITexture* RHITransientResources::GetTexture(uint32_t index) const {
        auto& device = RHIDevice::Get();
        if (!device.IsOwnerThread() || !m_Storage || m_Storage->Epoch != device.GetEpoch() || index >= m_Storage->Entries.size()) return nullptr;
        const auto& tex = m_Storage->Entries[index].Texture;
        return tex.IsValid() ? &tex : nullptr;
    }
    RHIBuffer* RHITransientResources::GetBuffer(uint32_t index) {
        auto& device = RHIDevice::Get();
        if (!device.IsOwnerThread() || !m_Storage || m_Storage->Epoch != device.GetEpoch() || index >= m_Storage->Entries.size()) return nullptr;
        auto& buf = m_Storage->Entries[index].Buffer;
        return buf.IsValid() ? &buf : nullptr;
    }
    const RHIBuffer* RHITransientResources::GetBuffer(uint32_t index) const {
        auto& device = RHIDevice::Get();
        if (!device.IsOwnerThread() || !m_Storage || m_Storage->Epoch != device.GetEpoch() || index >= m_Storage->Entries.size()) return nullptr;
        const auto& buf = m_Storage->Entries[index].Buffer;
        return buf.IsValid() ? &buf : nullptr;
    }
    const RHITransientRequirements* RHITransientResources::GetRequirements(uint32_t index) const {
        return Get(index) ? &m_Storage->Entries[index].Requirements : nullptr;
    }
    uint64_t RHITransientResources::GetByteOffset(uint32_t index) const {
        return Get(index) ? m_Storage->Entries[index].Placement.OffsetBytes : 0;
    }
    uint32_t RHITransientResources::GetHeapIndex(uint32_t index) const {
        return Get(index) ? m_Storage->Entries[index].Placement.HeapIndex : UINT32_MAX;
    }
    uint32_t RHITransientResources::GetHeapCount() const {
        return m_Storage ? static_cast<uint32_t>(m_Storage->MemoryBlocks.size()) : 0u;
    }
    uint64_t RHITransientResources::GetAllocatedBytes() const { return m_Storage ? m_Storage->AllocatedBytes : 0; }
}
