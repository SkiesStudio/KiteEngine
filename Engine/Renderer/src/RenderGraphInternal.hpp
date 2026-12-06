#pragma once
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderTransientFrame.hpp>
#include <Kite/RenderTransientGraph.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <algorithm>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace Kite {
    inline uint64_t HashPassName(std::string_view name) {
            uint64_t h = 14695981039346656037ull;
            for (const unsigned char c : name) {
                h ^= c;
                h *= 1099511628211ull;
            }
            return h ? h : 1ull;
        }

    inline uint64_t MixSignature(uint64_t h, const void* data, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; ++i) {
                h ^= bytes[i];
                h *= 1099511628211ull;
            }
            return h ? h : 1ull;
        }

    inline uint64_t HashResourceHandle(const RHI::RHIResourceHandle& handle) {
            uint64_t h = 14695981039346656037ull;
            h = MixSignature(h, &handle.Epoch, sizeof(handle.Epoch));
            h = MixSignature(h, &handle.Slot, sizeof(handle.Slot));
            h = MixSignature(h, &handle.Generation, sizeof(handle.Generation));
            return h ? h : 1ull;
        }

    template<typename T>
    inline void MixPodSig(uint64_t& h, const T& val) {
            h = MixSignature(h, &val, sizeof(T));
        }

    inline void MixStrSig(uint64_t& h, const std::string& s) {
            const uint64_t len = s.size();
            MixPodSig(h, len);
            if (!s.empty()) h = MixSignature(h, s.data(), s.size());
        }

    inline RenderTransientGraph::Access MapAccess(RenderGraph::Access mode) {
            switch (mode) {
                case RenderGraph::Access::Read: return RenderTransientGraph::Access::Read;
                case RenderGraph::Access::Write: return RenderTransientGraph::Access::Write;
                case RenderGraph::Access::ReadWrite: return RenderTransientGraph::Access::ReadWrite;
                default: return RenderTransientGraph::Access::Read;
            }
        }

    inline RenderTransientGraph::Load MapLoad(RenderGraph::Load op) {
            switch (op) {
                case RenderGraph::Load::None: return RenderTransientGraph::Load::None;
                case RenderGraph::Load::Load: return RenderTransientGraph::Load::Load;
                case RenderGraph::Load::Clear: return RenderTransientGraph::Load::Clear;
                case RenderGraph::Load::Discard: return RenderTransientGraph::Load::Discard;
                default: return RenderTransientGraph::Load::None;
            }
        }

    inline RenderTransientGraph::Store MapStore(RenderGraph::Store op) {
            switch (op) {
                case RenderGraph::Store::Preserve: return RenderTransientGraph::Store::Preserve;
                case RenderGraph::Store::Discard: return RenderTransientGraph::Store::Discard;
                default: return RenderTransientGraph::Store::Preserve;
            }
        }

    inline bool MapTextureUsage(RHI::RHIResourceLayout layout, RenderTransientGraph::Usage& outUsage) {
            using L = RHI::RHIResourceLayout;
            using U = RenderTransientGraph::Usage;
            switch (layout) {
                case L::ShaderResource: outUsage = U::ShaderResource; return true;
                case L::ShaderResourceStorage: outUsage = U::Storage; return true;
                case L::ColorAttachment: outUsage = U::ColorAttachment; return true;
                case L::DepthStencilWrite:
                case L::DepthStencilRead: outUsage = U::DepthAttachment; return true;
                case L::CopySource: outUsage = U::CopySource; return true;
                case L::CopyDest: outUsage = U::CopyDest; return true;
                case L::ResolveSource: outUsage = U::ResolveSource; return true;
                case L::ResolveDest: outUsage = U::ResolveDest; return true;
                default: return false;
            }
        }

    inline bool MapBufferUsage(RHI::RHIAccess access, RenderTransientGraph::Usage& outUsage) {
            using A = RHI::RHIAccess;
            using U = RenderTransientGraph::Usage;
            if ((access & A::CopyDest) != A::None) { outUsage = U::CopyDest; return true; }
            if ((access & A::CopySource) != A::None) { outUsage = U::CopySource; return true; }
            if ((access & A::ShaderResourceStorage) != A::None) { outUsage = U::Storage; return true; }
            if ((access & A::VertexBuffer) != A::None) { outUsage = U::VertexBuffer; return true; }
            if ((access & A::IndexBuffer) != A::None) { outUsage = U::IndexBuffer; return true; }
            if ((access & A::ConstantBuffer) != A::None) { outUsage = U::ConstantBuffer; return true; }
            if ((access & A::ArgumentBuffer) != A::None) { outUsage = U::IndirectBuffer; return true; }
            if ((access & A::ShaderResourceRead) != A::None) { outUsage = U::ShaderResource; return true; }
            return false;
        }

    inline uint64_t EstimateTextureBytes(const RHI::RHITextureDesc& d) {
            const uint64_t bpp =
                (d.Format == RHI::RHITextureFormat::RGBA32_FLOAT) ? 16ull :
                (d.Format == RHI::RHITextureFormat::RGBA16_FLOAT || d.Format == RHI::RHITextureFormat::RG32_UINT || d.Format == RHI::RHITextureFormat::R64_UINT) ? 8ull :
                (d.Format == RHI::RHITextureFormat::R16_UNORM) ? 2ull :
                (d.Format == RHI::RHITextureFormat::R8_UNORM) ? 1ull : 4ull;
            return static_cast<uint64_t>(std::max(1u, d.Width)) *
                   static_cast<uint64_t>(std::max(1u, d.Height)) *
                   static_cast<uint64_t>(std::max(1u, d.Depth)) *
                   static_cast<uint64_t>(std::max(1u, d.ArrayLayers)) * bpp;
        }

    inline RenderTransientFrame::AllocationMode MapAllocMode(RenderGraph::TransientAllocationMode mode) {
            switch (mode) {
                case RenderGraph::TransientAllocationMode::Committed: return RenderTransientFrame::AllocationMode::Committed;
                case RenderGraph::TransientAllocationMode::PlacedUnaliased: return RenderTransientFrame::AllocationMode::PlacedUnaliased;
                case RenderGraph::TransientAllocationMode::AliasingIfValidated:
                default: return RenderTransientFrame::AllocationMode::AliasingIfValidated;
            }
        }

    struct RenderGraph::TransientState {
        struct TextureRecord {
            RHI::RHITextureDesc Desc;
            bool AllowAlias = true;
            RenderGraph::Resource GraphResource = UINT32_MAX;
        };
        struct BufferEntry {
            std::string Name;
            bool IsTransient = false;
            bool Defined = false;
            bool AllowAlias = true;
            RHI::RHIBufferDesc Desc{};
            RHI::RHIResourceLease ImportedLease;
            RHI::RHIBuffer* RealizedBuffer = nullptr;
        };

        std::vector<TextureRecord> Textures;
        std::vector<BufferEntry> Buffers;
        RenderTransientCache* ExternalCache = nullptr;
        std::unique_ptr<RenderTransientCache> OwnedCache;
        RHI::RHIViewTargetDesc TargetDesc{};
        uint64_t TargetGeneration = 1;
        bool HasBoundCache = false;
        RenderGraph::TransientAllocationMode Mode = RenderGraph::TransientAllocationMode::AliasingIfValidated;
        uint64_t CallerSignature = 0;

        RenderTransientBorrowScope Scope;
        bool ScopeActive = false;
        std::vector<RHI::RHIResourceHandle> KeptAliveCommandHandles;
        std::vector<RenderTransientGraph::Resource> TextureToTGraph;
        std::vector<RenderTransientGraph::Resource> BufferToTGraph;
        RenderGraph::TransientStats LastStats{};

        void ClearRealized() {
            Scope.Abandon();
            ScopeActive = false;
            KeptAliveCommandHandles.clear();
            TextureToTGraph.clear();
            BufferToTGraph.clear();
            for (auto& buf : Buffers) {
                buf.RealizedBuffer = nullptr;
            }
            LastStats = {};
        }

        void Reset() {
            Scope.ClearPublished();
            Textures.clear();
            Buffers.clear();
            ExternalCache = nullptr;
            TargetDesc = {};
            TargetGeneration = 1;
            HasBoundCache = false;
            Mode = RenderGraph::TransientAllocationMode::AliasingIfValidated;
            CallerSignature = 0;
            ScopeActive = false;
            KeptAliveCommandHandles.clear();
            TextureToTGraph.clear();
            BufferToTGraph.clear();
            LastStats.Valid = false;
            LastStats.UsesPlacedMemory = false;
            LastStats.UsesAliasing = false;
            LastStats.FromPlanCache = false;
            LastStats.FromAllocationCache = false;
            LastStats.NativeRequestedBytes = 0;
            LastStats.AllocatedBackingBytes = 0;
            LastStats.EstimatedPlanBytes = 0;
            LastStats.HeapCount = 0;
            LastStats.AliasEventCount = 0;
            LastStats.Diagnostic.clear();
        }
    };

    struct RenderGraph::CompileScratch {
        struct NameSlot {
            uint64_t Hash = 0;
            uint32_t PassIndex = UINT32_MAX;
        };
        struct TexSubMeta {
            uint16_t Mips = 1;
            uint16_t Layers = 1;
            uint32_t BaseSub = 0;
        };
        struct ReaderNode {
            uint32_t PassIndex = 0;
            uint32_t Next = UINT32_MAX;
        };
        struct UsedRangeNode {
            RHI::RHISubresourceRange Range;
            uint32_t Next = UINT32_MAX;
        };
        struct BufferState {
            BufferResource TransientSlot = UINT32_MAX;
            RHI::RHIResourceHandle Handle{};
            bool Defined = false;
            int32_t Writer = -1;
            uint32_t ReaderHead = UINT32_MAX;
        };
        struct HandleSlot {
            uint64_t Hash = 0;
            RHI::RHIResourceHandle Handle{};
            uint32_t StateIndex = UINT32_MAX;
        };

        std::vector<Pass> PassPool;
        std::vector<Texture> TexturePool;

        std::vector<NameSlot> PassNameSlots;
        uint32_t PassNameMask = 0;

        std::vector<uint8_t> HasSubresourceUse;
        std::vector<uint16_t> InferredMips;
        std::vector<uint16_t> InferredLayers;
        std::vector<TexSubMeta> TexMeta;
        std::vector<uint8_t> SubDefined;
        std::vector<int32_t> SubWriter;
        std::vector<uint32_t> SubReaderHead;
        std::vector<ReaderNode> ReaderPool;

        std::vector<uint32_t> TexUseStamp;
        std::vector<uint32_t> TexUseRangeHead;
        std::vector<UsedRangeNode> UsedRangePool;

        std::vector<BufferState> BufferStates;
        std::vector<uint32_t> TransientBufToState;
        std::vector<HandleSlot> HandleSlots;
        uint32_t HandleMask = 0;

        std::vector<uint8_t> KeepPass;
        std::vector<uint32_t> WorkQueue;
        std::vector<std::array<int32_t, 3>> KnownQueuePass;
        std::vector<uint8_t> LiveTex;
        std::vector<uint8_t> LiveBuf;

        std::vector<nri::Texture*> PassTextures;
        std::vector<RHI::RHIResourceLayout> PassLayouts;
        std::vector<nri::Buffer*> PassBuffers;
        std::vector<RHI::RHIAccess> PassAccesses;
        std::vector<nri::Buffer*> SeenBuffers;
        RHI::RHIBarrierGroup BarrierGroup;

        void ResetPassNameTable(size_t passCount) {
            size_t cap = 16;
            const size_t minCap = passCount * 2 + 4;
            while (cap < minCap) cap <<= 1;
            if (PassNameSlots.size() < cap) {
                PassNameSlots.resize(cap);
            } else {
                cap = PassNameSlots.size();
            }
            PassNameMask = static_cast<uint32_t>(cap - 1);
            std::fill(PassNameSlots.begin(), PassNameSlots.end(), NameSlot{});
        }

        bool InsertPassName(const std::vector<Pass>& passes, uint64_t hash, std::string_view name, uint32_t passIndex) {
            uint32_t idx = static_cast<uint32_t>(hash) & PassNameMask;
            for (;;) {
                auto& slot = PassNameSlots[idx];
                if (slot.PassIndex == UINT32_MAX) {
                    slot.Hash = hash;
                    slot.PassIndex = passIndex;
                    return true;
                }
                if (slot.Hash == hash && passes[slot.PassIndex].Name == name) {
                    return false;
                }
                idx = (idx + 1u) & PassNameMask;
            }
        }

        uint32_t FindPassName(const std::vector<Pass>& passes, uint64_t hash, std::string_view name) const {
            if (PassNameSlots.empty()) return UINT32_MAX;
            uint32_t idx = static_cast<uint32_t>(hash) & PassNameMask;
            for (;;) {
                const auto& slot = PassNameSlots[idx];
                if (slot.PassIndex == UINT32_MAX) return UINT32_MAX;
                if (slot.Hash == hash && passes[slot.PassIndex].Name == name) return slot.PassIndex;
                idx = (idx + 1u) & PassNameMask;
            }
        }

        void ResetHandleTable(size_t expectedHandles) {
            size_t cap = 16;
            const size_t minCap = expectedHandles * 2 + 4;
            while (cap < minCap) cap <<= 1;
            if (HandleSlots.size() < cap) {
                HandleSlots.resize(cap);
            } else {
                cap = HandleSlots.size();
            }
            HandleMask = static_cast<uint32_t>(cap - 1);
            std::fill(HandleSlots.begin(), HandleSlots.end(), HandleSlot{});
        }

        void InsertHandle(uint64_t hash, const RHI::RHIResourceHandle& handle, uint32_t stateIndex) {
            uint32_t idx = static_cast<uint32_t>(hash) & HandleMask;
            for (;;) {
                auto& slot = HandleSlots[idx];
                if (slot.StateIndex == UINT32_MAX) {
                    slot.Hash = hash;
                    slot.Handle = handle;
                    slot.StateIndex = stateIndex;
                    return;
                }
                if (slot.Hash == hash && slot.Handle == handle) {
                    slot.StateIndex = stateIndex;
                    return;
                }
                idx = (idx + 1u) & HandleMask;
            }
        }

        uint32_t FindHandle(uint64_t hash, const RHI::RHIResourceHandle& handle) const {
            if (HandleSlots.empty()) return UINT32_MAX;
            uint32_t idx = static_cast<uint32_t>(hash) & HandleMask;
            for (;;) {
                const auto& slot = HandleSlots[idx];
                if (slot.StateIndex == UINT32_MAX) return UINT32_MAX;
                if (slot.Hash == hash && slot.Handle == handle) return slot.StateIndex;
                idx = (idx + 1u) & HandleMask;
            }
        }

        void PushReader(uint32_t& head, uint32_t passIndex) {
            ReaderPool.push_back({passIndex, head});
            head = static_cast<uint32_t>(ReaderPool.size() - 1);
        }
    };
} // namespace Kite
