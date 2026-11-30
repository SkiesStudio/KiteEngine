#pragma once
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommon.hpp>
#include <Axle/RHI/RHIDescriptorPool.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHISampler.hpp>
#include <Axle/RHI/RHITexture.hpp>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Axle::RHI {

    inline constexpr uint32_t kBindlessSpace9MatHeapBaseReg = 0u;
    inline constexpr uint32_t kBindlessSpace9TexCubeBaseReg = 16u;
    inline constexpr uint32_t kBindlessSpace9Tex2DBaseReg   = 2048u;
    inline constexpr uint32_t kBindlessSpace9SamplerBaseReg = 2600u;

    inline constexpr uint32_t kBindlessMaxTextures2D        = 2048u;
    inline constexpr uint32_t kBindlessMaxTexturesCube      = 64u;
    inline constexpr uint32_t kBindlessMaxSamplers          = 16u;
    inline constexpr uint32_t kBindlessDefaultMaxMaterials  = 1024u;

    enum class BindlessResourceDomain : uint8_t {
        Texture2D = 0,
        TextureCube = 1,
        Sampler = 2,
        MaterialRecord = 3
    };

    struct BindlessResourceHandle {
        uint32_t Index = 0u;
        uint32_t Generation = 0u;
        BindlessResourceDomain Domain = BindlessResourceDomain::Texture2D;

        bool IsValid() const { return Generation != 0u; }
        bool operator==(const BindlessResourceHandle&) const = default;
    };

    /// Byte-locked 128-byte material record read via `StructuredBuffer<GPUBindlessMaterialRecord>` at `t2560, space9`.
    struct alignas(16) GPUBindlessMaterialRecord {
        glm::vec4  BaseColor{ 1.0f };               // rgba
        glm::vec4  SecondaryColor{ 0.0f };          // rgb tint / emission, w emission intensity
        glm::vec4  PBRParams{ 0.5f, 0.0f, 1.0f, 0.0f }; // x=Roughness, y=Metallic, z=AOStrength, w=NormalStrength
        glm::vec4  UVAndCoat{ 1.0f, 1.0f, 0.0f, 0.0f }; // xy=UVScale, zw=UVOffset
        glm::vec4  ExtraMaterial{ 0.0f, 0.04f, 0.0f, -1.0f }; // x=Clearcoat, y=CoatRoughness, z=Anisotropy, w=SheenRoughness
        glm::vec4  SheenAndSSS{ 0.0f };             // rgb=SheenColor, w=SubsurfaceRadius
        glm::uvec4 TextureIndices0{ 0u, 1u, 2u, 0u }; // x=Albedo, y=Normal, z=Roughness/ORM, w=Metallic
        glm::uvec4 TextureIndices1AndMeta{ 0u, 3u, 0u, 1u }; // x=AO, y=Emissive, z=PackedMeta, w=MaterialGeneration
    };
    static_assert(sizeof(GPUBindlessMaterialRecord) == 128, "GPUBindlessMaterialRecord must be 128 bytes");

    inline uint32_t PackBindlessMaterialMeta(uint8_t samplerIndex,
                                             uint8_t shadingModel,
                                             uint16_t textureFlags) {
        return static_cast<uint32_t>(samplerIndex) |
               (static_cast<uint32_t>(shadingModel) << 8u) |
               (static_cast<uint32_t>(textureFlags) << 16u);
    }

    struct BindlessTierBudget {
        uint32_t Tier = 0u;
        uint32_t MaxTextures2D = 0u;
        uint32_t MaxTexturesCube = 0u;
        uint32_t MaxSamplers = 0u;
        uint32_t MaxMaterials = 0u;
        bool Supported = false;
        std::string Diagnostic;
    };

    struct BindlessRegistryDiagnostics {
        uint32_t StaleHandleLookups = 0u;
        uint32_t MissingHandleLookups = 0u;
        uint32_t CapacityExhaustions = 0u;
        uint32_t DeferredPendingRetirements = 0u;
        uint32_t ReclaimedRetirements = 0u;
        uint32_t ActiveTextures2D = 0u;
        uint32_t ActiveTexturesCube = 0u;
        uint32_t ActiveMaterials = 0u;
    };

    struct RHIBindlessDesc {
        uint32_t MaxTextures2D = kBindlessMaxTextures2D;
        uint32_t MaxTexturesCube = kBindlessMaxTexturesCube;
        uint32_t MaxSamplers = kBindlessMaxSamplers;
        uint32_t MaxMaterials = kBindlessDefaultMaxMaterials;
        bool ForceTier1Downgrade = false;
    };

    // =========================================================================
    // Generation-Safe Typed Bindless Material & Texture Registry (space9)
    // =========================================================================
    class RHIBindlessRegistry {
    public:
        static RHIBindlessRegistry& Get();

        RHIBindlessRegistry() = default;
        ~RHIBindlessRegistry();

        RHIBindlessRegistry(const RHIBindlessRegistry&) = delete;
        RHIBindlessRegistry& operator=(const RHIBindlessRegistry&) = delete;

        static BindlessTierBudget EvaluateTierBudget(const RHIDeviceCapabilities& caps,
                                                     uint32_t requestedTex2D = kBindlessMaxTextures2D,
                                                     uint32_t requestedCube = kBindlessMaxTexturesCube,
                                                     uint32_t requestedMaterials = kBindlessDefaultMaxMaterials,
                                                     bool forceDowngradeToTier1 = false);

        static void FillSpace9DescriptorRanges(const BindlessTierBudget& budget,
                                               std::array<nri::DescriptorRangeDesc, 4>& outRanges,
                                               nri::StageBits stageBits = nri::StageBits::COMPUTE_SHADER | nri::StageBits::FRAGMENT_SHADER);

        // Initialize bindless table with maximum texture capacity
        bool Init(uint32_t maxTextures = kBindlessMaxTextures2D);
        bool InitWithDesc(const RHIBindlessDesc& desc);
        void Shutdown();

        bool IsInitialized() const { return m_Initialized && m_Pool.IsValid() && m_Layout.IsValid(); }
        uint32_t GetCapacity() const { return m_Capacity; }
        uint32_t GetRegisteredCount() const;
        const BindlessTierBudget& GetTierBudget() const { return m_Budget; }
        uint64_t GetInitGeneration() const { return m_InitGeneration; }
        BindlessRegistryDiagnostics GetDiagnostics() const;

        static constexpr uint32_t MaxMaterialGraphTexturesForTier(uint32_t tier) {
            return tier >= 2u ? 8u : (tier == 1u ? 4u : 0u);
        }

        // Legacy 2D texture registration (returns bindless index or FallbackWhiteIndex on failure)
        uint32_t RegisterTexture(nri::Descriptor* srv);
        uint32_t RegisterTexture(const RHITexture& texture);
        bool UnregisterTexture(uint32_t index);

        // Generation-safe typed resource registration (`C23-09.2`)
        BindlessResourceHandle RegisterTextureHandle(nri::Descriptor* srv);
        BindlessResourceHandle RegisterTextureHandle(const RHITexture& texture);
        uint32_t ResolveTexture2DIndex(BindlessResourceHandle handle);
        bool UnregisterTextureDeferred(BindlessResourceHandle handle, RHICompletionToken inFlightToken = {});

        BindlessResourceHandle RegisterCubeTexture(const RHITexture& texture);
        BindlessResourceHandle RegisterCubeTexture(nri::Descriptor* srv);
        uint32_t ResolveCubeTextureIndex(BindlessResourceHandle handle);
        bool UnregisterCubeTextureDeferred(BindlessResourceHandle handle, RHICompletionToken inFlightToken = {});

        BindlessResourceHandle RegisterMaterialRecord(const GPUBindlessMaterialRecord& record);
        bool UpdateMaterialRecord(BindlessResourceHandle handle, const GPUBindlessMaterialRecord& record);
        uint32_t ResolveMaterialIndex(BindlessResourceHandle handle);
        bool UnregisterMaterialRecord(BindlessResourceHandle handle, RHICompletionToken inFlightToken = {});
        bool FlushMaterialHeap();

        void ReclaimRetiredSlots();
        bool PopulateSpace9DescriptorSet(RHIDescriptorPool& targetPool, nri::DescriptorSet* targetSet);
        std::vector<nri::Descriptor*> CollectActiveTextureSRVs() const;

        // Access underlying descriptor resources
        nri::DescriptorSet* GetDescriptorSet() const { return IsInitialized() ? m_DescriptorSet : nullptr; }
        RHIDescriptorPool& GetDescriptorPool() { return m_Pool; }
        const RHISampler& GetDefaultSampler() const { return m_AnisoSampler; }
        const RHIBuffer& GetMaterialHeapBuffer() const { return m_MaterialHeapBuffer; }
        const RHIPipelineLayout& GetPipelineLayout() const { return m_Layout; }

        // Pre-allocated fallback slots (Texture2D domain)
        static constexpr uint32_t FallbackWhiteIndex = 0u;
        static constexpr uint32_t FallbackFlatNormalIndex = 1u;
        static constexpr uint32_t FallbackHalfRoughnessIndex = 2u;
        static constexpr uint32_t FallbackBlackIndex = 3u;

        // Pre-allocated sampler slots (Sampler domain `s2600, space9`)
        static constexpr uint32_t SamplerAniso16xIndex = 0u;
        static constexpr uint32_t SamplerLinearClampIndex = 1u;
        static constexpr uint32_t SamplerLinearRepeatIndex = 2u;
        static constexpr uint32_t SamplerPointClampIndex = 3u;
        static constexpr uint32_t SamplerPointRepeatIndex = 4u;

        uint32_t GetFallbackWhiteIndex() const { return FallbackWhiteIndex; }
        uint32_t GetFallbackFlatNormalIndex() const { return FallbackFlatNormalIndex; }
        uint32_t GetFallbackHalfRoughnessIndex() const { return FallbackHalfRoughnessIndex; }
        uint32_t GetFallbackBlackIndex() const { return FallbackBlackIndex; }

        // Command Buffer binding helpers
        void Bind(nri::CommandBuffer* cmdBuffer, uint32_t setIndex = 0);
        void BindCompute(nri::CommandBuffer* cmdBuffer, uint32_t setIndex = 0);

    private:
        struct TextureSlot {
            nri::Descriptor* SRV = nullptr;
            RHIResourceLease Lease;
            uint32_t Generation = 1u;
            bool Occupied = false;
            bool PendingRetire = false;
        };

        struct MaterialSlot {
            GPUBindlessMaterialRecord Record{};
            uint32_t Generation = 1u;
            bool Occupied = false;
            bool PendingRetire = false;
        };

        struct DeferredRetirement {
            BindlessResourceDomain Domain = BindlessResourceDomain::Texture2D;
            uint32_t Index = 0u;
            RHICompletionToken Token{};
            RHIResourceLease RetainedLease;
        };

        void ReleaseResources();
        void ReclaimRetiredSlotsLocked();
        bool FlushMaterialHeapLocked();

        bool m_Initialized = false;
        uint32_t m_Capacity = kBindlessMaxTextures2D;
        uint64_t m_InitGeneration = 0ull;
        BindlessTierBudget m_Budget{};
        RHIBindlessDesc m_Desc{};

        RHIDescriptorPool m_Pool;
        RHIPipelineLayout m_Layout;
        nri::DescriptorSet* m_DescriptorSet = nullptr;
        RHIBuffer m_MaterialHeapBuffer;
        bool m_MaterialHeapDirty = false;

        RHISampler m_AnisoSampler;
        RHISampler m_LinearClampSampler;
        RHISampler m_LinearRepeatSampler;
        RHISampler m_PointClampSampler;
        RHISampler m_PointRepeatSampler;

        std::vector<TextureSlot> m_Tex2DSlots;
        std::vector<uint32_t> m_Tex2DFreeList;

        std::vector<TextureSlot> m_CubeSlots;
        std::vector<uint32_t> m_CubeFreeList;

        std::vector<MaterialSlot> m_MaterialSlots;
        std::vector<uint32_t> m_MaterialFreeList;

        std::deque<DeferredRetirement> m_PendingRetirements;
        BindlessRegistryDiagnostics m_Diagnostics{};
        mutable std::mutex m_Mutex;
    };

} // namespace Axle::RHI
