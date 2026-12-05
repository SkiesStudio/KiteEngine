#pragma once

#include <Kite/Export.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <memory>
#include <variant>

namespace Kite::RHI {
    class RHICommandBuffer;
    using RHITransientDesc = std::variant<RHITextureDesc, RHIBufferDesc>;

    enum class RHITransientHeapCategory : uint8_t {
        Default = 0,
        Buffer = 1,
        Texture = 2,
        RenderTargetOrDepth = 3
    };

    struct RHITransientRequirements {
        uint64_t SizeBytes = 0, Alignment = 1;
        uint32_t MemoryType = 0;
        bool MustBeDedicated = false;
        uint64_t Granularity = 1;
        RHITransientHeapCategory HeapCategory = RHITransientHeapCategory::Default;
        bool AllowMultisample = false;
    };

    struct RHITransientPlacement {
        uint32_t HeapIndex = UINT32_MAX;
        uint64_t OffsetBytes = 0;
    };
    struct RHITransientAliasingProbe {
        bool Supported = false;
        uint64_t UnaliasedBytes = 0, AliasedBytes = 0;
        std::string Diagnostic;
    };

    // A snapshot owns its exact generation. No memory handles escape the factory.
    struct RHITransientView {
        RHITransientDesc Description;
        RHIResourceLease Lease;
        nri::Texture* Texture = nullptr;
        nri::Buffer* Buffer = nullptr;
        nri::Descriptor* SRV = nullptr;
        nri::Descriptor* RTV = nullptr;
        nri::Descriptor* DSV = nullptr;
        nri::Descriptor* CBV = nullptr;
        nri::Descriptor* UAV = nullptr;
        bool IsLive() const { return Lease.IsLive(); }
    };
    KITE_API RHITransientView MakeTransientView(const RHITexture& texture);
    KITE_API RHITransientView MakeTransientView(const RHIBuffer& buffer);
    KITE_API bool SameTransientDescription(const RHITransientDesc& a, const RHITransientDesc& b);
    KITE_API bool ValidateTransientView(const RHITransientView& view);

    // Render-owner factory. Replacement is transactional; all native requirements
    // are queried from the created objects, not trusted from a CPU graph estimate.
    class RHITransientResources {
    public:
        KITE_API RHITransientResources();
        KITE_API ~RHITransientResources();
        KITE_API RHITransientResources(RHITransientResources&&) noexcept;
        KITE_API RHITransientResources& operator=(RHITransientResources&&) noexcept;
        RHITransientResources(const RHITransientResources&) = delete;
        RHITransientResources& operator=(const RHITransientResources&) = delete;
        KITE_API bool InitCommitted(const std::vector<RHITransientDesc>& descriptions);
        KITE_API static bool QueryRequirements(const RHITransientDesc& description, RHITransientRequirements& requirements);
        // Optional block IDs allow explicit overlap. The caller owns the lifetime
        // and alias-barrier proof. Shared blocks require identical descriptions
        // and native requirements, no dedicated allocations, and device support.
        KITE_API bool InitPlaced(const std::vector<RHITransientDesc>& descriptions, const std::vector<uint32_t>& blocks = {});
        // Explicit heap + byte-offset placements support interval-packed aliasing.
        KITE_API bool InitPlaced(const std::vector<RHITransientDesc>& descriptions,
                                 const std::vector<RHITransientPlacement>& placements);
        KITE_API bool RecordAlias(RHICommandBuffer& commands, uint32_t previous, uint32_t next, RHIAccess nextAccess);
        KITE_API bool RecordAlias(RHICommandBuffer& commands, uint32_t previous, uint32_t next,
                                  RHIAccess previousAccess, RHIAccess nextAccess);
        KITE_API bool ResetTrackedStates();
        KITE_API bool KeepAliveAll(RHICommandBuffer& commands) const;
        // Explicit startup/diagnostic probe, never an automatic per-frame wait.
        // Only a successful real copy/clear/readback parity and memory reduction
        // probe enables the device capability for the conservative resource class.
        KITE_API static RHITransientAliasingProbe ProbeAliasing();
        KITE_API const RHITransientView* Get(uint32_t index) const;
        KITE_API RHITexture* GetTexture(uint32_t index);
        KITE_API const RHITexture* GetTexture(uint32_t index) const;
        KITE_API RHIBuffer* GetBuffer(uint32_t index);
        KITE_API const RHIBuffer* GetBuffer(uint32_t index) const;
        KITE_API const RHITransientRequirements* GetRequirements(uint32_t index) const;
        KITE_API uint64_t GetByteOffset(uint32_t index) const;
        KITE_API uint32_t GetHeapIndex(uint32_t index) const;
        KITE_API uint32_t GetHeapCount() const;
        KITE_API uint64_t GetAllocatedBytes() const;
    private:
        struct Storage;
        std::unique_ptr<Storage> m_Storage;
    };
}
