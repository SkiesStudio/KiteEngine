#pragma once
#include <Axle/LocalShadowMap.hpp>
#include <Axle/LODSelection.hpp>
#include <Axle/RenderGraph.hpp>
#include <Axle/MaterialTextureCache.hpp>
#include <Axle/RHI/RHIMesh.hpp>
#include <Axle/RHI/RHIPipeline.hpp>
#include <Axle/RHI/RHIDescriptorPool.hpp>
#include <Axle/RHI/RHIDescriptorRing.hpp>
#include <Axle/RHI/RHISkinnedMesh.hpp>
#include <Axle/RHI/RHISkinningPalettePool.hpp>
#include <Axle/RHI/RHITransform.hpp>
namespace Axle {
    struct ShadowSkinningInputs {
        nri::Descriptor* PaletteSRV = nullptr;
        nri::Descriptor* DrawConstantsCBV = nullptr;
        std::span<const RHI::RHISkinPaletteAllocation> SkinAllocations{};
    };

    // Shared depth caster implementation for cascades and local projections.
    // Prepare only after the owning view frame drains its preceding submission.
    class RHIShadowDepthAtlas {
    public:
        bool Init();
        void Shutdown();
        bool Prepare(const RenderWorld&,MaterialTextureCache&,const std::vector<ShadowDepthView>&,
                     uint32_t atlasSize,bool cull=false,bool cache=false,const ShadowSkinningInputs* skinning=nullptr,
                     const ShadowLODSelectionPolicy& lodPolicy=ShadowLODSelectionPolicy{});
        bool Record(RHI::RHICommandBuffer&);
        bool DeclareInputs(RenderGraph&, std::string_view pass) const;
        void OnSubmitted();
        bool IsSupported() const {return m_Supported;}
        bool IsActive() const {return !m_Views.empty();}
        bool NeedsRender() const {return IsActive()&&m_NeedsRender;}
        RHI::RHITexture* GetAtlas() const {return m_Atlas.get();}
        RHI::RHITexture* GetSampledAtlas() const {return IsActive()?m_Atlas.get():m_DisabledAtlas.get();}
        nri::Descriptor* GetSRV() const;
        uint32_t GetDrawCount() const {return m_DrawCount;}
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
            RHI::RHIResourceHandle BoundPaletteSRV{};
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
        RHI::RHIDescriptorRing m_PoolRing;
        std::vector<PoolSlotData> m_SlotSets;
        std::array<RHI::RHIResourceRef<nri::Pipeline>,3> m_Pipelines;
        std::array<RHI::RHIResourceRef<nri::Pipeline>,3> m_SkinnedPipelines;
        std::array<RHI::RHIResourceRef<nri::Pipeline>,3> m_ParticleMeshPipelines;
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
