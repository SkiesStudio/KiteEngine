#include <Kite/RHI/RHIResource.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace Kite::RHI {
    struct RHITrackedState {
        bool Texture = false, Defined = false;
        uint16_t Mips = 1, Layers = 1;
        std::vector<nri::PlaneBits> Planes;
        std::vector<nri::AccessLayoutStage> Textures;
        nri::AccessStage Buffer{};
        nri::AccessBits HostAccess = nri::AccessBits::NONE;
        uint64_t Version = 0;
    };
    struct RHIPendingState {
        RHIResourceLease Resource;
        uint64_t BaseVersion = 0;
        RHITrackedState State;
    };
    struct RHIStateSubmission { std::vector<RHIPendingState> Published; };
    struct RHIResourceOwner {
        struct Slot { std::weak_ptr<RHIResourceGeneration> Value; uint32_t Generation = 0; };
        uint64_t Epoch = 0;
        std::atomic<bool> Live = true;
        std::atomic<uint64_t> AccessCacheMutationSeq{1};
        uint32_t NextFreeSlotHint = 0;
        std::thread::id Thread = std::this_thread::get_id();
        std::function<void()> DestroyDevice;
        std::vector<Slot> Slots;
        std::unordered_map<const void*, std::weak_ptr<RHIResourceGeneration>> Aliases;
        std::mutex Mutex;
        std::vector<std::function<void()>> Retired;
        std::vector<std::function<void()>> BeforeClose;
        void Retire(std::function<void()> cleanup) {
            std::lock_guard lock(Mutex);
            Retired.push_back(std::move(cleanup));
        }
    };

    struct RHICachedAccessEntry {
        std::weak_ptr<RHIResourceGeneration> WeakGen;
        RHIResourceHandle Handle{};
        nri::Texture* Texture = nullptr;
        nri::Buffer* Buffer = nullptr;
        nri::AccessBits Access = nri::AccessBits::NONE;
        nri::Layout Layout = nri::Layout::UNDEFINED;
    };

    struct RHIResourceGeneration {
        std::shared_ptr<RHIResourceOwner> Owner;
        RHIResourceHandle Handle;
        RHIResourceKind Kind{};
        std::string Name;
        std::atomic<bool> Live = true;
        std::function<void()> Cleanup;
        std::vector<RHIResourceLease> Dependencies;
        std::unordered_map<uint64_t, std::vector<RHIResourceLease>> Ranges;
        std::atomic<uint32_t> Pins{0};
        enum class CommandState { Empty, Recording, Executable, Submitted, Abandoned };
        CommandState Recording = CommandState::Empty;
        bool InRendering = false;
        RHIRecordingLease RecordedUses;
        std::unordered_map<const void*, std::pair<nri::AccessBits, nri::Layout>> Views;
        std::unordered_map<uint64_t, std::vector<RHIResourceAccess>> RangeAccesses;
        std::unordered_map<uint64_t, const void*> RangeAliases;
        bool ManagedDescriptorSet = false;
        std::optional<RHIResourceAccess> ViewAccess;
        std::vector<std::pair<nri::DescriptorType,uint32_t>> DescriptorRanges;
        const void* ValidatorOwner = nullptr;
        std::function<bool(const RHIResourceAccess&)> AccessValidator;
        RHITrackedState State;
        nri::Texture* NativeTexture = nullptr;
        nri::Buffer* NativeBuffer = nullptr;
        std::unordered_map<RHIResourceGeneration*, RHIPendingState> PendingStates;
        bool AccessCacheValid = false;
        bool CachedAllDepsLive = false;
        bool CachedTypedValid = false;
        bool CachedManagedComplete = false;
        uint64_t CachedMutationSeq = 0;
        std::vector<RHICachedAccessEntry> CachedAccesses;
        std::vector<nri::Texture*> CachedTextures;
        std::vector<nri::Buffer*> CachedBuffers;
        std::vector<nri::Buffer*> CachedAccessBuffers;
        std::vector<std::weak_ptr<RHIResourceGeneration>> CachedUniqueDeps;
        ~RHIResourceGeneration() { Retire(); }
        void Retire() {
            if (!Live.exchange(false)) return;
            AccessCacheValid = false;
            CachedAccesses.clear();
            CachedTextures.clear();
            CachedBuffers.clear();
            CachedAccessBuffers.clear();
            CachedUniqueDeps.clear();
            RangeAliases.clear();
            if (Owner) Owner->AccessCacheMutationSeq.fetch_add(1, std::memory_order_release);
            auto cleanup = std::move(Cleanup);
            auto dependencies = std::move(Dependencies);
            auto ranges = std::move(Ranges);
            auto recorded = std::move(RecordedUses);
            Owner->Retire([cleanup = std::move(cleanup), dependencies = std::move(dependencies), ranges = std::move(ranges), recorded = std::move(recorded)] {
                if (cleanup) cleanup();
            });
        }
    };

    struct RHIRecordingState {
        uint64_t Epoch = 0;
        RHIResourceGeneration* Excluded = nullptr;
        std::vector<RHIResourceLease> Resources;
        std::unordered_set<RHIResourceGeneration*> Unique;
        ~RHIRecordingState() {
            for (auto& resource : Resources) resource.m_Generation->Pins.fetch_sub(1);
        }
        static bool EnsureAccessCache(const RHIResourceLease& root) {
            if (!root.IsLive()) return false;
            auto& gen = *root.m_Generation;
            auto& owner = *gen.Owner;
            const uint64_t seq = owner.AccessCacheMutationSeq.load(std::memory_order_acquire);
            if (gen.AccessCacheValid && gen.CachedMutationSeq == seq) {
                return gen.CachedAllDepsLive;
            }
            gen.CachedAccesses.clear();
            gen.CachedTextures.clear();
            gen.CachedBuffers.clear();
            gen.CachedAccessBuffers.clear();
            gen.CachedUniqueDeps.clear();
            const uint64_t ownerEpoch = owner.Epoch;
            struct AccessKey {
                uint32_t Slot;
                uint32_t Generation;
                uint32_t Access;
                uint32_t Layout;
                bool HasTex;
                bool HasBuf;
                bool operator==(const AccessKey&) const = default;
            };
            struct AccessKeyHash {
                size_t operator()(const AccessKey& k) const noexcept {
                    uint64_t h = (static_cast<uint64_t>(k.Slot) << 32) | k.Generation;
                    h ^= (static_cast<uint64_t>(k.Access) << 16) ^ k.Layout ^
                         (k.HasTex ? 0x100u : 0u) ^ (k.HasBuf ? 0x200u : 0u);
                    return std::hash<uint64_t>{}(h);
                }
            };
            std::unordered_set<AccessKey, AccessKeyHash> seenAccesses;
            auto pushUniqueAccess = [&](const RHIResourceAccess& acc) {
                const auto h = acc.Resource.GetHandle();
                const AccessKey key{
                    h.Slot, h.Generation,
                    static_cast<uint32_t>(acc.Access),
                    static_cast<uint32_t>(acc.Layout),
                    acc.Texture != nullptr,
                    acc.Buffer != nullptr
                };
                if (seenAccesses.insert(key).second) {
                    gen.CachedAccesses.push_back({
                        acc.Resource.m_Generation,
                        h,
                        acc.Texture,
                        acc.Buffer,
                        acc.Access,
                        acc.Layout
                    });
                    if (acc.Buffer &&
                        std::find(gen.CachedAccessBuffers.begin(), gen.CachedAccessBuffers.end(), acc.Buffer) == gen.CachedAccessBuffers.end()) {
                        gen.CachedAccessBuffers.push_back(acc.Buffer);
                    }
                }
            };
            std::unordered_set<RHIResourceGeneration*> visited;
            std::unordered_set<const void*> seenTextures;
            std::unordered_set<const void*> seenBuffers;
            std::vector<RHIResourceLease> stack;
            stack.reserve(16);
            stack.push_back(root);
            while (!stack.empty()) {
                RHIResourceLease cur = std::move(stack.back());
                stack.pop_back();
                if (!cur.IsLive() || cur.GetHandle().Epoch != ownerEpoch) {
                    gen.CachedAccesses.clear();
                    gen.CachedTextures.clear();
                    gen.CachedBuffers.clear();
                    gen.CachedAccessBuffers.clear();
                    gen.CachedUniqueDeps.clear();
                    gen.CachedAllDepsLive = false;
                    gen.CachedTypedValid = false;
                    gen.CachedManagedComplete = false;
                    gen.CachedMutationSeq = seq;
                    gen.AccessCacheValid = true;
                    return false;
                }
                auto* g = cur.m_Generation.get();
                if (!visited.insert(g).second) continue;
                if (g != &gen) {
                    gen.CachedUniqueDeps.push_back(cur.m_Generation);
                }
                if (g->ViewAccess) pushUniqueAccess(*g->ViewAccess);
                if (g->NativeTexture || g->NativeBuffer) {
                    pushUniqueAccess({cur, g->NativeTexture, g->NativeBuffer});
                }
                for (const auto& [slot, accesses] : g->RangeAccesses) {
                    for (const auto& acc : accesses) pushUniqueAccess(acc);
                }
                if (g->State.Texture && g->NativeTexture) {
                    if (seenTextures.insert(g->NativeTexture).second) {
                        gen.CachedTextures.push_back(g->NativeTexture);
                    }
                } else if (g->State.Defined && !g->State.Texture && g->NativeBuffer) {
                    if (seenBuffers.insert(g->NativeBuffer).second) {
                        gen.CachedBuffers.push_back(g->NativeBuffer);
                    }
                }
                for (const auto& dep : g->Dependencies) stack.push_back(dep);
                for (const auto& [rkey, deps] : g->Ranges) {
                    for (const auto& dep : deps) stack.push_back(dep);
                }
            }
            bool typed = gen.Kind == RHIResourceKind::Texture || gen.Kind == RHIResourceKind::Buffer ||
                gen.Kind == RHIResourceKind::Sampler || gen.Kind == RHIResourceKind::Layout ||
                gen.Kind == RHIResourceKind::Pool || gen.Kind == RHIResourceKind::Pipeline ||
                gen.Kind == RHIResourceKind::Streamer ||
                (gen.Kind == RHIResourceKind::DescriptorSet && gen.ManagedDescriptorSet) ||
                (gen.Kind == RHIResourceKind::View && gen.ViewAccess.has_value());
            if (typed && !(gen.NativeTexture || gen.NativeBuffer)) {
                auto packHandle = [](RHIResourceHandle h) -> uint64_t {
                    return (static_cast<uint64_t>(h.Slot) << 32) | static_cast<uint64_t>(h.Generation);
                };
                std::unordered_set<uint64_t> annotated;
                annotated.reserve(gen.CachedAccesses.size());
                for (const auto& cand : gen.CachedAccesses) {
                    if (cand.Access != nri::AccessBits::NONE || cand.Layout != nri::Layout::UNDEFINED) {
                        annotated.insert(packHandle(cand.Handle));
                    }
                }
                for (const auto& input : gen.CachedAccesses) {
                    if (input.Texture || input.Buffer) {
                        if ((gen.Kind != RHIResourceKind::DescriptorSet && gen.Kind != RHIResourceKind::View) ||
                            !annotated.contains(packHandle(input.Handle))) {
                            typed = false;
                            break;
                        }
                    }
                }
            }
            bool managedOk = true;
            if (gen.Kind == RHIResourceKind::DescriptorSet && gen.ManagedDescriptorSet) {
                for (uint32_t range = 0; range < gen.DescriptorRanges.size() && managedOk; ++range) {
                    const uint32_t cnt = gen.DescriptorRanges[range].second;
                    for (uint32_t slot = 0; slot < cnt; ++slot) {
                        const uint64_t key = (static_cast<uint64_t>(range) << 32) | slot;
                        const auto found = gen.Ranges.find(key);
                        if (found == gen.Ranges.end() || found->second.empty() ||
                            !found->second.front().IsLive() || !gen.RangeAccesses.contains(key)) {
                            managedOk = false;
                            break;
                        }
                    }
                }
            }
            gen.CachedTypedValid = typed;
            gen.CachedManagedComplete = managedOk;
            gen.CachedAllDepsLive = true;
            gen.CachedMutationSeq = seq;
            gen.AccessCacheValid = true;
            return true;
        }
        bool AppendFlat(const RHIResourceLease& lease) {
            if (!lease.IsLive() || (Epoch && Epoch != lease.GetHandle().Epoch)) return false;
            auto* generation = lease.m_Generation.get();
            if (generation == Excluded) return false;
            if (!Unique.insert(generation).second) return true;
            Epoch = lease.GetHandle().Epoch;
            Resources.push_back(lease);
            generation->Pins.fetch_add(1);
            return true;
        }
        bool Append(const RHIResourceLease& lease) {
            if (!lease.IsLive() || (Epoch && Epoch != lease.GetHandle().Epoch)) return false;
            auto* generation = lease.m_Generation.get();
            if (generation == Excluded) return false;
            if (!Unique.insert(generation).second) return true;
            Epoch = lease.GetHandle().Epoch;
            Resources.push_back(lease);
            generation->Pins.fetch_add(1);
            if (generation->AccessCacheValid && generation->CachedAllDepsLive && generation->Owner &&
                generation->CachedMutationSeq == generation->Owner->AccessCacheMutationSeq.load(std::memory_order_acquire)) {
                for (const auto& weakDep : generation->CachedUniqueDeps) {
                    auto depGen = weakDep.lock();
                    if (!depGen || !depGen->Live || !depGen->Owner || !depGen->Owner->Live || depGen->Handle.Epoch != Epoch) return false;
                    auto* dg = depGen.get();
                    if (dg == Excluded) return false;
                    if (Unique.insert(dg).second) {
                        Resources.push_back(RHIResourceLease(std::move(depGen)));
                        dg->Pins.fetch_add(1);
                    }
                }
                return true;
            }
            for (const auto& dependency : generation->Dependencies) if (!Append(dependency)) return false;
            for (const auto& [range, dependencies] : generation->Ranges)
                for (const auto& dependency : dependencies) if (!Append(dependency)) return false;
            return true;
        }
    };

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
    bool RHIResourceService::IsOwnerThread() const { return m_Owner && m_Owner->Live && m_Owner->Thread == std::this_thread::get_id(); }

    RHIResourceLease RHIResourceService::Publish(RHIResourceKind kind, std::string name,
        std::initializer_list<const void*> aliases, std::function<void()> cleanup, std::vector<RHIResourceLease> dependencies) {
        auto owner = m_Owner;
        if (!owner || !owner->Live || owner->Thread != std::this_thread::get_id()) return {};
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
        if (kind == RHIResourceKind::Buffer && aliases.size())
            generation->NativeBuffer = static_cast<nri::Buffer*>(const_cast<void*>(*aliases.begin()));
        generation->Cleanup = std::move(cleanup); generation->Dependencies = std::move(dependencies);
        slot.Value = generation;
        for (auto alias : aliases) if (alias) owner->Aliases[alias] = generation;
        return RHIResourceLease(std::move(generation));
    }
    RHIResourceLease RHIResourceService::Acquire(RHIResourceHandle handle) const {
        auto owner = m_Owner;
        if (!owner || !owner->Live || handle.Epoch != owner->Epoch || handle.Slot >= owner->Slots.size() ||
            owner->Thread != std::this_thread::get_id()) return {};
        const auto& slot = owner->Slots[handle.Slot];
        if (slot.Generation != handle.Generation) return {};
        RHIResourceLease lease(slot.Value.lock());
        return lease.IsLive() ? lease : RHIResourceLease{};
    }
    RHIResourceLease RHIResourceService::AcquireNative(const void* alias) const {
        auto owner = m_Owner;
        if (!alias || !owner || !owner->Live || owner->Thread != std::this_thread::get_id()) return {};
        const auto it = owner->Aliases.find(alias);
        if (it == owner->Aliases.end()) return {};
        RHIResourceLease lease(it->second.lock());
        return lease.IsLive() ? lease : RHIResourceLease{};
    }
    void RHIResourceService::AddAlias(const RHIResourceLease& lease, const void* alias) {
        auto existing = AcquireNative(alias);
        if (existing.IsLive() && existing.GetHandle() != lease.GetHandle()) return;
        if (alias && lease.IsLive() && lease.GetHandle().Epoch == GetEpoch() && m_Owner->Thread == std::this_thread::get_id())
            m_Owner->Aliases[alias] = lease.m_Generation;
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
        if (!lease.IsLive() || lease.m_Generation->Kind != RHIResourceKind::Commands || IsInUse(lease) || lease.m_Generation->AccessValidator ||
            lease.m_Generation->Recording != RHIResourceGeneration::CommandState::Empty) return false;
        lease.m_Generation->Recording = RHIResourceGeneration::CommandState::Recording;
        return true;
    }
    bool RHIResourceService::EndRecording(const void* commands, bool executable) {
        auto lease = AcquireNative(commands);
        if (!lease.IsLive() || lease.m_Generation->Kind != RHIResourceKind::Commands) return false;
        executable = executable && !lease.m_Generation->AccessValidator && !lease.m_Generation->InRendering && lease.m_Generation->Recording == RHIResourceGeneration::CommandState::Recording;
        lease.m_Generation->Recording = executable ? RHIResourceGeneration::CommandState::Executable : RHIResourceGeneration::CommandState::Abandoned;
        return executable;
    }
    bool RHIResourceService::IsRecording(const void* commands) const {
        auto lease = AcquireNative(commands);
        return lease.IsLive() && lease.m_Generation->Kind == RHIResourceKind::Commands &&
            lease.m_Generation->Recording == RHIResourceGeneration::CommandState::Recording;
    }
    bool RHIResourceService::SetRendering(const void* commands, bool rendering) {
        auto command = AcquireNative(commands);
        if (!IsRecording(commands) || command.m_Generation->InRendering == rendering) return false;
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
    bool RHIResourceService::RecordUse(const void* commands, const RHIResourceLease& resource) {
        auto lease = AcquireNative(commands);
        if (!lease.IsLive() || lease.m_Generation->Kind != RHIResourceKind::Commands ||
            lease.m_Generation->Recording != RHIResourceGeneration::CommandState::Recording) return false;
        if (!resource.IsLive()) { lease.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned; return false; }
        if (lease.GetHandle() == resource.GetHandle()) return false;
        auto& uses = lease.m_Generation->RecordedUses;
        const bool alreadyPinnedSole = uses.m_State && uses.m_State.use_count() == 1 &&
            uses.m_State->Unique.contains(resource.m_Generation.get());
        if (lease.m_Generation->AccessValidator) {
            if (!RHIRecordingState::EnsureAccessCache(resource)) {
                lease.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
                return false;
            }
            for (const auto& entry : resource.m_Generation->CachedAccesses) {
                auto depGen = entry.WeakGen.lock();
                if (!depGen || !depGen->Live || !depGen->Owner || !depGen->Owner->Live) {
                    lease.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
                    return false;
                }
                const RHIResourceAccess access{RHIResourceLease(std::move(depGen)), entry.Texture, entry.Buffer, entry.Access, entry.Layout};
                if (!lease.m_Generation->AccessValidator(access)) {
                    lease.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
                    return false;
                }
            }
        }
        if (alreadyPinnedSole) return true;
        if (!uses.m_State) { uses.m_State = std::make_shared<RHIRecordingState>(); uses.m_State->Excluded = lease.m_Generation.get(); }
        if (!AppendPin(uses, resource)) {
            uses.Reset();
            lease.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
            return false;
        }
        return true;
    }
    bool RHIResourceService::RecordNativeUse(const void* commands, const void* alias) {
        if (!IsOwnerThread()) return false;
        if (!alias) return true;
        auto command = AcquireNative(commands);
        if (!command) return !m_Owner || !m_Owner->Aliases.contains(commands);
        auto resource = AcquireNative(alias);
        if (!resource && m_Owner->Aliases.contains(alias)) {
            command.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
            return false;
        }
        if (command.m_Generation->AccessValidator && !resource) {
            command.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
            return false;
        }
        if (command.m_Generation->AccessValidator && resource) {
            auto& generation = *resource.m_Generation;
            bool typed = generation.Kind == RHIResourceKind::Texture || generation.Kind == RHIResourceKind::Buffer ||
                generation.Kind == RHIResourceKind::Sampler || generation.Kind == RHIResourceKind::Layout ||
                generation.Kind == RHIResourceKind::Pool || generation.Kind == RHIResourceKind::Pipeline ||
                generation.Kind == RHIResourceKind::Streamer ||
                (generation.Kind == RHIResourceKind::DescriptorSet && generation.ManagedDescriptorSet) ||
                (generation.Kind == RHIResourceKind::View && generation.ViewAccess.has_value());
            if (generation.NativeTexture || generation.NativeBuffer) {
                typed = typed && (alias == generation.NativeTexture || alias == generation.NativeBuffer || generation.Views.contains(alias));
            } else {
                if (!RHIRecordingState::EnsureAccessCache(resource)) {
                    command.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
                    return false;
                }
                typed = typed && generation.CachedTypedValid &&
                    (!generation.ManagedDescriptorSet || generation.CachedManagedComplete);
            }
            if (!typed) {
                command.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
                return false;
            }
        }
        if (resource && resource.m_Generation->Views.contains(alias)) {
            const auto [access, layout] = resource.m_Generation->Views.at(alias);
            if (!ValidateAccess(commands, alias, access, layout)) return false;
        }
        return !resource || RecordUse(commands, resource);
    }
    bool RHIResourceService::MarkDescriptorSet(const RHIResourceLease& lease, std::vector<std::pair<nri::DescriptorType,uint32_t>> ranges) {
        if (!IsOwnerThread() || !lease.IsLive() || lease.m_Generation->Kind!=RHIResourceKind::DescriptorSet) return false;
        lease.m_Generation->ManagedDescriptorSet=true;
        lease.m_Generation->DescriptorRanges=std::move(ranges);
        lease.m_Generation->AccessCacheValid=false;
        m_Owner->AccessCacheMutationSeq.fetch_add(1, std::memory_order_release);
        return true;
    }
    bool RHIResourceService::RecordDescriptorUse(const void* commands, const void* alias) {
        const auto resource=AcquireNative(alias);
        if (HasAccessValidator(commands) && (!resource.IsLive() ||
            (!resource.m_Generation->ViewAccess &&
                ((resource.m_Generation->Kind!=RHIResourceKind::Texture && resource.m_Generation->Kind!=RHIResourceKind::Buffer) ||
                !resource.m_Generation->Views.contains(alias))))) {
            EndRecording(commands,false); return false;
        }
        return RecordNativeUse(commands,alias);
    }
    bool RHIResourceService::RecordDescriptorSetUse(const void* commands, const void* alias) {
        const auto resource=AcquireNative(alias);
        if (HasAccessValidator(commands) && (!resource.IsLive() ||
            resource.m_Generation->Kind!=RHIResourceKind::DescriptorSet || !resource.m_Generation->ManagedDescriptorSet)) {
            EndRecording(commands,false); return false;
        }
        return RecordNativeUse(commands,alias);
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
            (access==nri::AccessBits::CONSTANT_BUFFER || access==nri::AccessBits::SHADER_RESOURCE || access==nri::AccessBits::SHADER_RESOURCE_STORAGE);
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
            outTextures.insert(outTextures.end(),
                               resource.m_Generation->CachedTextures.begin(),
                               resource.m_Generation->CachedTextures.end());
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
    void RHIResourceService::ClearAccessValidator(const void* commands, const void* owner) {
        auto command = AcquireNative(commands);
        if (command.IsLive() && command.m_Generation->ValidatorOwner == owner) {
            command.m_Generation->AccessValidator = {};
            command.m_Generation->ValidatorOwner = nullptr;
        }
    }
    bool RHIResourceService::HasAccessValidator(const void* commands) const {
        auto command = AcquireNative(commands);
        return command.IsLive() && bool(command.m_Generation->AccessValidator);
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
        std::unordered_set<const void*> unique;
        for (uint32_t i = 0; i < count; ++i) {
            if (!unique.insert(commands[i]).second) return false;
            if (!IsExecutable(commands[i])) return false;
            auto lease = AcquireNative(commands[i]);
            if (!AppendPin(pins, lease)) return false;
            const auto& uses = lease.m_Generation->RecordedUses;
            if (uses.m_State && !uses.m_State->Resources.empty()) {
                if (!pins.m_State) {
                    pins.m_State = std::make_shared<RHIRecordingState>();
                } else if (pins.m_State.use_count() > 1) {
                    auto replacement = std::make_shared<RHIRecordingState>();
                    replacement->Excluded = pins.m_State->Excluded;
                    for (const auto& prior : pins.m_State->Resources) {
                        if (!replacement->Append(prior)) return false;
                    }
                    pins.m_State = std::move(replacement);
                }
                for (const auto& resource : uses.m_State->Resources) {
                    if (!pins.m_State->AppendFlat(resource)) return false;
                }
            }
        }
        return true;
    }
    void RHIResourceService::MarkSubmitted(const void* const* commands, uint32_t count) {
        for (uint32_t i = 0; i < count; ++i) {
            auto lease = AcquireNative(commands[i]);
            if (lease.IsLive()) {
                lease.m_Generation->Recording = RHIResourceGeneration::CommandState::Submitted;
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
    bool RHIResourceService::ReplaceDescriptorRangeSpan(const RHIResourceLease& lease, uint32_t range, uint32_t baseSlot, std::span<const RHIResourceLease> resources, std::span<const void* const> aliases, bool (*nativeUpdate)(void*), void* userData) {
        if (resources.size() != aliases.size()) return false;
        if (!nativeUpdate) return false;
        if (!IsOwnerThread() || !lease.IsLive() || lease.GetHandle().Epoch != GetEpoch() ||
            lease.m_Generation->Kind != RHIResourceKind::DescriptorSet || IsInUse(lease)) return false;
        for (const auto& resource : resources) if (!resource.IsLive() || resource.GetHandle().Epoch != GetEpoch()) return false;
        if (resources.size() > UINT32_MAX - baseSlot) return false;
        if (!lease.m_Generation->ManagedDescriptorSet || range>=lease.m_Generation->DescriptorRanges.size()) return false;
        const auto [expected,count]=lease.m_Generation->DescriptorRanges[range];
        if (baseSlot>count || resources.size()>count-baseSlot) return false;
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
            const auto key = (static_cast<uint64_t>(range) << 32) | (baseSlot + i);
            const auto kind=resources[i].m_Generation->Kind;
            if (kind!=RHIResourceKind::Texture && kind!=RHIResourceKind::Buffer && kind!=RHIResourceKind::Sampler &&
                !(kind==RHIResourceKind::View && resources[i].m_Generation->ViewAccess)) return false;
            auto accesses = GetAccesses(resources[i]);
            const bool physical=std::any_of(accesses.begin(),accesses.end(),[](const auto& input){return input.Texture || input.Buffer;});
            if ((kind==RHIResourceKind::Sampler && physical) || (kind!=RHIResourceKind::Sampler && !physical)) return false;
            if (physical && !resources[i].m_Generation->ViewAccess &&
                (!(resources[i].m_Generation->NativeTexture || resources[i].m_Generation->NativeBuffer) ||
                    !resources[i].m_Generation->Views.contains(aliases[i]))) return false;
            bool compatible=false;
            if (expected==nri::DescriptorType::SAMPLER) compatible=kind==RHIResourceKind::Sampler && !physical;
            else if (resources[i].m_Generation->ViewAccess) {
                const auto& view=*resources[i].m_Generation->ViewAccess;
                compatible=expected==nri::DescriptorType::MUTABLE ||
                    (view.Texture && expected==nri::DescriptorType::TEXTURE) ||
                    (view.Buffer && expected==nri::DescriptorType::CONSTANT_BUFFER);
            }
            else if (physical) {
                const auto role=resources[i].m_Generation->Views.at(aliases[i]);
                if (expected==nri::DescriptorType::TEXTURE) compatible=kind==RHIResourceKind::Texture && role.second==nri::Layout::SHADER_RESOURCE;
                else if (expected==nri::DescriptorType::STORAGE_TEXTURE) compatible=kind==RHIResourceKind::Texture && role.second==nri::Layout::SHADER_RESOURCE_STORAGE;
                else if (expected==nri::DescriptorType::CONSTANT_BUFFER) compatible=kind==RHIResourceKind::Buffer && role.first==nri::AccessBits::CONSTANT_BUFFER;
                else if (expected==nri::DescriptorType::BUFFER || expected==nri::DescriptorType::STRUCTURED_BUFFER)
                    compatible=kind==RHIResourceKind::Buffer && role.first==nri::AccessBits::SHADER_RESOURCE;
                else if (expected==nri::DescriptorType::STORAGE_BUFFER || expected==nri::DescriptorType::STORAGE_STRUCTURED_BUFFER)
                    compatible=kind==RHIResourceKind::Buffer && role.first==nri::AccessBits::SHADER_RESOURCE_STORAGE;
                else if (expected==nri::DescriptorType::MUTABLE)
                    compatible=(kind==RHIResourceKind::Buffer) || role.second==nri::Layout::SHADER_RESOURCE || role.second==nri::Layout::SHADER_RESOURCE_STORAGE;
            }
            if (!compatible) return false;
            if (const auto view = resources[i].m_Generation->Views.find(aliases[i]); view != resources[i].m_Generation->Views.end())
                accesses.push_back({resources[i], resources[i].m_Generation->NativeTexture,
                    resources[i].m_Generation->NativeBuffer, view->second.first, view->second.second});
            pendingAccesses.emplace_back(key, std::move(accesses));
            pendingRanges.emplace_back(key, std::vector<RHIResourceLease>{resources[i]});
        }
        if (!nativeUpdate(userData)) return false;
        for (size_t idx = 0; idx < pendingRanges.size(); ++idx) {
            const uint64_t key = pendingRanges[idx].first;
            lease.m_Generation->Ranges[key] = std::move(pendingRanges[idx].second);
            lease.m_Generation->RangeAliases[key] = aliases[idx];
        }
        for (auto& [key, vals] : pendingAccesses) lease.m_Generation->RangeAccesses[key] = std::move(vals);
        lease.m_Generation->AccessCacheValid = false;
        lease.m_Generation->CachedAccesses.clear();
        lease.m_Generation->CachedAccessBuffers.clear();
        lease.m_Generation->CachedUniqueDeps.clear();
        return true;
    }
    void RHIResourceService::CollectAfterDrain() {
        auto owner = m_Owner;
        if (!owner || owner->Thread != std::this_thread::get_id()) return;
        for (;;) {
            std::vector<std::function<void()>> releases;
            { std::lock_guard lock(owner->Mutex); releases.swap(owner->Retired); }
            if (releases.empty()) break;
            for (auto& release : releases) release();
            // Destructors of captured dependencies may enqueue another batch.
        }
        for (auto it = owner->Aliases.begin(); it != owner->Aliases.end();)
            if (it->second.expired()) it = owner->Aliases.erase(it); else ++it;
        owner->NextFreeSlotHint = 0u;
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
        owner->Aliases.clear();
        auto destroy = std::move(owner->DestroyDevice);
        if (destroy) destroy();
    }
// Included by RHIResource.cpp: state lives in the same generation as its payload.
namespace {
    bool SameState(nri::AccessLayoutStage a, nri::AccessLayoutStage b) {
        return a.access == b.access && a.layout == b.layout && a.stages == b.stages;
    }
    bool SameState(nri::AccessStage a, nri::AccessStage b) { return a.access == b.access && a.stages == b.stages; }
    nri::StageBits MergeReadStages(nri::StageBits a, nri::StageBits b) {
        // ALL is NRI's zero-valued sentinel, not a normal bitmask member.
        return a == nri::StageBits::ALL || b == nri::StageBits::ALL ? nri::StageBits::ALL : static_cast<nri::StageBits>(a | b);
    }
    bool Writes(nri::AccessBits access) {
        constexpr auto writes = nri::AccessBits::COLOR_ATTACHMENT_WRITE | nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE |
            nri::AccessBits::SHADER_RESOURCE_STORAGE | nri::AccessBits::COPY_DESTINATION | nri::AccessBits::RESOLVE_DESTINATION |
            nri::AccessBits::HOST_WRITE | nri::AccessBits::SCRATCH_BUFFER;
        return access & writes;
    }
    bool TextureRange(const RHITrackedState& state, uint16_t mip, uint16_t mipNum, uint16_t layer, uint16_t layerNum,
                      nri::PlaneBits planes, std::vector<size_t>& indices) {
        if (!state.Defined || !state.Texture || mip >= state.Mips || layer >= state.Layers) return false;
        const uint32_t mips = mipNum == nri::REMAINING ? state.Mips - mip : mipNum;
        const uint32_t layers = layerNum == nri::REMAINING ? state.Layers - layer : layerNum;
        if (!mips || !layers || mips > state.Mips - mip || layers > state.Layers - layer) return false;
        uint8_t available = 0; for (auto plane : state.Planes) available |= static_cast<uint8_t>(plane);
        const auto requested = planes == nri::PlaneBits::ALL ? available : static_cast<uint8_t>(planes);
        if (!requested || (requested & ~available)) return false;
        for (size_t p = 0; p < state.Planes.size(); ++p) if (requested & static_cast<uint8_t>(state.Planes[p]))
            for (uint32_t l = layer; l < layer + layers; ++l)
                for (uint32_t m = mip; m < mip + mips; ++m)
                    indices.push_back((p * state.Layers + l) * state.Mips + m);
        return true;
    }
}

bool RHIResourceService::DefineTextureState(const RHIResourceLease& resource, uint16_t mips, uint16_t layers,
    nri::PlaneBits planes, nri::AccessLayoutStage initial) {
    if (!IsOwnerThread() || !resource.IsLive() || resource.GetHandle().Epoch != GetEpoch() || !mips || !layers ||
        resource.m_Generation->State.Defined || resource.m_Generation->Kind != RHIResourceKind::Texture) return false;
    RHITrackedState state; state.Texture = state.Defined = true; state.Mips = mips; state.Layers = layers;
    const auto mask = static_cast<uint8_t>(planes);
    if (!mask || mask & static_cast<uint8_t>(nri::PlaneBits::NONE)) return false;
    for (unsigned bit = 0; bit < 7; ++bit) if (mask & (1u << bit)) state.Planes.push_back(static_cast<nri::PlaneBits>(1u << bit));
    state.Textures.assign(static_cast<size_t>(mips) * layers * state.Planes.size(), initial);
    resource.m_Generation->State = std::move(state);
    resource.m_Generation->AccessCacheValid = false;
    m_Owner->AccessCacheMutationSeq.fetch_add(1, std::memory_order_release);
    return true;
}
bool RHIResourceService::DefineBufferState(const RHIResourceLease& resource, nri::AccessStage initial) {
    if (!IsOwnerThread() || !resource.IsLive() || resource.GetHandle().Epoch != GetEpoch() ||
        resource.m_Generation->State.Defined || resource.m_Generation->Kind != RHIResourceKind::Buffer) return false;
    auto& state = resource.m_Generation->State; state.Defined = true; state.Buffer = initial;
    state.HostAccess = static_cast<nri::AccessBits>(initial.access & (nri::AccessBits::HOST_READ | nri::AccessBits::HOST_WRITE));
    resource.m_Generation->AccessCacheValid = false;
    m_Owner->AccessCacheMutationSeq.fetch_add(1, std::memory_order_release);
    return true;
}
RHIResourceLease RHIResourceService::ImportTexture(nri::Texture* texture, const RHIResourceLease& owner,
    uint16_t mips, uint16_t layers, nri::PlaneBits planes, nri::AccessLayoutStage initial) {
    if (!texture || !owner.IsLive() || owner.GetHandle().Epoch != GetEpoch()) return {};
    auto imported = Publish(RHIResourceKind::Texture, "Imported texture", {texture}, {}, {owner});
    if (!DefineTextureState(imported, mips, layers, planes, initial)) return {};
    return imported;
}
RHIResourceLease RHIResourceService::ImportBuffer(nri::Buffer* buffer, const RHIResourceLease& owner, nri::AccessStage initial) {
    if (!buffer || !owner.IsLive() || owner.GetHandle().Epoch != GetEpoch()) return {};
    auto imported = Publish(RHIResourceKind::Buffer, "Imported buffer", {buffer}, {}, {owner});
    if (!DefineBufferState(imported, initial)) return {};
    return imported;
}
bool RHIResourceService::SetTextureState(const RHIResourceLease& resource, nri::AccessLayoutStage next,
    uint16_t mip, uint16_t mips, uint16_t layer, uint16_t layers, nri::PlaneBits planes) {
    if (!IsOwnerThread() || !resource.IsLive() || IsInUse(resource) || resource.GetHandle().Epoch != GetEpoch()) return false;
    auto& state = resource.m_Generation->State;
    std::vector<size_t> indices;
    if (!TextureRange(state, mip, mips, layer, layers, planes, indices)) return false;
    for (auto index : indices) state.Textures[index] = next;
    ++state.Version; return true;
}
bool RHIResourceService::SetBufferState(const RHIResourceLease& resource, nri::AccessStage next) {
    if (!IsOwnerThread() || !resource.IsLive() || IsInUse(resource) || resource.GetHandle().Epoch != GetEpoch()) return false;
    auto& state = resource.m_Generation->State;
    if (!state.Defined || state.Texture) return false;
    state.Buffer = next; ++state.Version; return true;
}
std::optional<nri::AccessLayoutStage> RHIResourceService::GetTextureState(RHIResourceHandle handle, uint16_t mip,
    uint16_t layer, nri::PlaneBits plane) const {
    auto resource = Acquire(handle); if (!resource.IsLive()) return {};
    const auto& state = resource.m_Generation->State;
    std::vector<size_t> indices;
    if (!TextureRange(state, mip, 1, layer, 1, plane, indices) || indices.empty()) return {};
    auto result = state.Textures[indices.front()];
    for (auto index : indices) if (!SameState(result, state.Textures[index])) return {};
    return result;
}
std::optional<nri::AccessStage> RHIResourceService::GetBufferState(RHIResourceHandle handle) const {
    auto resource = Acquire(handle);
    if (!resource.IsLive() || !resource.m_Generation->State.Defined || resource.m_Generation->State.Texture) return {};
    return resource.m_Generation->State.Buffer;
}
bool RHIResourceService::IsHostBackedBuffer(const RHIResourceLease& resource) const {
    if (!resource.IsLive() || !resource.m_Generation->State.Defined || resource.m_Generation->State.Texture) return false;
    return resource.m_Generation->State.HostAccess != nri::AccessBits::NONE;
}
bool RHIResourceService::BuildTextureBarriers(const void* commands, const nri::TextureBarrierDesc& request,
    std::vector<nri::TextureBarrierDesc>& barriers) {
    auto command = AcquireNative(commands), resource = AcquireNative(request.texture);
    if (!IsRecording(commands) || !resource.IsLive() || !resource.m_Generation->State.Defined || request.srcQueue || request.dstQueue) return false;
    if (!ValidateAccess(commands, request.texture, request.after.access, request.after.layout)) return false;
    auto* target = resource.m_Generation.get();
    if (target->State.Defined && target->State.Texture &&
        target->State.Mips == 1u && target->State.Layers == 1u &&
        target->State.Planes.size() == 1u && target->State.Textures.size() == 1u &&
        request.mipOffset == 0u && (request.mipNum == 1u || request.mipNum == nri::REMAINING) &&
        request.layerOffset == 0u && (request.layerNum == 1u || request.layerNum == nri::REMAINING)) {
        const uint8_t available = static_cast<uint8_t>(target->State.Planes[0]);
        const uint8_t requested = (request.planes == nri::PlaneBits::ALL)
            ? available
            : static_cast<uint8_t>(request.planes);
        if (!requested || (requested & ~available) != 0u) return false;
        auto& pending = command.m_Generation->PendingStates;
        auto found = pending.find(target);
        if (found == pending.end()) {
            found = pending.emplace(target, RHIPendingState{resource, target->State.Version, target->State}).first;
        }
        auto& state = found->second.State;
        auto& device = RHIDevice::Get();
        const bool currentDevice = device.IsNativeReady() && resource.GetHandle().Epoch == device.GetEpoch();
        const bool wholeVolume = currentDevice && device.GetBackend() == RHIType::Vulkan &&
            device.GetNRICore().GetTextureDesc(*request.texture).type == nri::TextureType::TEXTURE_3D;
        nri::AccessLayoutStage d3d12InitState{};
        bool canSplitD3D12Init = false;
        if (currentDevice && device.GetBackend() == RHIType::Direct3D12 &&
            request.after.layout != nri::Layout::UNDEFINED &&
            request.after.layout != nri::Layout::COPY_DESTINATION) {
            const auto& desc = device.GetNRICore().GetTextureDesc(*request.texture);
            if (desc.usage & nri::TextureUsageBits::COLOR_ATTACHMENT)
                d3d12InitState = {nri::AccessBits::COLOR_ATTACHMENT, nri::Layout::COLOR_ATTACHMENT, nri::StageBits::COLOR_ATTACHMENT};
            else if (desc.usage & nri::TextureUsageBits::DEPTH_STENCIL_ATTACHMENT)
                d3d12InitState = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT, nri::StageBits::DEPTH_STENCIL_ATTACHMENT};
            canSplitD3D12Init = (d3d12InitState.access != nri::AccessBits::NONE && request.after.layout != d3d12InitState.layout);
        }
        const auto before = state.Textures[0];
        auto after = request.after;
        const bool readOnly = before.layout == after.layout && !Writes(before.access) && !Writes(after.access) &&
            (after.access != nri::AccessBits::NONE || before.access == nri::AccessBits::NONE);
        if (readOnly && before.access != nri::AccessBits::NONE && after.access != nri::AccessBits::NONE) {
            after.access |= before.access;
            after.stages = MergeReadStages(after.stages, before.stages);
        }
        const bool barrierNeeded = !readOnly && (!SameState(before, after) || Writes(before.access) || Writes(after.access));
        if (barrierNeeded) {
            if (command.m_Generation->InRendering) return false;
            auto barrier = request;
            barrier.before = before;
            barrier.after = after;
            barrier.mipOffset = 0u;
            barrier.mipNum = 1u;
            barrier.layerOffset = 0u;
            barrier.layerNum = wholeVolume ? nri::REMAINING : 1u;
            barrier.planes = state.Planes[0];
            if (canSplitD3D12Init && before.layout == nri::Layout::UNDEFINED) {
                auto initialize = barrier;
                initialize.after = d3d12InitState;
                barriers.push_back(initialize);
                barrier.before = d3d12InitState;
            }
            barriers.push_back(barrier);
        }
        const bool changed = barrierNeeded || !SameState(before, after);
        state.Textures[0] = after;
        if (changed) ++state.Version;
        return true;
    }
    std::vector<size_t> indices;
    if (!TextureRange(target->State, request.mipOffset, request.mipNum, request.layerOffset, request.layerNum, request.planes, indices)) return false;
    auto& pending = command.m_Generation->PendingStates;
    auto found = pending.find(target);
    if (found == pending.end()) found = pending.emplace(target, RHIPendingState{resource, target->State.Version, target->State}).first;
    auto& state = found->second.State;
    auto& device = RHIDevice::Get();
    const bool currentDevice = device.IsNativeReady() && resource.GetHandle().Epoch == device.GetEpoch();
    // Vulkan expands the remaining layers to include all depth slices of a 3D image.
    const bool wholeVolume = currentDevice && device.GetBackend() == RHIType::Vulkan &&
        device.GetNRICore().GetTextureDesc(*request.texture).type == nri::TextureType::TEXTURE_3D;
    bool changed = false;
    std::vector<nri::TextureBarrierDesc> initBarriers;
    std::vector<nri::TextureBarrierDesc> mainBarriers;
    initBarriers.reserve(indices.size());
    mainBarriers.reserve(indices.size());

    nri::AccessLayoutStage d3d12InitState{};
    bool canSplitD3D12Init = false;
    if (currentDevice && device.GetBackend() == RHIType::Direct3D12 &&
        request.after.layout != nri::Layout::UNDEFINED &&
        request.after.layout != nri::Layout::COPY_DESTINATION) {
        const auto& desc = device.GetNRICore().GetTextureDesc(*request.texture);
        if (desc.usage & nri::TextureUsageBits::COLOR_ATTACHMENT)
            d3d12InitState = {nri::AccessBits::COLOR_ATTACHMENT, nri::Layout::COLOR_ATTACHMENT, nri::StageBits::COLOR_ATTACHMENT};
        else if (desc.usage & nri::TextureUsageBits::DEPTH_STENCIL_ATTACHMENT)
            d3d12InitState = {nri::AccessBits::DEPTH_STENCIL_ATTACHMENT_WRITE, nri::Layout::DEPTH_STENCIL_ATTACHMENT, nri::StageBits::DEPTH_STENCIL_ATTACHMENT};
        canSplitD3D12Init = (d3d12InitState.access != nri::AccessBits::NONE && request.after.layout != d3d12InitState.layout);
    }

    for (auto index : indices) {
        const auto before = state.Textures[index];
        auto after = request.after;
        const bool readOnly = before.layout == after.layout && !Writes(before.access) && !Writes(after.access) &&
            (after.access != nri::AccessBits::NONE || before.access == nri::AccessBits::NONE);
        if (readOnly && before.access != nri::AccessBits::NONE && after.access != nri::AccessBits::NONE) {
            after.access |= before.access; after.stages = MergeReadStages(after.stages, before.stages);
        }
        const bool barrierNeeded = !readOnly && (!SameState(before, after) || Writes(before.access) || Writes(after.access));
        if (barrierNeeded) {
            if (command.m_Generation->InRendering) return false;
            changed = true;
            auto barrier = request;
            barrier.before = before;
            barrier.after = after;
            barrier.mipOffset = static_cast<uint16_t>(index % state.Mips);
            barrier.mipNum = 1;
            barrier.layerOffset = static_cast<uint16_t>((index / state.Mips) % state.Layers);
            barrier.layerNum = wholeVolume ? nri::REMAINING : 1;
            barrier.planes = state.Planes[index / (static_cast<size_t>(state.Mips) * state.Layers)];
            if (canSplitD3D12Init && before.layout == nri::Layout::UNDEFINED) {
                auto initialize = barrier;
                initialize.after = d3d12InitState;
                initBarriers.push_back(initialize);
                barrier.before = d3d12InitState;
            }
            mainBarriers.push_back(barrier);
        }
        changed = changed || !SameState(before, after);
        state.Textures[index] = after;
    }

    auto coalesceAndAppend = [&](std::vector<nri::TextureBarrierDesc>& src) {
        if (src.empty()) return;
        auto sameTransition = [](const nri::TextureBarrierDesc& a, const nri::TextureBarrierDesc& b) {
            return a.planes == b.planes &&
                   SameState(a.before, b.before) &&
                   SameState(a.after, b.after) &&
                   a.srcQueue == b.srcQueue && a.dstQueue == b.dstQueue;
        };
        // First merge contiguous mips per (plane, layer).
        std::vector<nri::TextureBarrierDesc> mipMerged;
        mipMerged.reserve(src.size());
        for (const auto& b : src) {
            if (!mipMerged.empty()) {
                auto& prev = mipMerged.back();
                if (sameTransition(prev, b) &&
                    prev.layerOffset == b.layerOffset && prev.layerNum == b.layerNum &&
                    static_cast<uint32_t>(prev.mipOffset) + prev.mipNum == b.mipOffset) {
                    prev.mipNum = static_cast<uint16_t>(prev.mipNum + b.mipNum);
                    continue;
                }
            }
            mipMerged.push_back(b);
        }
        // Then merge contiguous layers with identical (plane, mip span, before, after).
        std::vector<nri::TextureBarrierDesc> layerMerged;
        layerMerged.reserve(mipMerged.size());
        for (const auto& b : mipMerged) {
            if (!layerMerged.empty() && !wholeVolume) {
                auto& prev = layerMerged.back();
                if (sameTransition(prev, b) &&
                    prev.mipOffset == b.mipOffset && prev.mipNum == b.mipNum &&
                    prev.layerNum != nri::REMAINING && b.layerNum != nri::REMAINING &&
                    static_cast<uint32_t>(prev.layerOffset) + prev.layerNum == b.layerOffset) {
                    prev.layerNum = static_cast<uint16_t>(prev.layerNum + b.layerNum);
                    continue;
                }
            }
            layerMerged.push_back(b);
        }
        // Also merge identical plane transitions when mip/layer spans match and planes differ.
        std::vector<nri::TextureBarrierDesc> planeMerged;
        planeMerged.reserve(layerMerged.size());
        for (const auto& b : layerMerged) {
            auto found = std::find_if(planeMerged.begin(), planeMerged.end(), [&](const nri::TextureBarrierDesc& prev) {
                return SameState(prev.before, b.before) && SameState(prev.after, b.after) &&
                       prev.srcQueue == b.srcQueue && prev.dstQueue == b.dstQueue &&
                       prev.mipOffset == b.mipOffset && prev.mipNum == b.mipNum &&
                       prev.layerOffset == b.layerOffset && prev.layerNum == b.layerNum;
            });
            if (found != planeMerged.end()) {
                found->planes = static_cast<nri::PlaneBits>(static_cast<uint8_t>(found->planes) | static_cast<uint8_t>(b.planes));
            } else {
                planeMerged.push_back(b);
            }
        }
        barriers.insert(barriers.end(), planeMerged.begin(), planeMerged.end());
    };

    coalesceAndAppend(initBarriers);
    coalesceAndAppend(mainBarriers);
    if (changed) ++state.Version;
    return true;
}
bool RHIResourceService::NeedsGraphicsQueueTransition(const void* commands, nri::Texture* texture,
    uint16_t mipOffset, uint16_t mipNum, uint16_t layerOffset, uint16_t layerNum,
    nri::PlaneBits planes, nri::Layout targetLayout) const {
    if (!texture) return false;
    auto command = AcquireNative(commands);
    auto resource = AcquireNative(texture);
    if (!command.IsLive() || !resource.IsLive() || !resource.m_Generation->State.Defined) return false;
    auto* target = resource.m_Generation.get();
    const RHITrackedState* statePtr = &target->State;
    if (const auto found = command.m_Generation->PendingStates.find(target);
        found != command.m_Generation->PendingStates.end()) {
        statePtr = &found->second.State;
    }
    std::vector<size_t> indices;
    if (!TextureRange(*statePtr, mipOffset, mipNum, layerOffset, layerNum, planes, indices)) return false;

    auto& device = RHIDevice::Get();
    const bool currentDevice = device.IsNativeReady() && resource.GetHandle().Epoch == device.GetEpoch();
    bool d3d12NeedsInitOnGraphics = false;
    if (currentDevice && device.GetBackend() == RHIType::Direct3D12 &&
        targetLayout != nri::Layout::UNDEFINED && targetLayout != nri::Layout::COPY_DESTINATION) {
        const auto& desc = device.GetNRICore().GetTextureDesc(*texture);
        if (desc.usage & (nri::TextureUsageBits::COLOR_ATTACHMENT | nri::TextureUsageBits::DEPTH_STENCIL_ATTACHMENT)) {
            if (desc.usage & nri::TextureUsageBits::COLOR_ATTACHMENT) {
                d3d12NeedsInitOnGraphics = (targetLayout != nri::Layout::COLOR_ATTACHMENT);
            } else {
                d3d12NeedsInitOnGraphics = (targetLayout != nri::Layout::DEPTH_STENCIL_ATTACHMENT);
            }
        }
    }

    auto isGraphicsOnlyLayout = [](nri::Layout l) {
        switch (l) {
            case nri::Layout::COLOR_ATTACHMENT:
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT:
            case nri::Layout::DEPTH_READONLY_STENCIL_ATTACHMENT:
            case nri::Layout::DEPTH_ATTACHMENT_STENCIL_READONLY:
            case nri::Layout::DEPTH_STENCIL_READONLY:
            case nri::Layout::SHADING_RATE_ATTACHMENT:
            case nri::Layout::INPUT_ATTACHMENT:
            case nri::Layout::RESOLVE_SOURCE:
            case nri::Layout::RESOLVE_DESTINATION:
            case nri::Layout::PRESENT:
                return true;
            default:
                return false;
        }
    };

    for (size_t idx : indices) {
        const auto beforeLayout = statePtr->Textures[idx].layout;
        if (beforeLayout == targetLayout) continue;
        if (isGraphicsOnlyLayout(beforeLayout)) return true;
        if (d3d12NeedsInitOnGraphics && beforeLayout == nri::Layout::UNDEFINED) return true;
    }
    return false;
}
bool RHIResourceService::BuildBufferBarrier(const void* commands, const nri::BufferBarrierDesc& request,
    std::vector<nri::BufferBarrierDesc>& barriers) {
    auto command = AcquireNative(commands), resource = AcquireNative(request.buffer);
    if (!IsRecording(commands) || !resource.IsLive() || !resource.m_Generation->State.Defined || resource.m_Generation->State.Texture) return false;
    if (!ValidateAccess(commands, request.buffer, request.after.access)) return false;
    auto* target = resource.m_Generation.get();
    auto& pending = command.m_Generation->PendingStates;
    auto found = pending.find(target);
    if (found == pending.end()) found = pending.emplace(target, RHIPendingState{resource, target->State.Version, target->State}).first;
    auto& state = found->second.State;
    auto after = request.after;
    const bool hostBefore = state.Buffer.access & (nri::AccessBits::HOST_WRITE | nri::AccessBits::HOST_READ);
    if (after.access & (nri::AccessBits::HOST_WRITE | nri::AccessBits::HOST_READ)) return false;
    const bool reads = !hostBefore && !Writes(state.Buffer.access) && !Writes(after.access) &&
        (after.access != nri::AccessBits::NONE || state.Buffer.access == nri::AccessBits::NONE);
    if (reads && state.Buffer.access != nri::AccessBits::NONE && after.access != nri::AccessBits::NONE) {
        after.access |= state.Buffer.access; after.stages = MergeReadStages(after.stages, state.Buffer.stages);
    }
    const auto& device = RHIDevice::Get();
    const bool fixedHost = device.IsNativeReady() && resource.GetHandle().Epoch == device.GetEpoch() &&
        device.GetBackend() == RHIType::Direct3D12 && state.HostAccess != nri::AccessBits::NONE;
    if (fixedHost && ((state.HostAccess == nri::AccessBits::HOST_READ && after.access != nri::AccessBits::COPY_DESTINATION && after.access != nri::AccessBits::NONE) ||
        (state.HostAccess == nri::AccessBits::HOST_WRITE && Writes(after.access)))) return false;
    if (fixedHost && Writes(after.access) && command.m_Generation->InRendering) return false;
    const bool barrierNeeded = !fixedHost && !reads && !hostBefore && (!SameState(state.Buffer, after) || Writes(after.access));
    if (barrierNeeded) {
        if (command.m_Generation->InRendering) return false;
        auto barrier = request; barrier.before = state.Buffer; barrier.after = after; barriers.push_back(barrier);
    }
    if (!SameState(state.Buffer, after) || barrierNeeded) {
        ++state.Version;
    }
    // Host access is completed/flushed before submission. Pinned NRI forbids
    // HOST access masks in buffer barriers; the submission provides visibility.
    state.Buffer = after;
    return true;
}
bool RHIResourceService::ValidateBufferReadyForAccess(const void* commands, const void* bufferAlias, nri::AccessBits requiredAccess) {
    auto command = AcquireNative(commands);
    auto resource = AcquireNative(bufferAlias);
    if (!IsRecording(commands) || !HasAccessValidator(commands) || !resource.IsLive() ||
        !resource.m_Generation->State.Defined || resource.m_Generation->State.Texture) {
        EndRecording(commands, false);
        return false;
    }
    if (!ValidateAccess(commands, bufferAlias, requiredAccess)) {
        return false;
    }
    auto* target = resource.m_Generation.get();
    const auto& pending = command.m_Generation->PendingStates;
    const auto found = pending.find(target);
    const nri::AccessStage current = (found != pending.end()) ? found->second.State.Buffer : target->State.Buffer;
    const bool ok = (static_cast<uint32_t>(current.access) & static_cast<uint32_t>(requiredAccess)) ==
                    static_cast<uint32_t>(requiredAccess) &&
                    (Writes(requiredAccess) || !Writes(current.access));
    if (!ok) {
        EndRecording(commands, false);
        return false;
    }
    return true;
}
std::shared_ptr<RHIStateSubmission> RHIResourceService::PrepareSubmissionStates(const void* const* commands, uint32_t count) const {
    if (!IsOwnerThread()) return {};
    auto result = std::make_shared<RHIStateSubmission>();
    std::unordered_map<RHIResourceGeneration*, size_t> predicted;
    for (uint32_t i = 0; i < count; ++i) {
        auto command = AcquireNative(commands[i]); if (!command.IsLive()) return {};
        for (const auto& [target, pending] : command.m_Generation->PendingStates) {
            auto it = predicted.find(target);
            const auto version = it == predicted.end() ? target->State.Version : result->Published[it->second].State.Version;
            if (!pending.Resource.IsLive() || pending.BaseVersion != version) return {};
            if (it == predicted.end()) { predicted[target] = result->Published.size(); result->Published.push_back(pending); }
            else result->Published[it->second] = pending;
        }
    }
    return result;
}
void RHIResourceService::CommitSubmissionStates(const std::shared_ptr<RHIStateSubmission>& submission) {
    if (!submission || !IsOwnerThread()) return;
    for (auto& pending : submission->Published) pending.Resource.m_Generation->State = std::move(pending.State);
}
std::vector<nri::Texture*> RHIResourceService::GetPinnedTextures(const RHIRecordingLease& pins) const {
    std::vector<nri::Texture*> textures;
    if (!IsOwnerThread() || pins.Empty()) return textures;
    // Texture aliases include views. The native texture is the first published
    // alias, retained explicitly in generation metadata below.
    for (const auto& resource : pins.m_State->Resources)
        if (resource.IsLive() && resource.m_Generation->State.Texture && resource.m_Generation->NativeTexture)
            textures.push_back(resource.m_Generation->NativeTexture);
    return textures;
}
std::vector<nri::Buffer*> RHIResourceService::GetPinnedBuffers(const RHIRecordingLease& pins) const {
    std::vector<nri::Buffer*> buffers;
    if (!IsOwnerThread() || pins.Empty()) return buffers;
    for (const auto& resource : pins.m_State->Resources)
        if (resource.IsLive() && resource.m_Generation->State.Defined && !resource.m_Generation->State.Texture && resource.m_Generation->NativeBuffer)
            buffers.push_back(resource.m_Generation->NativeBuffer);
    return buffers;
}
nri::Texture* RHIResourceService::GetTextureForAlias(const void* alias) const {
    auto resource = AcquireNative(alias);
    return resource.IsLive() ? resource.m_Generation->NativeTexture : nullptr;
}
nri::Buffer* RHIResourceService::GetBufferForAlias(const void* alias) const {
    auto resource = AcquireNative(alias);
    return resource.IsLive() ? resource.m_Generation->NativeBuffer : nullptr;
}

    RHIResourceLease AcquireRHIResource(const void* native) { return RHIDevice::Get().GetResources().AcquireNative(native); }
}
