#pragma once
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHIMorphDeltaArena.hpp>
#include <array>
#include <Kite/RHI/RHITexture.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>
#include <limits>
#include <memory>
#include <unordered_map>
#include <vector>

namespace Kite {

    struct LODPickSnapshot;

    class MaterialTextureCache;

    // 128-byte Root Constants for GPU Object ID picking
    struct alignas(16) RHIObjectIDPushConstants {
        glm::mat4 ModelViewProjection{ 1.0f };             // 64 bytes (Offset 0)
        uint32_t EntityID = 0xFFFFFFFFu;                   // 4 bytes  (Offset 64)
        uint32_t Flags = 0u;                               // 4 bytes  (Offset 68)
        float AlphaCutoff = 0.5f;                          // 4 bytes  (Offset 72)
        float BaseAlpha = 1.0f;                            // 4 bytes  (Offset 76)
        glm::vec4 UVScaleOffset{ 1.0f, 1.0f, 0.0f, 0.0f }; // 16 bytes (Offset 80)
        glm::vec4 TileOffset{ 1.0f, 0.0f, 0.0f, 0.0f };    // 16 bytes (Offset 96)
        glm::vec4 Reserved{ 0.0f };                        // 16 bytes (Offset 112)

        static constexpr uint32_t GetByteSize() { return sizeof(RHIObjectIDPushConstants); }
    };
    static_assert(sizeof(RHIObjectIDPushConstants) == 128, "RHIObjectIDPushConstants must be 128 bytes!");
    static_assert(offsetof(RHIObjectIDPushConstants, ModelViewProjection) == 0);
    static_assert(offsetof(RHIObjectIDPushConstants, EntityID) == 64);

    struct ObjectPickContext {
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint64_t SceneInstanceID = 0;
        uint64_t SceneLifetimeEpoch = 0;
        uint64_t SceneRevision = 0;
        uint64_t DeviceEpoch = 0;
    };

    struct ObjectPickResult {
        uint32_t EntityID = std::numeric_limits<uint32_t>::max();
        UUID StableUUID = 0;
        bool Valid = false;
    };

    class RHIObjectPicker {
    public:
        static constexpr uint32_t InvalidEntityID = std::numeric_limits<uint32_t>::max();

        KITE_API RHIObjectPicker();
        KITE_API ~RHIObjectPicker();

        RHIObjectPicker(const RHIObjectPicker&) = delete;
        RHIObjectPicker& operator=(const RHIObjectPicker&) = delete;

        // Initialize shader compilation, pipeline layout, and graphics pipelines
        KITE_API bool Init(RHI::RHIDevice& device = RHI::RHIDevice::Get());

        // Release GPU resources
        KITE_API void Shutdown();

        bool IsInitialized() const { return m_Initialized; }

        // Resize picking targets (clears prior rendered pick buffer validity)
        KITE_API void Resize(uint32_t width, uint32_t height);

        // Render presented RenderWorld Meshes + Skins into R32_UINT picking texture
        KITE_API void RenderPickingPass(const RenderWorld& world,
                                        const PerspectiveCamera& camera,
                                        uint32_t width, uint32_t height,
                                        MaterialTextureCache* textures = nullptr,
                                        const LODPickSnapshot* lodSnapshot = nullptr);

        // Read back the entity ID at pixel coordinate (x, y)
        // Returns InvalidEntityID (0xFFFFFFFF) if background, out of bounds, or stale
        KITE_API uint32_t ReadPixel(uint32_t x, uint32_t y) const;

        // Read back with explicit extent/scene/epoch/UUID validation
        KITE_API ObjectPickResult ReadPixelValidated(uint32_t x, uint32_t y,
                                                     const ObjectPickContext& expectedContext,
                                                     const RenderEntityUUIDTable* liveEntityUUIDs = nullptr) const;

        // Map OutputDisplayExtent pixel coordinate (displayX, displayY) onto InternalRenderExtent pixel coordinate.
        KITE_API static void MapDisplayToInternalPixel(uint32_t displayX, uint32_t displayY,
                                                       uint32_t displayWidth, uint32_t displayHeight,
                                                       uint32_t internalWidth, uint32_t internalHeight,
                                                       uint32_t& outInternalX, uint32_t& outInternalY);

        // Render picking pass and immediately query pixel at (x, y)
        KITE_API uint32_t Pick(const RenderWorld& world,
                               const PerspectiveCamera& camera,
                               uint32_t width, uint32_t height,
                               uint32_t x, uint32_t y,
                               MaterialTextureCache* textures = nullptr,
                               const LODPickSnapshot* lodSnapshot = nullptr);

        // DRS-aware picking helper: computes InternalRenderExtent from displayWidth/Height + renderScale,
        // maps (displayX, displayY) into internal picking pixel space, and picks at internal resolution.
        KITE_API uint32_t PickScaled(const RenderWorld& world,
                                     const PerspectiveCamera& camera,
                                     uint32_t displayWidth, uint32_t displayHeight,
                                     uint32_t displayX, uint32_t displayY,
                                     float renderScale,
                                     MaterialTextureCache* textures = nullptr,
                                     const LODPickSnapshot* lodSnapshot = nullptr);

        KITE_API ObjectPickResult PickDetailed(const RenderWorld& world,
                                               const PerspectiveCamera& camera,
                                               uint32_t width, uint32_t height,
                                               uint32_t x, uint32_t y,
                                               MaterialTextureCache* textures = nullptr,
                                               const LODPickSnapshot* lodSnapshot = nullptr);

        const ObjectPickContext& GetLastPickContext() const { return m_LastContext; }

        RHI::RHITexture* GetPickingTexture() const { return m_PickingTexture.get(); }
        RHI::RHITexture* GetDepthTexture() const { return m_DepthTexture.get(); }
        nri::Pipeline* GetPipeline() const { return m_Pipelines[0]; }
        nri::Pipeline* GetSkinnedPipeline() const { return m_SkinnedPipelines[0]; }
        const RHI::RHIPipelineLayout& GetPipelineLayout() const { return m_PipelineLayout; }
        uint32_t GetDrawCallCount() const { return m_LastDrawCallCount; }
        uint32_t GetRenderedEntityCount() const { return m_LastRenderedEntityCount; }

    private:
        struct PickEntry {
            uint32_t EntityID = 0;
            UUID StableUUID = 0;
        };

        struct AlbedoSetSlot {
            RHI::RHIResourceHandle BoundSRV;
            nri::DescriptorSet* Set = nullptr;
        };

        bool CompileShaders(RHI::RHIDevice& device);
        bool CreatePipelineLayout(RHI::RHIDevice& device);
        bool CreateGraphicsPipeline(RHI::RHIDevice& device);
        bool EnsureVFXBuffers(uint32_t pCap, uint32_t iCap, uint32_t hCap, uint32_t dCap);
        bool ReadbackPickingSlot(uint32_t x, uint32_t y, uint32_t& outSlot) const;

    private:
        RHI::RHIDevice* m_Device = nullptr;
        bool m_Initialized = false;
        bool m_HasRendered = false;

        std::unique_ptr<RHI::RHITexture> m_PickingTexture;
        std::unique_ptr<RHI::RHITexture> m_DepthTexture;
        RHI::RHIResourceLayout m_PickingTextureLayout = RHI::RHIResourceLayout::ShaderResource;

        RHI::RHIPipelineLayout m_PipelineLayout;
        std::array<RHI::RHIResourceRef<nri::Pipeline>, 3> m_Pipelines;
        std::array<RHI::RHIResourceRef<nri::Pipeline>, 3> m_SkinnedPipelines;
        std::array<RHI::RHIResourceRef<nri::Pipeline>, 3> m_ParticleMeshPipelines;

        RHI::RHIShaderBytecode m_VertexShader;
        RHI::RHIShaderBytecode m_SkinnedVertexShader;
        RHI::RHIShaderBytecode m_ParticleMeshVertexShader;
        RHI::RHIShaderBytecode m_PixelShader;

        RHI::RHIDescriptorPool m_DescriptorPool;
        nri::DescriptorSet* m_DefaultAlbedoSet = nullptr;
        nri::DescriptorSet* m_SkinningPaletteSet = nullptr;
        nri::DescriptorSet* m_VFXSpace7Set = nullptr;
        std::array<RHI::RHIResourceHandle, 3> m_BoundSkinningSRVs{};
        std::vector<AlbedoSetSlot> m_AlbedoSlots;

        RHI::RHIBuffer m_VFXParticlesBuffer;
        RHI::RHIBuffer m_VFXIndicesBuffer;
        RHI::RHIBuffer m_VFXHeadersBuffer;
        RHI::RHIBuffer m_VFXDrawCBVBuffer;
        RHI::RHIBuffer m_VFXDummyRibbonBuffer;
        RHI::RHIBuffer m_VFXDummyCustomDataBuffer;
        uint32_t m_VFXParticleCapacity = 0;
        uint32_t m_VFXIndexCapacity = 0;
        uint32_t m_VFXHeaderCapacity = 0;
        uint32_t m_VFXDrawSliceCapacity = 0;

        RHI::RHISkinningPalettePool m_SkinningPalettePool;
        RHI::RHIMorphDeltaArena m_MorphDeltaArena;
        RHI::RHICommandBuffer m_CommandBuffer;

        std::vector<PickEntry> m_LastPickEntries;
        ObjectPickContext m_LastContext{};

        uint32_t m_Width = 0;
        uint32_t m_Height = 0;
        uint32_t m_LastDrawCallCount = 0;
        uint32_t m_LastRenderedEntityCount = 0;
    };

}
