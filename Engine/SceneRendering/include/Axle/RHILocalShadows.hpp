#pragma once
#include <Axle/RHIShadowDepthAtlas.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/RHI/RHIBufferRing.hpp>
namespace Axle {
    struct alignas(256) RHILocalShadowConstants {
        glm::mat4 Matrices[16]{};
        glm::vec4 Tiles[16]{},Bias[16]{};
        glm::ivec4 LightViews[8]{}; // First 16 point GPU slots, then 16 spots. -1 = unshadowed.
        glm::vec4 Atlas{0}; // Reciprocal size, active view count.
        glm::vec4 Padding[7]{};
    };
    static_assert(sizeof(RHILocalShadowConstants)==1792);
    class RHILocalShadows {
    public:
        bool Init();
        void Shutdown();
        bool Prepare(const RenderWorld&,const PerspectiveCamera&,const SceneRenderSettings&,MaterialTextureCache&,
                     const ShadowSkinningInputs* skinning=nullptr,
                     const ShadowGPUIndirectInputs* gpuIndirect=nullptr);
        bool DeclareCullPass(RenderGraph& graph, std::string_view pass) const { return m_Depth.DeclareCullPass(graph, pass); }
        bool RecordCull(RHI::RHICommandBuffer& commands) { return m_Depth.RecordCull(commands); }
        bool Record(RHI::RHICommandBuffer& commands){return m_Depth.Record(commands);}
        void OnSubmitted(RHI::RHICompletionToken token = RHI::RHIDevice::Get().GetLastSubmittedToken()){
            m_Depth.OnSubmitted(token);
            m_ReceiverRing.StampAllActiveInUse(token);
        }
        bool NeedsRender() const {return m_Depth.NeedsRender();}
        bool NeedsGPUCull() const {return m_Depth.NeedsGPUCull();}
        bool DeclareInputs(RenderGraph& graph, std::string_view pass) const { return m_Depth.DeclareInputs(graph, pass); }
        bool IsSupported() const {return m_Depth.IsSupported();}
        bool IsActive() const {return m_Depth.IsActive();}
        RHI::RHITexture* GetSampledAtlas() const {return m_Depth.GetSampledAtlas();}
        RHI::RHITexture* GetAtlas() const {return m_Depth.GetAtlas();}
        nri::Descriptor* GetSRV() const {return m_Depth.GetSRV();}
        nri::Descriptor* GetConstantsCBV() const {
            const auto* buf = m_ReceiverRing.GetActiveBuffer();
            return buf ? buf->GetCBV() : nullptr;
        }
        const LocalShadowFrame& GetFrame() const {return m_Frame;}
        const std::string& GetDiagnostic() const {return m_Diagnostic;}
        uint32_t GetDrawCount() const {return m_Depth.GetDrawCount();}
        uint32_t GetIndirectBatchCount() const {return m_Depth.GetIndirectBatchCount();}
        uint32_t GetIndirectStaticCasterCount() const {return m_Depth.GetIndirectStaticCasterCount();}
        const ShadowLODFrameStats& GetLastShadowLODStats() const {return m_Depth.GetLastShadowLODStats();}
    private:
        RHIShadowDepthAtlas m_Depth;
        RHI::RHIBufferRing m_ReceiverRing;
        RHILocalShadowConstants m_Constants;
        LocalShadowFrame m_Frame;
        std::string m_Diagnostic;
    };
}
