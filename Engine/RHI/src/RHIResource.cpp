#include "RHIResourceInternal.hpp"

namespace Kite::RHI {
    bool RHIRecordingLease::Empty() const { return !m_State || m_State->Resources.empty(); }
    bool RHIRecordingLease::IsLive() const {
        if (Empty()) return false;
        for (const auto& resource : m_State->Resources) if (!resource.IsLive()) return false;
        return true;
    }

    bool RHIResourceLease::IsLive() const {
        return m_Generation && m_Generation->Live && m_Generation->Owner->Live;
    }
    RHIResourceHandle RHIResourceLease::GetHandle() const { return m_Generation ? m_Generation->Handle : RHIResourceHandle{}; }

    // An unresolved process-exit device is deliberately quarantined. Never invoke
    // native cleanup through a destroyed RHIDevice or release in-flight storage.
    RHIResourceService::~RHIResourceService() {
        if (m_Owner && m_Owner->Live) {
            (void)new std::shared_ptr<RHIResourceOwner>(std::move(m_Owner));
        }
    }
    bool RHIResourceService::Open(std::function<void()> destroyDevice) {
        if (m_Owner && m_Owner->Live) return false;
        static std::atomic<uint64_t> nextEpoch{1};
        m_Owner = std::make_shared<RHIResourceOwner>();
        m_Owner->Epoch = nextEpoch.fetch_add(1);
        m_Owner->DestroyDevice = std::move(destroyDevice);
        return true;
    }
    uint64_t RHIResourceService::GetEpoch() const { return m_Owner && m_Owner->Live ? m_Owner->Epoch : 0; }
    bool RHIResourceService::IsOwnerThread() const {
        return m_Owner && m_Owner->Live &&
            m_Owner->Thread.load(std::memory_order_acquire) == std::this_thread::get_id();
    }
    bool RHIResourceService::TransferOwnerThread(std::thread::id newOwner) {
        if (!m_Owner || !m_Owner->Live || !IsOwnerThread() || newOwner == std::thread::id{}) return false;
        m_Owner->Thread.store(newOwner, std::memory_order_release);
        return true;
    }

    RHIResourceLease RHIResourceService::Publish(RHIResourceKind kind, std::string name,
        std::initializer_list<const void*> aliases, std::function<void()> cleanup, std::vector<RHIResourceLease> dependencies) {
        auto owner = m_Owner;
        if (!owner || !owner->Live || owner->Thread.load(std::memory_order_acquire) != std::this_thread::get_id()) return {};
        for (const auto& dependency : dependencies) if (!dependency.IsLive() || dependency.GetHandle().Epoch != owner->Epoch) return {};
        for (auto alias : aliases) if (alias && AcquireNative(alias).IsLive()) return {};
        const uint32_t totalSlots = static_cast<uint32_t>(owner->Slots.size());
        uint32_t index = totalSlots;
        if (totalSlots > 0u) {
            const uint32_t start = owner->NextFreeSlotHint % totalSlots;
            for (uint32_t step = 0u; step < totalSlots; ++step) {
                const uint32_t probe = (start + step) % totalSlots;
                if (owner->Slots[probe].Value.expired() && owner->Slots[probe].Generation != UINT32_MAX) {
                    index = probe;
                    break;
                }
            }
        }
        if (index == totalSlots) owner->Slots.emplace_back();
        owner->NextFreeSlotHint = index + 1u;
        auto& slot = owner->Slots[index];
        auto generation = std::make_shared<RHIResourceGeneration>();
        generation->Owner = owner;
        generation->Handle = {owner->Epoch, index, ++slot.Generation};
        generation->Kind = kind; generation->Name = std::move(name);
        if (kind == RHIResourceKind::Texture && aliases.size())
            generation->NativeTexture = static_cast<nri::Texture*>(const_cast<void*>(*aliases.begin()));
        if ((kind == RHIResourceKind::Buffer || kind == RHIResourceKind::AccelerationStructure) && aliases.size())
            generation->NativeBuffer = static_cast<nri::Buffer*>(const_cast<void*>(*aliases.begin()));
        generation->Cleanup = std::move(cleanup); generation->Dependencies = std::move(dependencies);
        slot.Value = generation;
        generation->RegisteredAliases.reserve(aliases.size());
        for (auto alias : aliases) {
            if (alias) {
                owner->Aliases[alias] = generation;
                generation->RegisteredAliases.push_back(alias);
            }
        }
        return RHIResourceLease(std::move(generation));
    }
    RHIResourceLease RHIResourceService::Acquire(RHIResourceHandle handle) const {
        const RHIResourceOwner* owner = m_Owner.get();
        if (!owner || !owner->Live || handle.Epoch != owner->Epoch || handle.Slot >= owner->Slots.size() ||
            owner->Thread != std::this_thread::get_id()) return {};
        const auto& slot = owner->Slots[handle.Slot];
        if (slot.Generation != handle.Generation) return {};
        RHIResourceLease lease(slot.Value.lock());
        return lease.IsLive() ? lease : RHIResourceLease{};
    }
    RHIResourceLease RHIResourceService::AcquireNative(const void* alias) const {
        const RHIResourceOwner* owner = m_Owner.get();
        if (!alias || !owner || !owner->Live || owner->Thread != std::this_thread::get_id()) return {};
        if (alias == owner->LastCmdAlias) {
            RHIResourceLease cached(owner->LastCmdGen.lock());
            if (cached.IsLive()) return cached;
        }
        const auto it = owner->Aliases.find(alias);
        if (it == owner->Aliases.end()) return {};
        RHIResourceLease lease(it->second.lock());
        return lease.IsLive() ? lease : RHIResourceLease{};
    }
    void RHIResourceService::AddAlias(const RHIResourceLease& lease, const void* alias) {
        auto existing = AcquireNative(alias);
        if (existing.IsLive() && existing.GetHandle() != lease.GetHandle()) return;
        if (alias && lease.IsLive() && lease.GetHandle().Epoch == GetEpoch() && m_Owner->Thread == std::this_thread::get_id()) {
            m_Owner->Aliases[alias] = lease.m_Generation;
            lease.m_Generation->RegisteredAliases.push_back(alias);
        }
    }
    void RHIResourceService::BeforeDeviceClose(std::function<void()> closeOwner) {
        if (IsOwnerThread()) m_Owner->BeforeClose.push_back(std::move(closeOwner));
    }
    void RHIResourceService::PrepareDeviceClose() {
        if (!IsOwnerThread()) return;
        auto hooks = std::move(m_Owner->BeforeClose);
        m_Owner->BeforeClose.clear();
        for (auto& close : hooks) close();
    }
    void RHIResourceService::DeferUntilDrain(std::function<void()> release) {
        if (!release) return;
        if (m_Owner && m_Owner->Live) m_Owner->Retire(std::move(release));
        else release();
    }
    std::function<void(std::function<void()>)> RHIResourceService::GetDeferredReleaser() const {
        std::weak_ptr<RHIResourceOwner> owner = m_Owner;
        return [owner](std::function<void()> release) {
            if (!release) return;
            if (auto context = owner.lock(); context && context->Live) context->Retire(std::move(release));
            else release();
        };
    }
    bool RHIResourceService::AppendPin(RHIRecordingLease& pins, const RHIResourceLease& resource) const {
        if (!IsOwnerThread() || !resource.IsLive() || resource.GetHandle().Epoch != GetEpoch()) return false;
        if (!pins.m_State) pins.m_State = std::make_shared<RHIRecordingState>();
        else if (pins.m_State.use_count() > 1) {
            auto replacement = std::make_shared<RHIRecordingState>();
            replacement->Excluded = pins.m_State->Excluded;
            for (const auto& prior : pins.m_State->Resources) if (!replacement->Append(prior)) return false;
            pins.m_State = std::move(replacement);
        }
        return pins.m_State->Append(resource);
    }
    RHIRecordingLease RHIResourceService::Pin(const RHIResourceLease& resource) const {
        RHIRecordingLease pins;
        if (!AppendPin(pins, resource)) pins.Reset();
        return pins;
    }
    bool RHIResourceService::IsInUse(const RHIResourceLease& resource) const {
        return resource.m_Generation && resource.m_Generation->Pins.load() != 0;
    }
    bool RHIResourceService::BeginRecording(const void* commands) {
        auto lease = AcquireNative(commands);
        if (!lease.IsLive() || lease.m_Generation->Kind != RHIResourceKind::Commands || IsInUse(lease) ||
            (lease.m_Generation->ValidatorOwner != nullptr || bool(lease.m_Generation->AccessValidator)) ||
            lease.m_Generation->Recording != RHIResourceGeneration::CommandState::Empty) return false;
        lease.m_Generation->Recording = RHIResourceGeneration::CommandState::Recording;
        lease.m_Generation->BoundDescriptorPool = nullptr;
        if (lease.m_Generation->PendingStates.bucket_count() < 128u) {
            lease.m_Generation->PendingStates.reserve(128u);
        }
        m_Owner->LastCmdAlias = commands;
        m_Owner->LastCmdGen = lease.m_Generation;
        return true;
    }
    bool RHIResourceService::EndRecording(const void* commands, bool executable) {
        auto lease = AcquireNative(commands);
        if (!lease.IsLive() || lease.m_Generation->Kind != RHIResourceKind::Commands) return false;
        const bool hasValidator = (lease.m_Generation->ValidatorOwner != nullptr || bool(lease.m_Generation->AccessValidator));
        executable = executable && !hasValidator && !lease.m_Generation->InRendering && lease.m_Generation->Recording == RHIResourceGeneration::CommandState::Recording;
        lease.m_Generation->Recording = executable ? RHIResourceGeneration::CommandState::Executable : RHIResourceGeneration::CommandState::Abandoned;
        return executable;
    }
    bool RHIResourceService::IsRecording(const void* commands) const {
        auto lease = AcquireNative(commands);
        return lease.IsLive() && lease.m_Generation->Kind == RHIResourceKind::Commands &&
            lease.m_Generation->Recording == RHIResourceGeneration::CommandState::Recording;
    }
    bool RHIResourceService::IsRecording(const RHIResourceLease& commandLease) const {
        return IsOwnerThread() && commandLease.IsLive() &&
            commandLease.GetHandle().Epoch == GetEpoch() &&
            commandLease.m_Generation->Kind == RHIResourceKind::Commands &&
            commandLease.m_Generation->Recording == RHIResourceGeneration::CommandState::Recording;
    }
    bool RHIResourceService::SetRendering(const void* commands, bool rendering) {
        auto command = AcquireNative(commands);
        if (!RHIRecordingState::IsRecordingLease(command) || command.m_Generation->InRendering == rendering) return false;
        command.m_Generation->InRendering = rendering;
        return true;
    }
    bool RHIResourceService::CanAliasAfterCopySource(const void* commands, const RHIResourceLease& previous, const RHIResourceLease& next) const {
        if (!IsOwnerThread() || !IsRecording(commands) || !previous.IsLive() || !next.IsLive() ||
            previous.GetHandle().Epoch != GetEpoch() || next.GetHandle().Epoch != GetEpoch() || previous.GetHandle() == next.GetHandle()) return false;
        const auto command = AcquireNative(commands);
        if (command.m_Generation->InRendering) return false;
        auto state = [&](const RHIResourceLease& resource) -> const RHITrackedState& {
            const auto found = command.m_Generation->PendingStates.find(resource.m_Generation.get());
            return found == command.m_Generation->PendingStates.end() ? resource.m_Generation->State : found->second.State;
        };
        const auto& before = state(previous); const auto& after = state(next);
        if (!before.Defined || !after.Defined || before.Texture != after.Texture) return false;
        if (!before.Texture) return before.Buffer.access == nri::AccessBits::COPY_SOURCE && after.Buffer.access == nri::AccessBits::NONE;
        return !before.Textures.empty() && !after.Textures.empty() &&
            std::all_of(before.Textures.begin(), before.Textures.end(), [](const auto& s) {
                return s.layout == nri::Layout::COPY_SOURCE && s.access == nri::AccessBits::COPY_SOURCE;
            }) && std::all_of(after.Textures.begin(), after.Textures.end(), [](const auto& s) {
                return s.layout == nri::Layout::UNDEFINED && s.access == nri::AccessBits::NONE;
            });
    }
    bool RHIResourceService::CanAliasAfterUse(const void* commands, const RHIResourceLease& previous, const RHIResourceLease& next) const {
        if (!IsOwnerThread() || !IsRecording(commands) || !previous.IsLive() || !next.IsLive() ||
            previous.GetHandle().Epoch != GetEpoch() || next.GetHandle().Epoch != GetEpoch() || previous.GetHandle() == next.GetHandle()) return false;
        const auto command = AcquireNative(commands);
        if (command.m_Generation->InRendering) return false;
        const auto foundBefore = command.m_Generation->PendingStates.find(previous.m_Generation.get());
        const auto& before = (foundBefore != command.m_Generation->PendingStates.end())
            ? foundBefore->second.State
            : previous.m_Generation->State;
        const auto foundAfter = command.m_Generation->PendingStates.find(next.m_Generation.get());
        if (foundAfter != command.m_Generation->PendingStates.end()) return false;
        const auto& after = next.m_Generation->State;
        if (!before.Defined || !after.Defined) return false;
        const bool beforeUsed = before.Texture
            ? (!before.Textures.empty() && std::any_of(before.Textures.begin(), before.Textures.end(), [](const auto& s) {
                return s.layout != nri::Layout::UNDEFINED || s.access != nri::AccessBits::NONE;
            }))
            : (before.Buffer.access != nri::AccessBits::NONE);
        const bool afterUnused = after.Texture
            ? (!after.Textures.empty() && std::all_of(after.Textures.begin(), after.Textures.end(), [](const auto& s) {
                return s.layout == nri::Layout::UNDEFINED && s.access == nri::AccessBits::NONE;
            }))
            : (after.Buffer.access == nri::AccessBits::NONE);
        return beforeUsed && afterUnused;
    }
    bool RHIResourceService::HasPendingState(const void* commands, const RHIResourceLease& resource) const {
        if (!IsOwnerThread() || !IsRecording(commands) || !resource.IsLive() ||
            resource.GetHandle().Epoch != GetEpoch()) return false;
        const auto command = AcquireNative(commands);
        return command.m_Generation->PendingStates.contains(resource.m_Generation.get());
    }
    bool RHIResourceService::IsExecutable(const void* commands) const {
        auto lease = AcquireNative(commands);
        return lease.IsLive() && lease.m_Generation->Kind == RHIResourceKind::Commands &&
            lease.m_Generation->Recording == RHIResourceGeneration::CommandState::Executable;
    }
    bool RHIResourceService::IsExecutable(const RHIResourceLease& commandLease) const {
        return IsOwnerThread() && commandLease.IsLive() &&
            commandLease.GetHandle().Epoch == GetEpoch() &&
            commandLease.m_Generation->Kind == RHIResourceKind::Commands &&
            commandLease.m_Generation->Recording == RHIResourceGeneration::CommandState::Executable;
    }
    bool RHIResourceService::RecordUse(const void* commands, const RHIResourceLease& resource) {
        auto command = AcquireNative(commands);
        if (!command.IsLive()) return false;
        return RHIRecordingState::RecordUseWithState(*this, command, resource, command.m_Generation->RecordedUses.m_State);
    }
    bool RHIResourceService::RecordNativeUse(const void* commands, const void* alias) {
        if (!IsOwnerThread()) return false;
        if (!alias) return true;
        auto command = AcquireNative(commands);
        auto resource = AcquireNative(alias);
        bool needPin = false;
        if (!RHIRecordingState::PrepareNativeUseResolved(m_Owner.get(), command, commands, resource, alias, needPin)) return false;
        if (!needPin) return true;
        return RHIRecordingState::RecordUseWithState(*this, command, resource, command.m_Generation->RecordedUses.m_State);
    }
    bool RHIResourceService::MarkDescriptorSet(const RHIResourceLease& lease, std::vector<std::pair<nri::DescriptorType,uint32_t>> ranges) {
        if (!IsOwnerThread() || !lease.IsLive() || lease.m_Generation->Kind!=RHIResourceKind::DescriptorSet) return false;
        lease.m_Generation->ManagedDescriptorSet=true;
        lease.m_Generation->DescriptorRanges=std::move(ranges);
        lease.m_Generation->AccessCacheValid=false;
        lease.m_Generation->UniqueDepsCacheValid=false;
        m_Owner->AccessCacheMutationSeq.fetch_add(1, std::memory_order_release);
        return true;
    }
    bool RHIResourceService::RecordDescriptorUse(const void* commands, const void* alias) {
        if (!IsOwnerThread()) return false;
        if (!alias) return true;
        const auto command = AcquireNative(commands);
        const auto resource = AcquireNative(alias);
        if (!RHIRecordingState::CheckDescriptorAlias(command, resource, alias)) {
            RHIRecordingState::AbandonCommand(command);
            return false;
        }
        bool needPin = false;
        if (!RHIRecordingState::PrepareNativeUseResolved(m_Owner.get(), command, commands, resource, alias, needPin)) return false;
        if (!needPin) return true;
        return RHIRecordingState::RecordUseWithState(*this, command, resource, command.m_Generation->RecordedUses.m_State);
    }
    bool RHIResourceService::RecordDescriptorSetUse(const void* commands, const void* alias) {
        if (!IsOwnerThread()) return false;
        if (!alias) return true;
        const auto command = AcquireNative(commands);
        const auto resource = AcquireNative(alias);
        if (!RHIRecordingState::CheckDescriptorSetAlias(command, resource)) {
            RHIRecordingState::AbandonCommand(command);
            return false;
        }
        bool needPin = false;
        if (!RHIRecordingState::PrepareNativeUseResolved(m_Owner.get(), command, commands, resource, alias, needPin)) return false;
        if (!needPin) return true;
        return RHIRecordingState::RecordUseWithState(*this, command, resource, command.m_Generation->RecordedUses.m_State);
    }
    bool RHIResourceService::RecordDescriptorPoolBind(const void* commands, const void* poolAlias, bool& outAlreadyBound) {
        outAlreadyBound = false;
        if (!IsOwnerThread()) return false;
        if (!poolAlias) return true;
        auto command = AcquireNative(commands);
        if (!RHIRecordingState::IsRecordingLease(command)) return false;
        if (command.m_Generation->BoundDescriptorPool == poolAlias) {
            outAlreadyBound = true;
            return true;
        }
        auto resource = AcquireNative(poolAlias);
        bool needPin = false;
        if (!RHIRecordingState::PrepareNativeUseResolved(m_Owner.get(), command, commands, resource, poolAlias, needPin)) return false;
        if (needPin && !RHIRecordingState::RecordUseWithState(*this, command, resource, command.m_Generation->RecordedUses.m_State)) return false;
        command.m_Generation->BoundDescriptorPool = poolAlias;
        return true;
    }
    bool RHIResourceService::IsDescriptorRangeUnchanged(const RHIResourceLease& setLease,
                                                          uint32_t range,
                                                          uint32_t baseSlot,
                                                          nri::Descriptor* const* descriptors,
                                                          uint32_t count) const {
        if (!IsOwnerThread() || !setLease.IsLive() || setLease.GetHandle().Epoch != GetEpoch() ||
            setLease.m_Generation->Kind != RHIResourceKind::DescriptorSet || IsInUse(setLease) ||
            !descriptors || count == 0u) {
            return false;
        }
        if (static_cast<bool>(ScopedRHIFault::CurrentHook()) || !IsRHIOperationAllowed("UpdateDescriptorRanges")) {
            return false;
        }
        const auto* gen = setLease.m_Generation.get();
        if (!gen->ManagedDescriptorSet || range >= gen->DescriptorRanges.size()) {
            return false;
        }
        const auto [expected, rangeCount] = gen->DescriptorRanges[range];
        (void)expected;
        if (baseSlot > rangeCount || count > rangeCount - baseSlot) {
            return false;
        }
        const uint64_t ownerEpoch = GetEpoch();
        for (uint32_t i = 0u; i < count; ++i) {
            const uint64_t key = (static_cast<uint64_t>(range) << 32) | (baseSlot + i);
            const auto aliasIt = gen->RangeAliases.find(key);
            if (aliasIt == gen->RangeAliases.end() || aliasIt->second != descriptors[i]) {
                return false;
            }
            const auto rangeIt = gen->Ranges.find(key);
            if (rangeIt == gen->Ranges.end() || rangeIt->second.size() != 1u ||
                !rangeIt->second.front().IsLive() || rangeIt->second.front().GetHandle().Epoch != ownerEpoch) {
                return false;
            }
        }
        return true;
    }
    void RHIResourceService::DefineViewAccess(const void* alias, nri::AccessBits access, nri::Layout layout) {
        auto resource = AcquireNative(alias);
        if (!IsOwnerThread() || !resource.IsLive() || alias==resource.m_Generation->NativeTexture || alias==resource.m_Generation->NativeBuffer) return;
        const bool texture=resource.m_Generation->NativeTexture && (
            (access==nri::AccessBits::SHADER_RESOURCE && layout==nri::Layout::SHADER_RESOURCE) ||
            (access==nri::AccessBits::SHADER_RESOURCE_STORAGE && layout==nri::Layout::SHADER_RESOURCE_STORAGE) ||
            (access==nri::AccessBits::COLOR_ATTACHMENT && layout==nri::Layout::COLOR_ATTACHMENT) ||
            (access==nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE && layout==nri::Layout::DEPTH_STENCIL_ATTACHMENT) ||
            (access==nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_READ && layout==nri::Layout::DEPTH_STENCIL_READONLY));
        const bool buffer=resource.m_Generation->NativeBuffer && layout==nri::Layout::UNDEFINED &&
            (access==nri::AccessBits::CONSTANT_BUFFER || access==nri::AccessBits::SHADER_RESOURCE ||
             access==nri::AccessBits::SHADER_RESOURCE_STORAGE || access==nri::AccessBits::ACCELERATION_STRUCTURE_READ);
        if (texture || buffer) {
            resource.m_Generation->Views.emplace(alias,std::pair{access,layout});
            resource.m_Generation->AccessCacheValid=false;
            m_Owner->AccessCacheMutationSeq.fetch_add(1, std::memory_order_release);
        }
    }
    RHIResourceLease RHIResourceService::PublishTextureSRV(std::string name, nri::Descriptor* descriptor,
        const RHIResourceLease& backing, std::function<void()> cleanup) {
        if (!IsOwnerThread() || !descriptor || !backing.IsLive() || backing.GetHandle().Epoch!=GetEpoch() ||
            backing.m_Generation->Kind!=RHIResourceKind::Texture || !backing.m_Generation->NativeTexture) return {};
        auto view=Publish(RHIResourceKind::View,std::move(name),{descriptor},std::move(cleanup),{backing});
        if (view.IsLive()) view.m_Generation->ViewAccess=RHIResourceAccess{backing,backing.m_Generation->NativeTexture,
            nullptr,nri::AccessBits::SHADER_RESOURCE,nri::Layout::SHADER_RESOURCE};
        return view;
    }
    RHIResourceLease RHIResourceService::PublishBufferCBV(std::string name, nri::Descriptor* descriptor,
        const RHIResourceLease& backing, std::function<void()> cleanup) {
        if (!IsOwnerThread() || !descriptor || !backing.IsLive() || backing.GetHandle().Epoch!=GetEpoch() ||
            backing.m_Generation->Kind!=RHIResourceKind::Buffer || !backing.m_Generation->NativeBuffer) return {};
        auto view=Publish(RHIResourceKind::View,std::move(name),{descriptor},std::move(cleanup),{backing});
        if (view.IsLive()) view.m_Generation->ViewAccess=RHIResourceAccess{backing,nullptr,
            backing.m_Generation->NativeBuffer,nri::AccessBits::CONSTANT_BUFFER,nri::Layout::UNDEFINED};
        return view;
    }
    std::vector<RHIResourceAccess> RHIResourceService::GetAccesses(const RHIResourceLease& resource) const {
        if (!RHIRecordingState::EnsureAccessCache(resource)) return {};
        std::vector<RHIResourceAccess> out;
        out.reserve(resource.m_Generation->CachedAccesses.size());
        for (const auto& entry : resource.m_Generation->CachedAccesses) {
            auto depGen = entry.WeakGen.lock();
            if (!depGen || !depGen->Live || !depGen->Owner || !depGen->Owner->Live) return {};
            out.push_back({RHIResourceLease(std::move(depGen)), entry.Texture, entry.Buffer, entry.Access, entry.Layout});
        }
        return out;
    }
    std::span<nri::Buffer* const> RHIResourceService::GetCachedBuffers(const RHIResourceLease& resource) const {
        if (!RHIRecordingState::EnsureAccessCache(resource)) return {};
        const auto& cached = resource.m_Generation->CachedAccessBuffers;
        return std::span<nri::Buffer* const>(cached.data(), cached.size());
    }
    bool RHIResourceService::HasLiveDependencies(const RHIResourceLease& resource) const {
        return RHIRecordingState::EnsureAccessCache(resource);
    }
    bool RHIResourceService::CollectDescriptorReadTargets(const void* alias,
                                                           bool includeTextures,
                                                           std::vector<nri::Texture*>& outTextures,
                                                           std::vector<nri::Buffer*>& outBuffers) const {
        auto resource = AcquireNative(alias);
        if (!resource) return false;
        if (!RHIRecordingState::EnsureAccessCache(resource)) return true;
        if (includeTextures) {
            constexpr uint32_t kWriteAccessBits = static_cast<uint32_t>(
                nri::AccessBits::SHADER_RESOURCE_STORAGE |
                nri::AccessBits::COLOR_ATTACHMENT_WRITE |
                nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE |
                nri::AccessBits::COPY_DESTINATION |
                nri::AccessBits::RESOLVE_DESTINATION);
            for (nri::Texture* tex : resource.m_Generation->CachedTextures) {
                bool isWritableStorage = false;
                for (const auto& entry : resource.m_Generation->CachedAccesses) {
                    if (entry.Texture == tex &&
                        (entry.Layout == nri::Layout::SHADER_RESOURCE_STORAGE ||
                         (static_cast<uint32_t>(entry.Access) & kWriteAccessBits) != 0u)) {
                        isWritableStorage = true;
                        break;
                    }
                }
                if (!isWritableStorage) {
                    outTextures.push_back(tex);
                }
            }
        }
        outBuffers.insert(outBuffers.end(),
                          resource.m_Generation->CachedBuffers.begin(),
                          resource.m_Generation->CachedBuffers.end());
        return true;
    }
    bool RHIResourceService::SetAccessValidator(const void* commands, const void* owner,
        std::function<bool(const RHIResourceAccess&)> validator) {
        auto command = AcquireNative(commands);
        if (!owner || !validator || !IsRecording(commands) ||
            (command.m_Generation->ValidatorOwner && command.m_Generation->ValidatorOwner != owner)) return false;
        command.m_Generation->ValidatorOwner = owner;
        command.m_Generation->AccessValidator = std::move(validator);
        return true;
    }
    bool RHIResourceService::SetGraphScope(const void* commands, const void* owner) {
        auto command = AcquireNative(commands);
        if (!owner || !IsRecording(commands) ||
            (command.m_Generation->ValidatorOwner && command.m_Generation->ValidatorOwner != owner)) return false;
        command.m_Generation->ValidatorOwner = owner;
        command.m_Generation->AccessValidator = {};
        return true;
    }
    void RHIResourceService::ClearAccessValidator(const void* commands, const void* owner) {
        auto command = AcquireNative(commands);
        if (command.IsLive() && command.m_Generation->ValidatorOwner == owner) {
            command.m_Generation->AccessValidator = {};
            command.m_Generation->ValidatorOwner = nullptr;
        }
    }
    bool RHIResourceService::HasAccessValidator(const void* commands) const {
        auto command = AcquireNative(commands);
        return command.IsLive() && (command.m_Generation->ValidatorOwner != nullptr || bool(command.m_Generation->AccessValidator));
    }
    bool RHIResourceService::ValidateAccess(const void* commands, const void* alias, nri::AccessBits access, nri::Layout layout) {
        auto command = AcquireNative(commands);
        if (!IsRecording(commands)) return false;
        if (!command.m_Generation->AccessValidator) return true;
        auto resource = AcquireNative(alias);
        if (resource.IsLive() && command.m_Generation->AccessValidator({resource,
            resource.m_Generation->NativeTexture, resource.m_Generation->NativeBuffer, access, layout})) return true;
        command.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
        return false;
    }
    bool RHIResourceService::RecordUses(const void* commands, const RHIRecordingLease& resources) {
        if (resources.Empty()) return true;
        if (!resources.IsLive()) return false;
        for (const auto& resource : resources.m_State->Resources) if (!RecordUse(commands, resource)) return false;
        return true;
    }
    bool RHIResourceService::SnapshotSubmission(const void* const* commands, uint32_t count, RHIRecordingLease& pins) const {
        if (!IsOwnerThread() || (count && !commands)) return false;
        auto appendCmd = [&](const void* cmdPtr) -> bool {
            if (!IsExecutable(cmdPtr)) return false;
            auto lease = AcquireNative(cmdPtr);
            if (!AppendPin(pins, lease)) return false;
            const auto& uses = lease.m_Generation->RecordedUses;
            if (uses.m_State && !uses.m_State->Resources.empty()) {
                if (!pins.m_State) {
                    pins.m_State = std::make_shared<RHIRecordingState>();
                } else if (pins.m_State.use_count() > 1) {
                    auto replacement = std::make_shared<RHIRecordingState>();
                    replacement->Excluded = pins.m_State->Excluded;
                    replacement->Resources.reserve(pins.m_State->Resources.size() + uses.m_State->Resources.size());
                    replacement->Unique.reserve(pins.m_State->Unique.size() + uses.m_State->Resources.size());
                    for (const auto& prior : pins.m_State->Resources) {
                        if (!replacement->Append(prior)) return false;
                    }
                    pins.m_State = std::move(replacement);
                }
                pins.m_State->Resources.reserve(pins.m_State->Resources.size() + uses.m_State->Resources.size());
                pins.m_State->Unique.reserve(pins.m_State->Unique.size() + uses.m_State->Resources.size());
                for (const auto& resource : uses.m_State->Resources) {
                    if (!pins.m_State->AppendFlat(resource)) return false;
                }
            }
            return true;
        };
        if (count == 1u) {
            return appendCmd(commands[0]);
        }
        std::unordered_set<const void*> unique;
        for (uint32_t i = 0; i < count; ++i) {
            if (!unique.insert(commands[i]).second) return false;
            if (!appendCmd(commands[i])) return false;
        }
        return true;
    }
    void RHIResourceService::MarkSubmitted(const void* const* commands, uint32_t count) {
        for (uint32_t i = 0; i < count; ++i) {
            auto lease = AcquireNative(commands[i]);
            if (lease.IsLive()) {
                lease.m_Generation->Recording = RHIResourceGeneration::CommandState::Submitted;
                lease.m_Generation->BoundDescriptorPool = nullptr;
                lease.m_Generation->RecordedUses.Reset();
                lease.m_Generation->PendingStates.clear();
            }
        }
    }
    void RHIResourceService::AbandonRecording(const void* commands) {
        auto lease = AcquireNative(commands);
        if (lease.IsLive() && !IsInUse(lease)) {
            lease.m_Generation->Recording = RHIResourceGeneration::CommandState::Empty;
            lease.m_Generation->InRendering = false;
            lease.m_Generation->BoundDescriptorPool = nullptr;
            lease.m_Generation->RecordedUses.Reset();
            lease.m_Generation->PendingStates.clear();
        }
    }
    bool RHIResourceService::ReplaceDescriptorRange(const RHIResourceLease& lease, uint32_t range, uint32_t baseSlot, std::vector<RHIResourceLease> resources, const std::vector<const void*>& aliases, std::function<bool()> nativeUpdate) {
        if (!nativeUpdate) return false;
        auto thunk = [](void* ctx) -> bool {
            return (*static_cast<std::function<bool()>*>(ctx))();
        };
        return ReplaceDescriptorRangeSpan(lease, range, baseSlot, resources, aliases, thunk, &nativeUpdate);
    }
    bool RHIResourceService::CollectValidatedDescriptorBinding(
        RHIResourceService& svc,
        const RHIResourceLease& setLease,
        uint64_t expectedEpoch,
        uint32_t range,
        uint32_t slot,
        const RHIResourceLease& resource,
        const void* alias,
        std::vector<std::pair<uint64_t, std::vector<RHIResourceLease>>>& pendingRanges,
        std::vector<std::pair<uint64_t, std::vector<RHIResourceAccess>>>& pendingAccesses) {
        if (!resource.IsLive() || resource.GetHandle().Epoch != expectedEpoch) return false;
        if (range >= setLease.m_Generation->DescriptorRanges.size()) return false;
        const auto [expected, count] = setLease.m_Generation->DescriptorRanges[range];
        if (slot >= count) return false;

        const uint64_t key = (static_cast<uint64_t>(range) << 32) | slot;
        const auto kind = resource.m_Generation->Kind;
        if (kind != RHIResourceKind::Texture && kind != RHIResourceKind::Buffer &&
            kind != RHIResourceKind::AccelerationStructure && kind != RHIResourceKind::Sampler &&
            !(kind == RHIResourceKind::View && resource.m_Generation->ViewAccess)) return false;

        auto accesses = svc.GetAccesses(resource);
        const bool physical = std::any_of(accesses.begin(), accesses.end(), [](const auto& input) { return input.Texture || input.Buffer; });
        if ((kind == RHIResourceKind::Sampler && physical) || (kind != RHIResourceKind::Sampler && !physical)) return false;
        if (physical && !resource.m_Generation->ViewAccess &&
            (!(resource.m_Generation->NativeTexture || resource.m_Generation->NativeBuffer) ||
             !resource.m_Generation->Views.contains(alias))) return false;

        bool compatible = false;
        if (expected == nri::DescriptorType::SAMPLER) compatible = kind == RHIResourceKind::Sampler && !physical;
        else if (resource.m_Generation->ViewAccess) {
            const auto& view = *resource.m_Generation->ViewAccess;
            compatible = expected == nri::DescriptorType::MUTABLE ||
                (view.Texture && expected == nri::DescriptorType::TEXTURE) ||
                (view.Buffer && expected == nri::DescriptorType::CONSTANT_BUFFER);
        } else if (physical) {
            const auto role = resource.m_Generation->Views.at(alias);
            if (expected == nri::DescriptorType::TEXTURE) compatible = kind == RHIResourceKind::Texture && role.second == nri::Layout::SHADER_RESOURCE;
            else if (expected == nri::DescriptorType::STORAGE_TEXTURE) compatible = kind == RHIResourceKind::Texture && role.second == nri::Layout::SHADER_RESOURCE_STORAGE;
            else if (expected == nri::DescriptorType::CONSTANT_BUFFER) compatible = kind == RHIResourceKind::Buffer && role.first == nri::AccessBits::CONSTANT_BUFFER;
            else if (expected == nri::DescriptorType::BUFFER || expected == nri::DescriptorType::STRUCTURED_BUFFER)
                compatible = kind == RHIResourceKind::Buffer && role.first == nri::AccessBits::SHADER_RESOURCE;
            else if (expected == nri::DescriptorType::STORAGE_BUFFER || expected == nri::DescriptorType::STORAGE_STRUCTURED_BUFFER)
                compatible = kind == RHIResourceKind::Buffer && role.first == nri::AccessBits::SHADER_RESOURCE_STORAGE;
            else if (expected == nri::DescriptorType::ACCELERATION_STRUCTURE)
                compatible = kind == RHIResourceKind::AccelerationStructure && role.first == nri::AccessBits::ACCELERATION_STRUCTURE_READ;
            else if (expected == nri::DescriptorType::MUTABLE)
                compatible = (kind == RHIResourceKind::Buffer) || role.second == nri::Layout::SHADER_RESOURCE || role.second == nri::Layout::SHADER_RESOURCE_STORAGE;
        }
        if (!compatible) return false;
        if (const auto view = resource.m_Generation->Views.find(alias); view != resource.m_Generation->Views.end()) {
            accesses.push_back({resource, resource.m_Generation->NativeTexture,
                resource.m_Generation->NativeBuffer, view->second.first, view->second.second});
        }
        pendingAccesses.emplace_back(key, std::move(accesses));
        pendingRanges.emplace_back(key, std::vector<RHIResourceLease>{resource});
        return true;
    }

    bool RHIResourceService::ReplaceDescriptorRangeSpan(const RHIResourceLease& lease, uint32_t range, uint32_t baseSlot, std::span<const RHIResourceLease> resources, std::span<const void* const> aliases, bool (*nativeUpdate)(void*), void* userData) {
        if (resources.size() != aliases.size()) return false;
        if (!nativeUpdate) return false;
        const uint64_t expectedEpoch = GetEpoch();
        if (!IsOwnerThread() || !lease.IsLive() || lease.GetHandle().Epoch != expectedEpoch ||
            lease.m_Generation->Kind != RHIResourceKind::DescriptorSet || IsInUse(lease)) return false;
        if (resources.size() > UINT32_MAX - baseSlot) return false;
        if (!lease.m_Generation->ManagedDescriptorSet || range >= lease.m_Generation->DescriptorRanges.size()) return false;
        const auto count = lease.m_Generation->DescriptorRanges[range].second;
        if (baseSlot > count || resources.size() > count - baseSlot) return false;
        const bool bypassFaultActive =
            static_cast<bool>(ScopedRHIFault::CurrentHook()) ||
            !IsRHIOperationAllowed("UpdateDescriptorRanges");
        if (!bypassFaultActive) {
            bool allMatch = true;
            for (uint32_t i = 0; i < resources.size(); ++i) {
                const auto key = (static_cast<uint64_t>(range) << 32) | (baseSlot + i);
                const auto rangeIt = lease.m_Generation->Ranges.find(key);
                const auto aliasIt = lease.m_Generation->RangeAliases.find(key);
                if (rangeIt == lease.m_Generation->Ranges.end() ||
                    rangeIt->second.size() != 1u ||
                    rangeIt->second.front().GetHandle() != resources[i].GetHandle() ||
                    aliasIt == lease.m_Generation->RangeAliases.end() ||
                    aliasIt->second != aliases[i]) {
                    allMatch = false;
                    break;
                }
            }
            if (allMatch) {
                return true;
            }
        }
        std::vector<std::pair<uint64_t, std::vector<RHIResourceLease>>> pendingRanges;
        std::vector<std::pair<uint64_t, std::vector<RHIResourceAccess>>> pendingAccesses;
        pendingRanges.reserve(resources.size());
        pendingAccesses.reserve(resources.size());
        for (uint32_t i = 0; i < resources.size(); ++i) {
            if (!CollectValidatedDescriptorBinding(*this, lease, expectedEpoch, range, baseSlot + i, resources[i], aliases[i], pendingRanges, pendingAccesses)) {
                return false;
            }
        }
        if (!nativeUpdate(userData)) return false;
        for (size_t idx = 0; idx < pendingRanges.size(); ++idx) {
            const uint64_t key = pendingRanges[idx].first;
            lease.m_Generation->Ranges[key] = std::move(pendingRanges[idx].second);
            lease.m_Generation->RangeAliases[key] = aliases[idx];
        }
        for (auto& [key, vals] : pendingAccesses) lease.m_Generation->RangeAccesses[key] = std::move(vals);
        lease.m_Generation->AccessCacheValid = false;
        lease.m_Generation->UniqueDepsCacheValid = false;
        lease.m_Generation->CachedAccesses.clear();
        lease.m_Generation->CachedAccessBuffers.clear();
        lease.m_Generation->CachedUniqueDeps.clear();
        return true;
    }

    bool RHIResourceService::ReplaceSingleDescriptorRangesBatch(const RHIResourceLease& lease,
                                                                std::span<const uint32_t> ranges,
                                                                std::span<const RHIResourceLease> resources,
                                                                std::span<const void* const> aliases,
                                                                bool (*nativeUpdate)(void*), void* userData) {
        if (ranges.size() != resources.size() || resources.size() != aliases.size() || ranges.empty()) return false;
        if (!nativeUpdate) return false;
        const uint64_t expectedEpoch = GetEpoch();
        if (!IsOwnerThread() || !lease.IsLive() || lease.GetHandle().Epoch != expectedEpoch ||
            lease.m_Generation->Kind != RHIResourceKind::DescriptorSet || IsInUse(lease)) return false;
        if (!lease.m_Generation->ManagedDescriptorSet) return false;
        const bool bypassFaultActive =
            static_cast<bool>(ScopedRHIFault::CurrentHook()) ||
            !IsRHIOperationAllowed("UpdateDescriptorRanges");
        if (!bypassFaultActive) {
            bool allMatch = true;
            for (size_t i = 0; i < ranges.size(); ++i) {
                const auto key = static_cast<uint64_t>(ranges[i]) << 32;
                const auto rangeIt = lease.m_Generation->Ranges.find(key);
                const auto aliasIt = lease.m_Generation->RangeAliases.find(key);
                if (rangeIt == lease.m_Generation->Ranges.end() ||
                    rangeIt->second.size() != 1u ||
                    rangeIt->second.front().GetHandle() != resources[i].GetHandle() ||
                    aliasIt == lease.m_Generation->RangeAliases.end() ||
                    aliasIt->second != aliases[i]) {
                    allMatch = false;
                    break;
                }
            }
            if (allMatch) {
                return true;
            }
        }
        std::vector<std::pair<uint64_t, std::vector<RHIResourceLease>>> pendingRanges;
        std::vector<std::pair<uint64_t, std::vector<RHIResourceAccess>>> pendingAccesses;
        pendingRanges.reserve(ranges.size());
        pendingAccesses.reserve(ranges.size());
        for (size_t i = 0; i < ranges.size(); ++i) {
            if (!CollectValidatedDescriptorBinding(*this, lease, expectedEpoch, ranges[i], 0u, resources[i], aliases[i], pendingRanges, pendingAccesses)) {
                return false;
            }
        }
        if (!nativeUpdate(userData)) return false;
        for (size_t idx = 0; idx < pendingRanges.size(); ++idx) {
            const uint64_t key = pendingRanges[idx].first;
            lease.m_Generation->Ranges[key] = std::move(pendingRanges[idx].second);
            lease.m_Generation->RangeAliases[key] = aliases[idx];
        }
        for (auto& [key, vals] : pendingAccesses) lease.m_Generation->RangeAccesses[key] = std::move(vals);
        lease.m_Generation->AccessCacheValid = false;
        lease.m_Generation->UniqueDepsCacheValid = false;
        lease.m_Generation->CachedAccesses.clear();
        lease.m_Generation->CachedAccessBuffers.clear();
        lease.m_Generation->CachedUniqueDeps.clear();
        return true;
    }
    void RHIResourceService::CollectAfterDrain() {
        auto owner = m_Owner;
        if (!owner || owner->Thread != std::this_thread::get_id()) return;
        if (!owner->HasRetired.load(std::memory_order_acquire) &&
            !owner->HasExpiredAliasKeys.load(std::memory_order_acquire)) {
            return;
        }
        for (;;) {
            if (!owner->HasRetired.load(std::memory_order_acquire)) break;
            std::vector<std::function<void()>> releases;
            {
                std::lock_guard lock(owner->Mutex);
                releases.swap(owner->Retired);
                owner->HasRetired.store(false, std::memory_order_release);
            }
            if (releases.empty()) break;
            for (auto& release : releases) release();
            // Destructors of captured dependencies may enqueue another batch.
        }
        if (owner->HasExpiredAliasKeys.load(std::memory_order_acquire)) {
            std::vector<const void*> keys;
            uint32_t minFreedSlot = UINT32_MAX;
            {
                std::lock_guard lock(owner->Mutex);
                keys.swap(owner->ExpiredAliasKeys);
                owner->HasExpiredAliasKeys.store(false, std::memory_order_release);
                minFreedSlot = std::exchange(owner->MinFreedSlotHint, UINT32_MAX);
            }
            for (const void* key : keys) {
                if (auto it = owner->Aliases.find(key); it != owner->Aliases.end() && it->second.expired()) {
                    owner->Aliases.erase(it);
                }
            }
            if (minFreedSlot < owner->NextFreeSlotHint) {
                owner->NextFreeSlotHint = minFreedSlot;
            }
        }
    }
    void RHIResourceService::CloseAfterDrain() {
        auto owner = m_Owner;
        if (!owner || !owner->Live || owner->Thread != std::this_thread::get_id()) return;
        PrepareDeviceClose();
        owner->Live = false;
        std::vector<std::shared_ptr<RHIResourceGeneration>> resources;
        for (const auto& slot : owner->Slots) if (auto value = slot.Value.lock()) resources.push_back(std::move(value));
        std::stable_sort(resources.begin(), resources.end(), [](const auto& a, const auto& b) { return a->Kind > b->Kind; });
        for (auto& resource : resources) resource->Retire();
        CollectAfterDrain();
        owner->LastCmdAlias = nullptr;
        owner->LastCmdGen.reset();
        owner->Aliases.clear();
        auto destroy = std::move(owner->DestroyDevice);
        if (destroy) destroy();
    }

} // namespace Kite::RHI
