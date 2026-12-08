#pragma once
#include <Kite/RHI/RHIResource.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIFaultInjection.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace Kite::RHI {
    template<typename T, size_t InlineCap>
    struct SmallVec {
        std::array<T, InlineCap> Inline{};
        std::vector<T> Heap;
        size_t Count = 0u;
        bool UseHeap = false;

        SmallVec() = default;
        SmallVec(const SmallVec& o) : Heap(o.UseHeap ? o.Heap : std::vector<T>{}), Count(o.Count), UseHeap(o.UseHeap) {
            if (!UseHeap && Count > 0u) {
                std::copy_n(o.Inline.data(), Count, Inline.data());
            }
        }
        SmallVec(SmallVec&& o) noexcept : Heap(std::move(o.Heap)), Count(o.Count), UseHeap(o.UseHeap) {
            if (!UseHeap && Count > 0u) {
                std::copy_n(o.Inline.data(), Count, Inline.data());
            }
            o.Count = 0u;
            o.UseHeap = false;
        }
        SmallVec& operator=(const SmallVec& o) {
            if (this == &o) return *this;
            UseHeap = o.UseHeap;
            Count = o.Count;
            if (UseHeap) {
                Heap = o.Heap;
            } else {
                Heap.clear();
                if (Count > 0u) std::copy_n(o.Inline.data(), Count, Inline.data());
            }
            return *this;
        }
        SmallVec& operator=(SmallVec&& o) noexcept {
            if (this == &o) return *this;
            UseHeap = o.UseHeap;
            Count = o.Count;
            if (UseHeap) {
                Heap = std::move(o.Heap);
            } else {
                Heap.clear();
                if (Count > 0u) std::copy_n(o.Inline.data(), Count, Inline.data());
            }
            o.Count = 0u;
            o.UseHeap = false;
            return *this;
        }

        bool empty() const noexcept { return Count == 0u; }
        size_t size() const noexcept { return Count; }
        T* data() noexcept { return UseHeap ? Heap.data() : Inline.data(); }
        const T* data() const noexcept { return UseHeap ? Heap.data() : Inline.data(); }
        T* begin() noexcept { return data(); }
        const T* begin() const noexcept { return data(); }
        T* end() noexcept { return data() + Count; }
        const T* end() const noexcept { return data() + Count; }
        T& operator[](size_t i) noexcept { return data()[i]; }
        const T& operator[](size_t i) const noexcept { return data()[i]; }
        void clear() noexcept { Count = 0u; if (UseHeap) Heap.clear(); UseHeap = false; }
        void assign(size_t n, const T& v) {
            if (n <= InlineCap) {
                UseHeap = false;
                Heap.clear();
                Count = n;
                std::fill_n(Inline.data(), n, v);
            } else {
                UseHeap = true;
                Count = n;
                Heap.assign(n, v);
            }
        }
        void push_back(const T& v) {
            if (!UseHeap) {
                if (Count < InlineCap) {
                    Inline[Count++] = v;
                    return;
                }
                Heap.assign(Inline.data(), Inline.data() + Count);
                UseHeap = true;
            }
            Heap.push_back(v);
            ++Count;
        }
    };

    struct RHITrackedState {
        bool Texture = false, Defined = false;
        uint16_t Mips = 1, Layers = 1;
        SmallVec<nri::PlaneBits, 2> Planes;
        SmallVec<nri::AccessLayoutStage, 8> Textures;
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
        std::atomic<std::thread::id> Thread{std::this_thread::get_id()};
        std::function<void()> DestroyDevice;
        std::vector<Slot> Slots;
        std::unordered_map<const void*, std::weak_ptr<RHIResourceGeneration>> Aliases;
        const void* LastCmdAlias = nullptr;
        std::weak_ptr<RHIResourceGeneration> LastCmdGen;
        std::mutex Mutex;
        std::atomic<bool> HasRetired{false};
        std::atomic<bool> HasExpiredAliasKeys{false};
        uint32_t MinFreedSlotHint = UINT32_MAX;
        std::vector<const void*> ExpiredAliasKeys;
        std::vector<std::function<void()>> Retired;
        std::vector<std::function<void()>> BeforeClose;
        void Retire(std::function<void()> cleanup) {
            std::lock_guard lock(Mutex);
            Retired.push_back(std::move(cleanup));
            HasRetired.store(true, std::memory_order_release);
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
        const void* BoundDescriptorPool = nullptr;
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
        bool UniqueDepsCacheValid = false;
        bool CachedAllDepsLive = false;
        bool CachedTypedValid = false;
        bool CachedManagedComplete = false;
        uint64_t CachedMutationSeq = 0;
        std::vector<RHICachedAccessEntry> CachedAccesses;
        std::vector<nri::Texture*> CachedTextures;
        std::vector<nri::Buffer*> CachedBuffers;
        std::vector<nri::Buffer*> CachedAccessBuffers;
        std::vector<std::weak_ptr<RHIResourceGeneration>> CachedUniqueDeps;
        std::vector<const void*> RegisteredAliases;
        ~RHIResourceGeneration() {
            Retire();
            if (Owner && !RegisteredAliases.empty()) {
                std::lock_guard lock(Owner->Mutex);
                Owner->ExpiredAliasKeys.insert(Owner->ExpiredAliasKeys.end(),
                                               RegisteredAliases.begin(), RegisteredAliases.end());
                Owner->MinFreedSlotHint = (std::min)(Owner->MinFreedSlotHint, Handle.Slot);
                Owner->HasExpiredAliasKeys.store(true, std::memory_order_release);
            } else if (Owner) {
                std::lock_guard lock(Owner->Mutex);
                Owner->MinFreedSlotHint = (std::min)(Owner->MinFreedSlotHint, Handle.Slot);
                Owner->HasExpiredAliasKeys.store(true, std::memory_order_release);
            }
        }
        void Retire() {
            if (!Live.exchange(false)) return;
            AccessCacheValid = false;
            UniqueDepsCacheValid = false;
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
                    gen.UniqueDepsCacheValid = false;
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
                gen.Kind == RHIResourceKind::AccelerationStructure ||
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
            gen.UniqueDepsCacheValid = true;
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
            if (!generation->Ranges.empty()) {
                if (!generation->UniqueDepsCacheValid) {
                    generation->CachedUniqueDeps.clear();
                    std::unordered_set<RHIResourceGeneration*> visited;
                    visited.insert(generation);
                    std::vector<RHIResourceLease> dfsStack;
                    dfsStack.reserve(64);
                    for (const auto& dependency : generation->Dependencies) dfsStack.push_back(dependency);
                    for (const auto& [range, dependencies] : generation->Ranges) {
                        for (const auto& dependency : dependencies) dfsStack.push_back(dependency);
                    }
                    while (!dfsStack.empty()) {
                        RHIResourceLease cur = std::move(dfsStack.back());
                        dfsStack.pop_back();
                        if (!cur.IsLive() || cur.GetHandle().Epoch != Epoch) {
                            generation->CachedUniqueDeps.clear();
                            generation->UniqueDepsCacheValid = false;
                            return false;
                        }
                        auto* dg = cur.m_Generation.get();
                        if (!visited.insert(dg).second) continue;
                        generation->CachedUniqueDeps.push_back(cur.m_Generation);
                        for (const auto& dep : dg->Dependencies) dfsStack.push_back(dep);
                        for (const auto& [rkey, deps] : dg->Ranges) {
                            for (const auto& dep : deps) dfsStack.push_back(dep);
                        }
                    }
                    generation->UniqueDepsCacheValid = true;
                }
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
            return true;
        }
        static bool IsRecordingLease(const RHIResourceLease& command) {
            return command.IsLive() && command.m_Generation->Kind == RHIResourceKind::Commands &&
                command.m_Generation->Recording == RHIResourceGeneration::CommandState::Recording;
        }
        static bool HasValidatorLease(const RHIResourceLease& command) {
            return command.IsLive() && (command.m_Generation->ValidatorOwner != nullptr || bool(command.m_Generation->AccessValidator));
        }
        static void AbandonCommand(const RHIResourceLease& command) {
            if (command.IsLive() && command.m_Generation->Kind == RHIResourceKind::Commands) {
                command.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
            }
        }
        static bool ValidateAccessResolved(const RHIResourceLease& command, const RHIResourceLease& resource, nri::AccessBits access, nri::Layout layout) {
            if (!IsRecordingLease(command)) return false;
            if (!command.m_Generation->AccessValidator) return true;
            if (resource.IsLive() && command.m_Generation->AccessValidator({resource,
                resource.m_Generation->NativeTexture, resource.m_Generation->NativeBuffer, access, layout})) return true;
            command.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
            return false;
        }
        static bool RecordUseWithState(const RHIResourceService& svc, const RHIResourceLease& command,
                                       const RHIResourceLease& resource, std::shared_ptr<RHIRecordingState>& usesState) {
            if (!IsRecordingLease(command)) return false;
            if (!resource.IsLive()) { command.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned; return false; }
            if (command.GetHandle() == resource.GetHandle()) return false;
            auto& uses = command.m_Generation->RecordedUses;
            const bool alreadyPinnedSole = usesState && usesState.use_count() == 1 &&
                usesState->Unique.contains(resource.m_Generation.get());
            if (command.m_Generation->AccessValidator) {
                if (!EnsureAccessCache(resource)) {
                    command.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
                    return false;
                }
                for (const auto& entry : resource.m_Generation->CachedAccesses) {
                    auto depGen = entry.WeakGen.lock();
                    if (!depGen || !depGen->Live || !depGen->Owner || !depGen->Owner->Live) {
                        command.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
                        return false;
                    }
                    const RHIResourceAccess access{RHIResourceLease(std::move(depGen)), entry.Texture, entry.Buffer, entry.Access, entry.Layout};
                    if (!command.m_Generation->AccessValidator(access)) {
                        command.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
                        return false;
                    }
                }
            }
            if (alreadyPinnedSole) return true;
            if (!usesState) {
                usesState = std::make_shared<RHIRecordingState>();
                usesState->Excluded = command.m_Generation.get();
                usesState->Resources.reserve(128);
                usesState->Unique.reserve(128);
            }
            if (!svc.AppendPin(uses, resource)) {
                uses.Reset();
                command.m_Generation->Recording = RHIResourceGeneration::CommandState::Abandoned;
                return false;
            }
            return true;
        }
        static bool PrepareNativeUseResolved(RHIResourceOwner* owner,
                                             const RHIResourceLease& command, const void* commands,
                                             const RHIResourceLease& resource, const void* alias,
                                             bool& outNeedPin) {
            outNeedPin = false;
            if (!command) return !owner || !owner->Aliases.contains(commands);
            if (!resource && owner && owner->Aliases.contains(alias)) {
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
                    generation.Kind == RHIResourceKind::AccelerationStructure ||
                    generation.Kind == RHIResourceKind::Sampler || generation.Kind == RHIResourceKind::Layout ||
                    generation.Kind == RHIResourceKind::Pool || generation.Kind == RHIResourceKind::Pipeline ||
                    generation.Kind == RHIResourceKind::Streamer ||
                    (generation.Kind == RHIResourceKind::DescriptorSet && generation.ManagedDescriptorSet) ||
                    (generation.Kind == RHIResourceKind::View && generation.ViewAccess.has_value());
                if (generation.NativeTexture || generation.NativeBuffer) {
                    typed = typed && (alias == generation.NativeTexture || alias == generation.NativeBuffer || generation.Views.contains(alias));
                } else {
                    if (!EnsureAccessCache(resource)) {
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
            if (command.m_Generation->AccessValidator && resource && !resource.m_Generation->Views.empty()) {
                if (const auto viewIt = resource.m_Generation->Views.find(alias); viewIt != resource.m_Generation->Views.end()) {
                    if (!ValidateAccessResolved(command, resource, viewIt->second.first, viewIt->second.second)) return false;
                }
            }
            outNeedPin = static_cast<bool>(resource);
            return true;
        }
        static bool CheckDescriptorAlias(const RHIResourceLease& command, const RHIResourceLease& resource, const void* alias) {
            return !HasValidatorLease(command) || (resource.IsLive() &&
                (resource.m_Generation->ViewAccess ||
                 ((resource.m_Generation->Kind == RHIResourceKind::Texture ||
                   resource.m_Generation->Kind == RHIResourceKind::Buffer ||
                   resource.m_Generation->Kind == RHIResourceKind::AccelerationStructure) &&
                  resource.m_Generation->Views.contains(alias))));
        }
        static bool CheckDescriptorSetAlias(const RHIResourceLease& command, const RHIResourceLease& resource) {
            return !HasValidatorLease(command) || (resource.IsLive() &&
                resource.m_Generation->Kind == RHIResourceKind::DescriptorSet &&
                resource.m_Generation->ManagedDescriptorSet);
        }
        static bool IsPendingCommandsLive(const RHIResourceLease& command, const RHIResourceLease& resource) {
            return command.IsLive() && resource.IsLive();
        }
    };

} // namespace Kite::RHI
