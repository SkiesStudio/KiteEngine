#pragma once
#include <Kite/LocalShadowMap.hpp>
#include <Kite/LODSelection.hpp>
#include <Kite/GPUIndirectCuller.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDescriptorRing.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHITransform.hpp>
namespace Kite {
    struct ShadowSkinningInputs {
        nri::Descriptor* PaletteSRV = nullptr;
        nri::Descriptor* MorphDeltaArenaSRV = nullptr;
        nri::Descriptor* MorphActiveWeightsSRV = nullptr;
        nri::Descriptor* DrawConstantsCBV = nullptr;
        std::span<const RHI::RHISkinPaletteAllocation> SkinAllocations{};
    };

    struct ShadowGPUIndirectInputs {
        const UnifiedGeometryArena* Arena = nullptr;
        const GPUInstanceStreamSlice* InstanceSlice = nullptr;
        bool EnableGPUIndirect = true;
    };

    // Shared depth caster implementation for cascades and local projections.
    // Prepare only after the owning view frame drains its preceding submission.
    class RHIShadowDepthAtlas {
    public:
        bool Init();
        void Shutdown();
        bool Prepare(const RenderWorld&,MaterialTextureCache&,const std::vector<ShadowDepthView>&,
                     uint32_t atlasSize,bool cull=false,bool cache=false,const ShadowSkinningInputs* skinning=nullptr,
                     const ShadowLODSelectionPolicy& lodPolicy=ShadowLODSelectionPolicy{},
                     const ShadowGPUIndirectInputs* gpuIndirect=nullptr);
        bool RecordCull(RHI::RHICommandBuffer&);
        bool DeclareCullPass(RenderGraph&, std::string_view pass) const;
        bool Record(RHI::RHICommandBuffer&);
        bool DeclareInputs(RenderGraph&, std::string_view pass) const;
        void OnSubmitted(RHI::RHICompletionToken token = RHI::RHIDevice::Get().GetLastSubmittedToken());
        bool IsSupported() const {return m_Supported;}
        bool IsActive() const {return !m_Views.empty();}
        bool NeedsRender() const {return IsActive()&&m_NeedsRender;}
        bool NeedsGPUCull() const {return NeedsRender()&&m_HasIndirectStaticCasters&&m_IndirectCuller.IsValid();}
        RHI::RHITexture* GetAtlas() const {return m_Atlas.get();}
        RHI::RHITexture* GetSampledAtlas() const {return IsActive()?m_Atlas.get():m_DisabledAtlas.get();}
        nri::Descriptor* GetSRV() const;
        uint32_t GetDrawCount() const {return m_DrawCount;}
        uint32_t GetIndirectBatchCount() const {return m_IndirectBatchCount;}
        uint32_t GetIndirectStaticCasterCount() const {return m_IndirectStaticCasterCount;}
        const std::string& GetDiagnostic() const {return m_Diagnostic;}
        const ShadowLODFrameStats& GetLastShadowLODStats() const {return m_LastShadowLODStats;}
    private:
        bool ReleaseUnusedOwners();
        struct VisibleDrawEntry {
            size_t DrawIndex = 0;
            uint32_t LODIndex = 0;
            std::shared_ptr<const RHI::RHISkinnedMeshView> SkinnedOverride;
        };
        struct Draw {
            std::shared_ptr<const RHI::RHIMeshView> Mesh;
            std::shared_ptr<const RHI::RHISkinnedMeshView> SkinnedMesh;
            uint32_t SubmeshIndex = 0;
            uint32_t SkinDrawCBOffset = 0;
            uint32_t VFXDrawCBOffset = 0;
            uint32_t ParticleCount = 1;
            bool IsSkinned = false;
            bool IsParticleMesh = false;
            RHI::RHIObjectPushConstants Object;
            std::shared_ptr<const RHI::RHITexture> Albedo;
            RHI::RHIResourceRef<nri::Pipeline> Pipeline;
        };
        struct SlotDrawSet {
            nri::DescriptorSet* Set=nullptr;
            RHI::RHIResourceHandle BoundAlbedoSRV{};
            RHI::RHIBuffer Material;
        };
        struct PoolSlotData {
            std::vector<SlotDrawSet> Draws;
            nri::DescriptorSet* SkinningSet = nullptr;
            nri::DescriptorSet* IndirectSpace8Set = nullptr;
            std::array<RHI::RHIResourceHandle, 3> BoundSkinningSRVs{};
            std::array<RHI::RHIBuffer, 16> Cameras;
            bool CamerasInitialized = false;
            nri::DescriptorSet* VFXSpace7Set = nullptr;
            RHI::RHIBuffer VFXParticlesBuffer;
            RHI::RHIBuffer VFXIndicesBuffer;
            RHI::RHIBuffer VFXHeadersBuffer;
            RHI::RHIBuffer VFXDrawCBVBuffer;
            uint32_t VFXParticleCapacity = 0;
            uint32_t VFXIndexCapacity = 0;
            uint32_t VFXHeaderCapacity = 0;
            uint32_t VFXDrawSliceCapacity = 0;
        };
        static bool EnsureSlotCameras(PoolSlotData& slot);
        bool EnsureSlotVFXBuffers(PoolSlotData& slot, size_t slotIdx, uint32_t pCap, uint32_t iCap, uint32_t hCap, uint32_t dCap);
        std::unique_ptr<RHI::RHITexture> m_Atlas,m_DisabledAtlas;
        RHI::RHIPipelineLayout m_Layout;
        RHI::RHIPipelineLayout m_IndirectLayout;
        RHI::RHIDescriptorRing m_PoolRing;
        std::vector<PoolSlotData> m_SlotSets;
        std::array<RHI::RHIResourceRef<nri::Pipeline>,3> m_Pipelines;
        std::array<RHI::RHIResourceRef<nri::Pipeline>,3> m_IndirectPipelines;
        std::array<RHI::RHIResourceRef<nri::Pipeline>,3> m_SkinnedPipelines;
        std::array<RHI::RHIResourceRef<nri::Pipeline>,3> m_ParticleMeshPipelines;
        GPUIndirectCuller m_IndirectCuller;
        const UnifiedGeometryArena* m_ActiveArena = nullptr;
        std::array<std::array<uint32_t, 3>, 16> m_IndirectViewSlots{};
        uint32_t m_IndirectActiveCullMask = 0u;
        uint32_t m_IndirectBatchCount = 0u;
        uint32_t m_IndirectStaticCasterCount = 0u;
        bool m_HasIndirectStaticCasters = false;
        bool m_GPUCullPreparedThisFrame = false;
        RHI::RHIBuffer m_VFXDummyRibbonBuffer;
        RHI::RHIBuffer m_VFXDummyCustomDataBuffer;
        std::vector<ShadowDepthView> m_Views;
        std::array<std::vector<VisibleDrawEntry>,16> m_Visible;
        ShadowLODFrameStats m_LastShadowLODStats{};
        std::vector<Draw> m_Draws;
        std::string m_Diagnostic,m_LastKey,m_PendingKey;
        size_t m_CasterCount=0;
        uint32_t m_DrawCount=0;
        nri::Descriptor* m_SkinDrawConstantsCBV = nullptr;
        bool m_HasSkinnedDraws = false;
        bool m_HasParticleMeshDraws = false;
        bool m_Supported=false,m_NeedsRender=false;
    };
}
