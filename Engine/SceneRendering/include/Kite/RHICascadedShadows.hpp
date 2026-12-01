#pragma once
#include <Kite/CascadedShadowMap.hpp>
#include <Kite/RHIShadowDepthAtlas.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHIBufferRing.hpp>
#include <Kite/RHI/RHITransform.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>

namespace Kite {
    // b4/space0 in ForwardPBR; padding preserves the 256-byte CBV size rule.
    struct alignas(256) RHICascadeConstants {
        glm::mat4 Matrices[4]{glm::mat4(1),glm::mat4(1),glm::mat4(1),glm::mat4(1)};
        glm::vec4 Splits{0};
        glm::vec4 Atlas{0}; // cascade count, reciprocal atlas size, per-tile resolution, near clip
        glm::vec4 Bias{0};  // normalized base, normalized slope, world normal, PCF tap spacing
        glm::vec4 Padding[13]{};
    };
    static_assert(sizeof(RHICascadeConstants)==512);

    // Render-owner object. Prepare only after the owning view frame Begin has
    // waited for its preceding submission; command bindings pin exact generations.
    class RHICascadedShadows {
    public:
        bool Init();
        void Shutdown();
        bool Prepare(const RenderWorld&, const PerspectiveCamera&, const SceneRenderSettings&, MaterialTextureCache&,
                     const ShadowSkinningInputs* skinning = nullptr,
                     const ShadowGPUIndirectInputs* gpuIndirect = nullptr);
        bool DeclareCullPass(RenderGraph& graph, std::string_view pass) const { return m_Depth.DeclareCullPass(graph, pass); }
        bool RecordCull(RHI::RHICommandBuffer& commands) { return m_Depth.RecordCull(commands); }
        bool Record(RHI::RHICommandBuffer&);
        void OnSubmitted(RHI::RHICompletionToken token = RHI::RHIDevice::Get().GetLastSubmittedToken()) {
            m_Depth.OnSubmitted(token);
            m_ReceiverRing.StampAllActiveInUse(token);
        }
        bool DeclareInputs(RenderGraph& graph, std::string_view pass) const { return m_Depth.DeclareInputs(graph, pass); }
        bool IsSupported() const { return m_Supported; }
        bool IsActive() const { return m_CPU.GetFrame().Valid && m_Constants.Atlas.x>0; }
        bool NeedsGPUCull() const { return m_Depth.NeedsGPUCull(); }
        RHI::RHITexture* GetAtlas() { return m_Depth.GetAtlas(); }
        RHI::RHITexture* GetSampledAtlas() { return m_Depth.GetSampledAtlas(); }
        nri::Descriptor* GetSRV() const;
        nri::Descriptor* GetConstantsCBV() const {
            const auto* buf = m_ReceiverRing.GetActiveBuffer();
            return buf ? buf->GetCBV() : nullptr;
        }
        const RHICascadeConstants& GetConstants() const { return m_Constants; }
        const std::string& GetDiagnostic() const { return m_Diagnostic; }
        uint32_t GetDrawCount() const { return m_Depth.GetDrawCount(); }
        uint32_t GetIndirectBatchCount() const { return m_Depth.GetIndirectBatchCount(); }
        uint32_t GetIndirectStaticCasterCount() const { return m_Depth.GetIndirectStaticCasterCount(); }
        const ShadowLODFrameStats& GetLastShadowLODStats() const { return m_Depth.GetLastShadowLODStats(); }
    private:
        CascadedShadowMap m_CPU;
        RHICascadeConstants m_Constants;
        RHIShadowDepthAtlas m_Depth;
        RHI::RHIBufferRing m_ReceiverRing;
        std::string m_Diagnostic;
        bool m_Supported=false;
    };
}
