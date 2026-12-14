#pragma once
#include <Kite/Export.hpp>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>
#include <optional>
#include <span>
#include <thread>
#include <NRI.h>

namespace Kite::RHI {
    // Authored identities never contain this device-specific identity.
    struct RHIResourceHandle {
        uint64_t Epoch = 0;
        uint32_t Slot = UINT32_MAX;
        uint32_t Generation = 0;
        bool operator==(const RHIResourceHandle&) const = default;
        explicit operator bool() const { return Epoch && Generation && Slot != UINT32_MAX; }
    };

    enum class RHIResourceKind : uint8_t {
        Memory, Surface, Streamer, Buffer, AccelerationStructure, Texture, Sampler, Layout, Pool, DescriptorSet, Pipeline, UIBackend, Commands, View
    };
    struct RHIResourceGeneration;
    struct RHIResourceOwner;
    struct RHIRecordingState;
    struct RHIStateSubmission;

    // A strong reference to one complete native generation, independent of its wrapper.
    class RHIResourceLease {
    public:
        RHIResourceLease() = default;
        KITE_API bool IsLive() const;
        explicit operator bool() const { return m_Generation != nullptr; }
        KITE_API RHIResourceHandle GetHandle() const;
        void Reset() { m_Generation.reset(); }
    private:
        friend class RHIResourceService;
        friend struct RHIRecordingState;
        explicit RHIResourceLease(std::shared_ptr<RHIResourceGeneration> generation) : m_Generation(std::move(generation)) {}
        std::shared_ptr<RHIResourceGeneration> m_Generation;
    };

    // Pins an immutable snapshot of transitive native dependencies. Copies share
    // one pin set, so it can move from a CPU draw list to a submitted batch.
    class RHIRecordingLease {
    public:
        bool IsLive() const;
        bool Empty() const;
        void Reset() { m_State.reset(); }
    private:
        friend class RHIResourceService;
        std::shared_ptr<RHIRecordingState> m_State;
    };

    // Exact-generation access metadata. Views carry their actual access/layout;
    // bare generations with NONE request membership/lifetime validation only.
    struct RHIResourceAccess {
        RHIResourceLease Resource;
        nri::Texture* Texture = nullptr;
        nri::Buffer* Buffer = nullptr;
        nri::AccessBits Access = nri::AccessBits::NONE;
        nri::Layout Layout = nri::Layout::UNDEFINED;
    };

    // Owner-thread publication/lookup; releasing a lease from another thread only
    // queues cleanup. Native destruction occurs on the render owner after a drain.
    class RHIResourceService {
    public:
        RHIResourceService() = default;
        KITE_API ~RHIResourceService();
        RHIResourceService(const RHIResourceService&) = delete;
        RHIResourceService& operator=(const RHIResourceService&) = delete;
        KITE_API bool Open(std::function<void()> destroyDevice);
        KITE_API uint64_t GetEpoch() const;
        KITE_API bool IsOwnerThread() const;
        KITE_API bool TransferOwnerThread(std::thread::id newOwner);
        KITE_API RHIResourceLease Publish(RHIResourceKind kind, std::string name,
            std::initializer_list<const void*> aliases, std::function<void()> cleanup,
            std::vector<RHIResourceLease> dependencies = {});
        KITE_API RHIResourceLease Acquire(RHIResourceHandle handle) const;
        // Migration adapter only: raw addresses cannot detect address reuse. New
        // persistent references must keep the handle/lease, not re-look up a pointer.
        KITE_API RHIResourceLease AcquireNative(const void* alias) const;
        KITE_API void AddAlias(const RHIResourceLease& lease, const void* alias);
        KITE_API void BeforeDeviceClose(std::function<void()> closeOwner);
        KITE_API void PrepareDeviceClose();
        KITE_API void DeferUntilDrain(std::function<void()> release);
        KITE_API std::function<void(std::function<void()>)> GetDeferredReleaser() const;
        KITE_API RHIRecordingLease Pin(const RHIResourceLease& resource) const;
        KITE_API bool AppendPin(RHIRecordingLease& pins, const RHIResourceLease& resource) const;
        KITE_API bool IsInUse(const RHIResourceLease& resource) const;
        KITE_API bool BeginRecording(const void* commands);
        KITE_API bool EndRecording(const void* commands, bool executable);
        KITE_API bool IsRecording(const void* commands) const;
        KITE_API bool IsRecording(const RHIResourceLease& commandLease) const;
        // Conservative alias activation: previous whole resource must be in
        // copy-read state; next is unused; neither is inside rendering.
        KITE_API bool CanAliasAfterCopySource(const void* commands, const RHIResourceLease& previous, const RHIResourceLease& next) const;
        // Generalized alias activation for transient HDR/storage/depth/buffer blocks:
        // previous must have recorded work in commands, next must remain uninitialized/unused
        // in Undefined/None state, and neither may run inside active rendering.
        KITE_API bool CanAliasAfterUse(const void* commands, const RHIResourceLease& previous, const RHIResourceLease& next) const;
        KITE_API bool HasPendingState(const void* commands, const RHIResourceLease& resource) const;
        KITE_API bool SetRendering(const void* commands, bool rendering);
        KITE_API bool IsExecutable(const void* commands) const;
        KITE_API bool IsExecutable(const RHIResourceLease& commandLease) const;
        KITE_API bool RecordUse(const void* commands, const RHIResourceLease& resource);
        KITE_API bool RecordUses(const void* commands, const RHIRecordingLease& resources);
        // Raw migration bindings may borrow external native objects; their owner
        // must retain them through completion. Managed aliases acquire a pin.
        KITE_API bool RecordNativeUse(const void* commands, const void* alias);
        KITE_API bool RecordDescriptorUse(const void* commands, const void* descriptor);
        KITE_API bool RecordDescriptorSetUse(const void* commands, const void* set);
        KITE_API bool RecordDescriptorPoolBind(const void* commands, const void* poolAlias, bool& outAlreadyBound);
        KITE_API bool IsDescriptorRangeUnchanged(const RHIResourceLease& setLease,
                                                 uint32_t range,
                                                 uint32_t baseSlot,
                                                 nri::Descriptor* const* descriptors,
                                                 uint32_t count) const;
        KITE_API void DefineViewAccess(const void* alias, nri::AccessBits access, nri::Layout layout = nri::Layout::UNDEFINED);
        // Own an independently created SRV with immutable access to one exact
        // backing generation. The cleanup and backing lease travel together.
        KITE_API RHIResourceLease PublishTextureSRV(std::string name, nri::Descriptor* descriptor,
            const RHIResourceLease& backing, std::function<void()> cleanup);
        KITE_API RHIResourceLease PublishBufferCBV(std::string name, nri::Descriptor* descriptor,
            const RHIResourceLease& backing, std::function<void()> cleanup);
        KITE_API std::vector<RHIResourceAccess> GetAccesses(const RHIResourceLease& resource) const;
        KITE_API std::span<nri::Buffer* const> GetCachedBuffers(const RHIResourceLease& resource) const;
        KITE_API bool HasLiveDependencies(const RHIResourceLease& resource) const;
        KITE_API bool CollectDescriptorReadTargets(const void* alias,
                                                   bool includeTextures,
                                                   std::vector<nri::Texture*>& outTextures,
                                                   std::vector<nri::Buffer*>& outBuffers) const;
        KITE_API bool SetAccessValidator(const void* commands, const void* owner,
            std::function<bool(const RHIResourceAccess&)> validator);
        KITE_API bool SetGraphScope(const void* commands, const void* owner);
        KITE_API void ClearAccessValidator(const void* commands, const void* owner);
        KITE_API bool HasAccessValidator(const void* commands) const;
        KITE_API bool ValidateAccess(const void* commands, const void* alias, nri::AccessBits access,
            nri::Layout layout = nri::Layout::UNDEFINED);
        KITE_API bool ValidateBufferReadyForAccess(const void* commands, const void* bufferAlias, nri::AccessBits requiredAccess);
        KITE_API bool SnapshotSubmission(const void* const* commands, uint32_t count, RHIRecordingLease& pins) const;
        KITE_API void MarkSubmitted(const void* const* commands, uint32_t count);
        KITE_API void AbandonRecording(const void* commands);
        KITE_API bool DefineTextureState(const RHIResourceLease& resource, uint16_t mipNum, uint16_t layerNum,
                                nri::PlaneBits planes, nri::AccessLayoutStage initial = {});
        KITE_API bool DefineBufferState(const RHIResourceLease& resource, nri::AccessStage initial = {});
        // Imported objects remain owned by the supplied generation. The importer
        // declares their actual queue state; this foundation supports graphics only.
        KITE_API RHIResourceLease ImportTexture(nri::Texture* texture, const RHIResourceLease& owner, uint16_t mips,
            uint16_t layers, nri::PlaneBits planes, nri::AccessLayoutStage initial);
        KITE_API RHIResourceLease ImportBuffer(nri::Buffer* buffer, const RHIResourceLease& owner, nri::AccessStage initial);
        KITE_API bool SetTextureState(const RHIResourceLease& resource, nri::AccessLayoutStage state,
                             uint16_t mipOffset = 0, uint16_t mipNum = nri::REMAINING,
                             uint16_t layerOffset = 0, uint16_t layerNum = nri::REMAINING, nri::PlaneBits planes = nri::PlaneBits::ALL);
        KITE_API bool SetBufferState(const RHIResourceLease& resource, nri::AccessStage state);
        KITE_API std::optional<nri::AccessLayoutStage> GetTextureState(RHIResourceHandle resource, uint16_t mip = 0,
                             uint16_t layer = 0, nri::PlaneBits plane = nri::PlaneBits::ALL) const;
        KITE_API std::optional<nri::AccessStage> GetBufferState(RHIResourceHandle resource) const;
        KITE_API bool IsHostBackedBuffer(const RHIResourceLease& resource) const;
        KITE_API bool IsAccelerationStructure(const RHIResourceLease& resource) const;
        KITE_API bool NeedsGraphicsQueueTransition(const void* commands, nri::Texture* texture,
                                                   uint16_t mipOffset, uint16_t mipNum,
                                                   uint16_t layerOffset, uint16_t layerNum,
                                                   nri::PlaneBits planes, nri::Layout targetLayout) const;
        KITE_API bool BuildTextureBarriers(const void* commands, const nri::TextureBarrierDesc& request, std::vector<nri::TextureBarrierDesc>& barriers);
        KITE_API bool BuildBufferBarrier(const void* commands, const nri::BufferBarrierDesc& request, std::vector<nri::BufferBarrierDesc>& barriers);
        KITE_API std::shared_ptr<RHIStateSubmission> PrepareSubmissionStates(const void* const* commands, uint32_t count) const;
        KITE_API void CommitSubmissionStates(const std::shared_ptr<RHIStateSubmission>& submission);
        KITE_API std::vector<nri::Texture*> GetPinnedTextures(const RHIRecordingLease& resources) const;
        KITE_API std::vector<nri::Buffer*> GetPinnedBuffers(const RHIRecordingLease& resources) const;
        KITE_API nri::Texture* GetTextureForAlias(const void* alias) const;
        KITE_API nri::Buffer* GetBufferForAlias(const void* alias) const;
        // Call only after checked queue completion (or confirmed device loss).
        KITE_API void CollectAfterDrain();
        KITE_API void CloseAfterDrain();
    private:
        friend class RHIDescriptorPool;
        KITE_API bool MarkDescriptorSet(const RHIResourceLease& lease,
            std::vector<std::pair<nri::DescriptorType, uint32_t>> ranges);
        KITE_API bool ReplaceDescriptorRange(const RHIResourceLease& lease, uint32_t range, uint32_t baseSlot,
            std::vector<RHIResourceLease> resources, const std::vector<const void*>& aliases,
            std::function<bool()> nativeUpdate);
        KITE_API bool ReplaceDescriptorRangeSpan(const RHIResourceLease& lease, uint32_t range, uint32_t baseSlot,
            std::span<const RHIResourceLease> resources, std::span<const void* const> aliases,
            bool (*nativeUpdate)(void*), void* userData);
        KITE_API bool ReplaceSingleDescriptorRangesBatch(const RHIResourceLease& lease,
            std::span<const uint32_t> ranges,
            std::span<const RHIResourceLease> resources,
            std::span<const void* const> aliases,
            bool (*nativeUpdate)(void*), void* userData);
        static bool CollectValidatedDescriptorBinding(
            RHIResourceService& svc,
            const RHIResourceLease& setLease,
            uint64_t expectedEpoch,
            uint32_t range,
            uint32_t slot,
            const RHIResourceLease& resource,
            const void* alias,
            std::vector<std::pair<uint64_t, std::vector<RHIResourceLease>>>& pendingRanges,
            std::vector<std::pair<uint64_t, std::vector<RHIResourceAccess>>>& pendingAccesses);
        std::shared_ptr<RHIResourceOwner> m_Owner;
    };

    RHIResourceLease AcquireRHIResource(const void* native);

    // Transitional member cache: keeps its generation alive and becomes null
    // when the owning device closes, including after another device is opened.
    template<class T> class RHIResourceRef {
    public:
        RHIResourceRef() = default;
        explicit RHIResourceRef(T* native) { *this = native; }
        RHIResourceRef& operator=(T* native) {
            m_Lease = native ? AcquireRHIResource(native) : RHIResourceLease{}; m_Native = native; return *this;
        }
        T* Get() const { return m_Lease.IsLive() ? m_Native : nullptr; }
        operator T*() const { return Get(); }
        const RHIResourceLease& GetLease() const { return m_Lease; }
    private:
        T* m_Native = nullptr;
        RHIResourceLease m_Lease;
    };
}
