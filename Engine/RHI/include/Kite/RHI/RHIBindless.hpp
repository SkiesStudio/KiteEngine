#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite::RHI {

    inline constexpr uint32_t kBindlessSpace9MatHeapBaseReg       = 0u;
    inline constexpr uint32_t kBindlessSpace9ParamHeapBaseReg     = 1u;
    inline constexpr uint32_t kBindlessSpace9MatReliefHeapBaseReg = 2u;
    inline constexpr uint32_t kBindlessSpace9TexCubeBaseReg       = 16u;
    inline constexpr uint32_t kBindlessSpace9Tex2DArrayBaseReg    = 512u;
    inline constexpr uint32_t kBindlessSpace9Tex2DBaseReg         = 2048u;
    inline constexpr uint32_t kBindlessSpace9SamplerBaseReg       = 2600u;

    inline constexpr uint32_t kBindlessMaxTextures2D        = 2048u;
    inline constexpr uint32_t kBindlessMaxTextures2DArray   = 256u;
    inline constexpr uint32_t kBindlessMaxTexturesCube      = 64u;
    inline constexpr uint32_t kBindlessMaxSamplers          = 16u;
    inline constexpr uint32_t kBindlessSpace9RangeCount     = 5u;
    inline constexpr uint32_t kBindlessDefaultMaxMaterials  = 8192u;
    inline constexpr uint32_t kBindlessMaxMaterials         = 16384u;
    inline constexpr uint32_t kBindlessDefaultParamHeapBytes = 1024u * 1024u;

    enum class BindlessResourceDomain : uint8_t {
        Texture2D = 0,
        TextureCube = 1,
        Sampler = 2,
        MaterialRecord = 3,
        MaterialGraphParamBlock = 4,
        Texture2DArray = 5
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

    /// Parallel 32-byte relief & displacement record read via `StructuredBuffer<GPUMaterialReliefRecord>` at `t2, space9`.
    struct alignas(16) GPUMaterialReliefRecord {
        glm::vec4  ReliefParams{ 0.03f, 0.5f, 0.65f, 0.0f };     // x=HeightScale, y=ParallaxReferencePlane, z=POMSelfShadowStrength, w=DisplacementMagnitude
        glm::uvec4 HeightMapAndMeta{ 2u, 0x3F000000u, 0u, 0u };  // x=HeightMapTexIdx (space9), y=DisplacementCenterBits (asfloat), z=PackedReliefMeta, w=PackedFidelityParams
    };
    static_assert(sizeof(GPUMaterialReliefRecord) == 32, "GPUMaterialReliefRecord must be 32 bytes");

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
        uint32_t MaxTextures2DArray = 0u;
        uint32_t MaxSamplers = 0u;
        uint32_t MaxMaterials = 0u;
        bool Supported = false;
        std::string Diagnostic;
    };

    inline uint32_t ComputeSpace9TextureDescriptorCount(const BindlessTierBudget& budget) {
        return std::max(16u, budget.MaxTextures2D) +
               std::max(4u, budget.MaxTexturesCube) +
               std::max(4u, budget.MaxTextures2DArray);
    }

    struct BindlessRegistryDiagnostics {
        uint32_t StaleHandleLookups = 0u;
        uint32_t MissingHandleLookups = 0u;
        uint32_t CapacityExhaustions = 0u;
        uint32_t DeferredPendingRetirements = 0u;
        uint32_t ReclaimedRetirements = 0u;
        uint32_t ActiveTextures2D = 0u;
        uint32_t ActiveTexturesCube = 0u;
        uint32_t ActiveTextures2DArray = 0u;
        uint32_t ActiveMaterials = 0u;
        uint32_t ActiveParamBlocks = 0u;
        uint64_t MaterialHeapUploads = 0ull;
        uint64_t ParamHeapUploads = 0ull;
    };

    struct RHIBindlessDesc {
        uint32_t MaxTextures2D = kBindlessMaxTextures2D;
        uint32_t MaxTexturesCube = kBindlessMaxTexturesCube;
        uint32_t MaxTextures2DArray = kBindlessMaxTextures2DArray;
        uint32_t MaxSamplers = kBindlessMaxSamplers;
        uint32_t MaxMaterials = kBindlessDefaultMaxMaterials;
        uint32_t ParamHeapBytes = kBindlessDefaultParamHeapBytes;
        bool ForceTier1Downgrade = false;
    };

    // =========================================================================
    // Generation-Safe Typed Bindless Material & Texture Registry (space9)
    // =========================================================================
    class RHIBindlessRegistry {
    public:
        KITE_API static RHIBindlessRegistry& Get();

        RHIBindlessRegistry() = default;
        KITE_API ~RHIBindlessRegistry();

        RHIBindlessRegistry(const RHIBindlessRegistry&) = delete;
        RHIBindlessRegistry& operator=(const RHIBindlessRegistry&) = delete;

        KITE_API static BindlessTierBudget EvaluateTierBudget(const RHIDeviceCapabilities& caps,
                                                              uint32_t requestedTex2D = kBindlessMaxTextures2D,
                                                              uint32_t requestedCube = kBindlessMaxTexturesCube,
                                                              uint32_t requestedMaterials = kBindlessDefaultMaxMaterials,
                                                              bool forceDowngradeToTier1 = false,
                                                              uint32_t requestedTex2DArray = kBindlessMaxTextures2DArray);

        KITE_API static void FillSpace9DescriptorRanges(const BindlessTierBudget& budget,
                                                        std::array<nri::DescriptorRangeDesc, kBindlessSpace9RangeCount>& outRanges,
                                                        nri::StageBits stageBits = nri::StageBits::COMPUTE_SHADER | nri::StageBits::FRAGMENT_SHADER);

        // Initialize bindless table with maximum texture capacity
        KITE_API bool Init(uint32_t maxTextures = kBindlessMaxTextures2D);
        KITE_API bool InitWithDesc(const RHIBindlessDesc& desc);
        KITE_API void Shutdown();

        bool IsInitialized() const { return m_Initialized && m_Pool.IsValid() && m_Layout.IsValid(); }
        uint32_t GetCapacity() const { return m_Capacity; }
        KITE_API uint32_t GetRegisteredCount() const;
        const BindlessTierBudget& GetTierBudget() const { return m_Budget; }
        uint64_t GetInitGeneration() const { return m_InitGeneration; }
        uint64_t GetResourceGeneration() const { return m_ResourceGeneration; }
        bool IsMaterialHeapDirty() const { return m_MaterialHeapDirty; }
        KITE_API BindlessRegistryDiagnostics GetDiagnostics() const;

        static constexpr uint32_t MaxMaterialGraphTexturesForTier(uint32_t tier) {
            return tier >= 1u ? 8u : 0u;
        }
        static constexpr uint32_t kMaterialCollectionHeaderBytes = 2560u; // 4 * 640 B global MPC header in t1, space9

        // Legacy 2D texture registration (returns bindless index or FallbackWhiteIndex on failure)
        KITE_API uint32_t RegisterTexture(nri::Descriptor* srv);
        KITE_API uint32_t RegisterTexture(const RHITexture& texture);
        KITE_API bool UnregisterTexture(uint32_t index);

        // Generation-safe typed resource registration (`C23-09.2`)
        KITE_API BindlessResourceHandle RegisterTextureHandle(nri::Descriptor* srv);
        KITE_API BindlessResourceHandle RegisterTextureHandle(const RHITexture& texture);
        KITE_API bool UpdateTextureSRV(BindlessResourceHandle handle, nri::Descriptor* newSRV, RHICompletionToken previousUseToken = {});
        KITE_API uint32_t ResolveTexture2DIndex(BindlessResourceHandle handle);
        KITE_API bool UnregisterTextureDeferred(BindlessResourceHandle handle, RHICompletionToken inFlightToken = {});

        KITE_API BindlessResourceHandle RegisterCubeTexture(const RHITexture& texture);
        KITE_API BindlessResourceHandle RegisterCubeTexture(nri::Descriptor* srv);
        KITE_API uint32_t ResolveCubeTextureIndex(BindlessResourceHandle handle);
        KITE_API bool UnregisterCubeTextureDeferred(BindlessResourceHandle handle, RHICompletionToken inFlightToken = {});

        KITE_API BindlessResourceHandle RegisterTexture2DArray(const RHITexture& texture);
        KITE_API BindlessResourceHandle RegisterTexture2DArray(nri::Descriptor* srv);
        KITE_API uint32_t ResolveTexture2DArrayIndex(BindlessResourceHandle handle);
        KITE_API bool UnregisterTexture2DArrayDeferred(BindlessResourceHandle handle, RHICompletionToken inFlightToken = {});

        KITE_API BindlessResourceHandle RegisterMaterialRecord(const GPUBindlessMaterialRecord& record);
        KITE_API BindlessResourceHandle RegisterMaterialRecord(const GPUBindlessMaterialRecord& record,
                                                               const GPUMaterialReliefRecord& reliefRecord);
        KITE_API bool UpdateMaterialRecord(BindlessResourceHandle handle, const GPUBindlessMaterialRecord& record);
        KITE_API bool UpdateMaterialRecord(BindlessResourceHandle handle,
                                           const GPUBindlessMaterialRecord& record,
                                           const GPUMaterialReliefRecord& reliefRecord);
        KITE_API uint32_t ResolveMaterialIndex(BindlessResourceHandle handle);
        KITE_API bool UnregisterMaterialRecord(BindlessResourceHandle handle, RHICompletionToken inFlightToken = {});

        // Persistent ByteAddress parameter heap (`t1, space9`) for compute MaterialGraph evaluation (`M26-B1.2`)
        KITE_API BindlessResourceHandle AllocateMaterialGraphParamBlock(const void* data, uint32_t byteSize);
        KITE_API bool UpdateMaterialGraphParamBlock(BindlessResourceHandle handle, const void* data, uint32_t byteSize);
        KITE_API bool FreeMaterialGraphParamBlock(BindlessResourceHandle handle, RHICompletionToken inFlightToken = {});
        KITE_API bool UpdateMaterialCollectionHeader(const void* data, uint32_t byteSize);

        KITE_API bool FlushMaterialHeap();

        KITE_API void ReclaimRetiredSlots();
        KITE_API bool PopulateSpace9DescriptorSet(RHIDescriptorPool& targetPool, nri::DescriptorSet* targetSet);
        KITE_API std::vector<nri::Descriptor*> CollectActiveTextureSRVs() const;

        // Access underlying descriptor resources
        nri::DescriptorSet* GetDescriptorSet() const { return IsInitialized() ? m_DescriptorSet : nullptr; }
        RHIDescriptorPool& GetDescriptorPool() { return m_Pool; }
        const RHISampler& GetDefaultSampler() const { return m_AnisoSampler; }
        const RHIBuffer& GetMaterialHeapBuffer() const { return m_MaterialHeapBuffer; }
        const RHIBuffer& GetMaterialGraphParamHeapBuffer() const { return m_MaterialGraphParamHeapBuffer; }
        const RHIBuffer& GetMaterialReliefHeapBuffer() const { return m_MaterialReliefHeapBuffer; }
        const RHIPipelineLayout& GetPipelineLayout() const { return m_Layout; }

        // Pre-allocated fallback slots (Texture2D domain)
        static constexpr uint32_t FallbackWhiteIndex = 0u;
        static constexpr uint32_t FallbackFlatNormalIndex = 1u;
        static constexpr uint32_t FallbackHalfRoughnessIndex = 2u;
        static constexpr uint32_t FallbackBlackIndex = 3u;

        // Pre-allocated fallback slots (Texture2DArray domain at `t512, space9`)
        static constexpr uint32_t FallbackWhite2DArrayIndex = 0u;
        static constexpr uint32_t FallbackFlatNormal2DArrayIndex = 1u;

        // Pre-allocated sampler slots (Sampler domain `s2600, space9`)
        static constexpr uint32_t SamplerAniso16xIndex = 0u;
        static constexpr uint32_t SamplerLinearClampIndex = 1u;
        static constexpr uint32_t SamplerLinearRepeatIndex = 2u;
        static constexpr uint32_t SamplerPointClampIndex = 3u;
        static constexpr uint32_t SamplerPointRepeatIndex = 4u;
        static constexpr uint32_t SamplerTrilinearRepeatIndex = 5u;

        uint32_t GetFallbackWhiteIndex() const { return FallbackWhiteIndex; }
        uint32_t GetFallbackFlatNormalIndex() const { return FallbackFlatNormalIndex; }
        uint32_t GetFallbackHalfRoughnessIndex() const { return FallbackHalfRoughnessIndex; }
        uint32_t GetFallbackBlackIndex() const { return FallbackBlackIndex; }

        // Command Buffer binding helpers
        KITE_API void Bind(nri::CommandBuffer* cmdBuffer, uint32_t setIndex = 0);
        KITE_API void BindCompute(nri::CommandBuffer* cmdBuffer, uint32_t setIndex = 0);

    private:
        struct TextureSlot {
            nri::Descriptor* SRV = nullptr;
            RHIResourceLease Lease;
            uint32_t Generation = 1u;
            uint32_t RefCount = 0u;
            bool Occupied = false;
            bool PendingRetire = false;
        };

        struct MaterialSlot {
            GPUBindlessMaterialRecord Record{};
            GPUMaterialReliefRecord ReliefRecord{};
            uint32_t Generation = 1u;
            bool Occupied = false;
            bool PendingRetire = false;
        };

        struct ParamBlockRange {
            uint32_t Offset = 0u;
            uint32_t Size = 0u;
            uint32_t Generation = 1u;
            bool Occupied = false;
            bool PendingRetire = false;
        };

        struct DeferredRetirement {
            BindlessResourceDomain Domain = BindlessResourceDomain::Texture2D;
            uint32_t Index = 0u;
            RHICompletionToken Token{};
            RHIResourceLease RetainedLease;
            bool ReleaseLeaseOnly = false;
        };

        void ReleaseResources();
        void ReclaimRetiredSlotsLocked();
        bool FlushMaterialHeapLocked();

        bool m_Initialized = false;
        uint32_t m_Capacity = kBindlessMaxTextures2D;
        uint64_t m_InitGeneration = 0ull;
        uint64_t m_ResourceGeneration = 1ull;
        BindlessTierBudget m_Budget{};
        RHIBindlessDesc m_Desc{};

        RHIDescriptorPool m_Pool;
        RHIPipelineLayout m_Layout;
        nri::DescriptorSet* m_DescriptorSet = nullptr;
        RHIBuffer m_MaterialHeapBuffer;
        RHIBuffer m_MaterialReliefHeapBuffer;
        bool m_MaterialHeapDirty = false;

        RHIBuffer m_MaterialGraphParamHeapBuffer;
        std::vector<uint8_t> m_ParamHeapShadow;
        uint32_t m_ParamHeapCursor = kMaterialCollectionHeaderBytes;
        bool m_ParamHeapDirty = false;
        std::vector<ParamBlockRange> m_ParamBlockRanges;
        std::unordered_map<uint32_t, size_t> m_ParamBlockByOffset;

        RHISampler m_AnisoSampler;
        RHISampler m_LinearClampSampler;
        RHISampler m_LinearRepeatSampler;
        RHISampler m_TrilinearRepeatSampler;
        RHISampler m_PointClampSampler;
        RHISampler m_PointRepeatSampler;

        std::vector<TextureSlot> m_Tex2DSlots;
        std::vector<uint32_t> m_Tex2DFreeList;

        std::vector<TextureSlot> m_CubeSlots;
        std::vector<uint32_t> m_CubeFreeList;

        std::vector<TextureSlot> m_Tex2DArraySlots;
        std::vector<uint32_t> m_Tex2DArrayFreeList;

        std::vector<MaterialSlot> m_MaterialSlots;
        std::vector<uint32_t> m_MaterialFreeList;

        std::deque<DeferredRetirement> m_PendingRetirements;
        struct PopulatedSpace9CacheEntry {
            uint64_t Epoch = 0;
            uint64_t ResourceGeneration = 0;
            RHIResourceHandle MaterialHeapHandle{};
            RHIResourceHandle ParamHeapHandle{};
            RHIResourceHandle MaterialReliefHeapHandle{};
        };
        std::unordered_map<uint64_t, PopulatedSpace9CacheEntry> m_PopulatedSpace9Sets;
        BindlessRegistryDiagnostics m_Diagnostics{};
        mutable std::mutex m_Mutex;
    };

} // namespace Kite::RHI
