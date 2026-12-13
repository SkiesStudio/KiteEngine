#pragma once

#include "PassShaderUtils.hpp"
#include "VSMClusterCull.hpp"
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderPass.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {
    class CustomProgramCache;
    class MaterialTextureCache;
}

namespace Kite::Passes {

    struct ActiveVSMWPOGraphPass {
        uint32_t LayoutHash32 = 0u;
        RHI::RHIShaderBytecode WPOVS;
        RHI::RHIShaderBytecode WPOMS;
    };

    struct VSMShadowRasterBinding {
        bool Enabled = false;
        VirtualShadowMapManager* Manager = nullptr;
        VSMClusterCull* ClusterCull = nullptr;
        const RenderWorld* World = nullptr;
        const GPUInstanceStreamSlice* InstanceSlice = nullptr;
        const RHI::RHIBuffer* GeometryArenaBuffer = nullptr;
        const RHI::RHIBuffer* DeformedArenaBuffer = nullptr;
        const RHI::RHIBuffer* VGPagePoolBuffer = nullptr;
        const RHI::RHIBuffer* InstancesBuffer = nullptr;
        nri::Descriptor* WindCBV = nullptr;
        CustomProgramCache* ProgramCache = nullptr;
        MaterialTextureCache* MaterialTextures = nullptr;
        uint32_t InstanceCount = 0u;
        float TimeSeconds = 0.0f;
        bool ForceHWIndexedFallback = false;
        uint32_t* DispatchCount = nullptr;
    };

    class VSMShadowRaster {
    public:
        class ShadowRasterStagePass final : public IRenderPass {
        public:
            explicit ShadowRasterStagePass(VSMShadowRaster& owner) : m_Owner(&owner) {}
            const char* GetName() const override { return "VSMShadowRaster"; }
            RenderPassResult Configure(const RenderPassContext& context) override;
            void Declare(RenderGraph& graph) override;
            RenderPassResult Prepare(const RenderPassContext& context) override;
            RenderPassResult Record(const RenderPassContext& context) override;
            void Finalize(const RenderPassContext& context, const RenderPassResult& result) override;

        private:
            VSMShadowRaster* m_Owner = nullptr;
            PassRecorder m_Recorder;
            bool m_Space9Ready = false;
        };

        VSMShadowRaster();
        ~VSMShadowRaster() { Shutdown(); }

        VSMShadowRaster(const VSMShadowRaster&) = delete;
        VSMShadowRaster& operator=(const VSMShadowRaster&) = delete;

        bool Init(RHI::RHIDevice& device);
        void Shutdown();
        bool ReloadShaders(RHI::RHIDevice& device);

        bool IsInitialized() const { return m_Initialized; }
        bool IsRasterReady() const { return m_RasterReady; }
        bool IsHWMeshShaderReady() const { return m_RasterHWMeshPSO != nullptr; }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }

        void SetFrameInputs(const VSMShadowRasterBinding& binding) { m_Frame = binding; }
        void ClearFrameInputs() { m_Frame.reset(); }
        void MarkSubmitted(RHI::RHICompletionToken completion);

        ShadowRasterStagePass& StagePass() { return m_StagePass; }

    private:
        struct RasterSlot {
            RHI::RHIDescriptorPool Pool;
            nri::DescriptorSet* SWSpace2Set = nullptr;
            nri::DescriptorSet* SWSpace8Set = nullptr;
            nri::DescriptorSet* FinalizeSpace2Set = nullptr;
            nri::DescriptorSet* HWFallbackSpace2Set = nullptr;
            nri::DescriptorSet* HWFallbackSpace8Set = nullptr;
            nri::DescriptorSet* HWFallbackSpace9Set = nullptr;
            nri::DescriptorSet* HWMeshSpace2Set = nullptr;
            nri::DescriptorSet* HWMeshSpace8Set = nullptr;
            nri::DescriptorSet* HWMeshSpace9Set = nullptr;
            nri::DescriptorSet* HWFallbackOpaqueSpace2Set = nullptr;
            nri::DescriptorSet* HWFallbackOpaqueSpace8Set = nullptr;
            nri::DescriptorSet* HWMeshOpaqueSpace2Set = nullptr;
            nri::DescriptorSet* HWMeshOpaqueSpace8Set = nullptr;
            RHI::RHIBuffer InstanceMaterialIndexBuffer;
            uint32_t InstanceMaterialCapacity = 0u;
            RHI::RHIBuffer WindCB;
            nri::Descriptor* LastSWPoolUAV = nullptr;
            std::array<nri::Descriptor*, 3> LastSWS2SRVs{};
            std::array<nri::Descriptor*, 4> LastSWS8SRVs{};
            nri::Descriptor* LastFinUAV = nullptr;
            std::array<nri::Descriptor*, 4> LastHWS2PoolUAV{};
            std::array<std::array<nri::Descriptor*, 3>, 4> LastHWS2SRVs{};
            std::array<std::array<nri::Descriptor*, 5>, 4> LastHWS8SRVs{};
            std::array<uint64_t, 2> HWSpace9InitGen{};
            std::array<uint64_t, 2> HWSpace9ResGen{};
            RHI::RHICompletionToken Completion{};
            bool InFlight = false;

            void ResetDescriptorCache() {
                LastSWPoolUAV = nullptr;
                LastSWS2SRVs = {};
                LastSWS8SRVs = {};
                LastFinUAV = nullptr;
                LastHWS2PoolUAV = {};
                LastHWS2SRVs = {};
                LastHWS8SRVs = {};
                HWSpace9InitGen = {};
                HWSpace9ResGen = {};
            }
        };

        struct CachedCutoutMaterial {
            uint64_t Generation = 0ull;
            const RHI::RHITexture* AlbedoTex = nullptr;
            RHI::RHIResourceHandle AlbedoTexHandle{};
            RHI::BindlessResourceHandle AlbedoBindless{};
            const RHI::RHITexture* HeightTex = nullptr;
            RHI::RHIResourceHandle HeightTexHandle{};
            RHI::BindlessResourceHandle HeightBindless{};
            std::vector<RHI::BindlessResourceHandle> ExtraTexBindless;
            RHI::BindlessResourceHandle MaterialBindless{};
            RHI::BindlessResourceHandle ParamBlockBindless{};
        };

        bool CreateSWPipeline(RHI::RHIDevice& device);
        bool CreateHWPipelines(RHI::RHIDevice& device);
        nri::Pipeline* GetOrCreateWPOGraphHWPipeline(uint32_t layoutHash32,
                                                   bool meshShader,
                                                   const RHI::RHIShaderBytecode& vsOrMs);
        bool InitSlots();
        bool EnsureSlotMaterialBufferCapacity(RasterSlot& slot, uint32_t instanceCount);
        bool AcquireSlot(size_t& outSlot);
        void ClearCutoutMaterialCache();
        uint32_t ResolveCutoutMaterialIndex(const RHI::RHIMaterial& mat, bool& outDisplaced);
        uint32_t ResolveGraphMaterialIndex(const RenderMaterialData& matData,
                                           bool& outHasWPO,
                                           bool& outHasDisplacement,
                                           ActiveVSMWPOGraphPass& outPass);
        void RegisterSpace9CasterForMaterial(const RenderMaterialData& matData, uint32_t& outEntry);

        ShadowRasterStagePass m_StagePass;
        RHI::RHIDevice* m_Device = nullptr;
        uint64_t m_DeviceEpoch = 0ull;
        bool m_Initialized = false;
        bool m_RasterReady = false;
        bool m_HWSpace9Enabled = false;
        std::string m_Diagnostic;
        RHI::BindlessTierBudget m_Space9Budget{};

        RHI::RHIShaderBytecode m_RasterSWCS;
        RHI::RHIShaderBytecode m_FinalizePTCS;
        RHI::RHIShaderBytecode m_RasterHWFallbackVS;
        RHI::RHIShaderBytecode m_RasterHWFallbackPS;
        RHI::RHIShaderBytecode m_RasterHWMeshMS;
        RHI::RHIShaderBytecode m_RasterHWMeshPS;
        RHI::RHIShaderBytecode m_RasterHWFallbackOpaqueVS;
        RHI::RHIShaderBytecode m_RasterHWFallbackOpaquePS;
        RHI::RHIShaderBytecode m_RasterHWMeshOpaqueMS;
        RHI::RHIShaderBytecode m_RasterHWMeshOpaquePS;

        RHI::RHIPipelineLayout m_SWLayout;
        RHI::RHIPipelineLayout m_FinalizePTLayout;
        RHI::RHIPipelineLayout m_HWFallbackLayout;
        RHI::RHIPipelineLayout m_HWMeshLayout;
        RHI::RHIPipelineLayout m_HWFallbackOpaqueLayout;
        RHI::RHIPipelineLayout m_HWMeshOpaqueLayout;

        nri::Pipeline* m_RasterSWPSO = nullptr;
        nri::Pipeline* m_FinalizePTPSO = nullptr;
        nri::Pipeline* m_RasterHWFallbackPSO = nullptr;
        nri::Pipeline* m_RasterHWMeshPSO = nullptr;
        nri::Pipeline* m_RasterHWFallbackOpaquePSO = nullptr;
        nri::Pipeline* m_RasterHWMeshOpaquePSO = nullptr;

        RHI::RHIBuffer m_FallbackSpace8Buffer;
        std::array<RasterSlot, VirtualShadowMapManager::FrameSlotCount> m_Slots{};
        size_t m_ActiveSlot = 0u;
        bool m_RecordedThisFrame = false;
        bool m_FrameHasSpace9Casters = false;
        std::optional<VSMShadowRasterBinding> m_Frame;

        uint64_t m_BindlessGeneration = 0ull;
        std::unordered_map<uintptr_t, CachedCutoutMaterial> m_CutoutMaterialCache;
        std::unordered_map<uint64_t, nri::Pipeline*> m_WPOGraphPSOs;
        std::unordered_map<std::string, std::string> m_FrameGraphFingerprints;
        std::vector<ActiveVSMWPOGraphPass> m_FrameWPOGraphPasses;
        std::vector<uint32_t> m_FrameInstMatIndices;
    };

} // namespace Kite::Passes
