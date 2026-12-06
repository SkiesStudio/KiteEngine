#pragma once

#include <Kite/Export.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/ViewContext.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Kite {

    class RenderFrameBlackboard;

    enum class RenderPassStatus : uint8_t {
        Supported,
        Disabled,
        Fallback,
        Failed
    };

    struct RenderPassResult {
        RenderPassStatus Status = RenderPassStatus::Supported;
        std::string Diagnostic;
        explicit operator bool() const { return Status != RenderPassStatus::Failed; }
        static RenderPassResult Failed(std::string diagnostic) { return {RenderPassStatus::Failed, std::move(diagnostic)}; }
        static RenderPassResult Fallback(std::string diagnostic) { return {RenderPassStatus::Fallback, std::move(diagnostic)}; }
    };

    struct RenderPassCapabilities {
        bool NativeRHI = false;
        bool Compute = false;
        bool StorageTextures = false;
        bool Timestamps = false;
        bool RayTracing = false;
        bool IndexedIndirect = false;
        bool DrawIndirectCount = false;
        bool VisibilityBuffer = false;
        bool BindlessMaterials = false;
        bool MeshShaders = false;
        bool ClusteredForwardPlus = false;
    };

    class IRenderPassTimestampSink {
    public:
        virtual ~IRenderPassTimestampSink() = default;
        virtual void OnBeginGraphPass(std::string_view name) = 0;
        virtual void OnEndGraphPass() = 0;
    };

    struct RenderPassContext {
        const RenderWorld* World = nullptr;
        const PerspectiveCamera* Camera = nullptr;
        const SceneRenderSettings* Settings = nullptr;
        ViewContext* View = nullptr;
        RenderGraph* Graph = nullptr;
        RHI::RHICommandBuffer* Commands = nullptr;
        RenderPassCapabilities Capabilities;
        IRenderPassTimestampSink* TimestampSink = nullptr;
        RenderFrameBlackboard* Blackboard = nullptr;
    };

    class IRenderPass {
    public:
        virtual ~IRenderPass() = default;
        virtual const char* GetName() const = 0;
        // Disabled is a Configure decision, before this pass declares graph work.
        // Later phases must execute the declared work or return Failed/Fallback.
        virtual RenderPassResult Configure(const RenderPassContext& context) = 0;
        virtual void Declare(RenderGraph& graph) = 0;
        virtual RenderPassResult Prepare(const RenderPassContext& context) = 0;
        virtual RenderPassResult Record(const RenderPassContext& context) = 0;
        virtual void Finalize(const RenderPassContext& context, const RenderPassResult& result) = 0;
    };

    // Adapter used while the existing renderer body is migrated group by group.
    // The scheduler owns ordering and result handling; the callback owns only the
    // legacy implementation details of one named group.
    class CallbackRenderPass final : public IRenderPass {
    public:
        using Callback = std::function<RenderPassResult(const RenderPassContext&)>;
        using DeclareCallback = std::function<void(RenderGraph&)>;

        KITE_API CallbackRenderPass(std::string name, Callback prepare = {}, Callback record = {},
                                    DeclareCallback declare = {}, Callback configure = {});
        const char* GetName() const override { return m_Name.c_str(); }
        RenderPassResult Configure(const RenderPassContext& context) override { return m_Configure ? m_Configure(context) : RenderPassResult{}; }
        void Declare(RenderGraph& graph) override { if (m_Declare) m_Declare(graph); }
        RenderPassResult Prepare(const RenderPassContext& context) override { return m_Prepare ? m_Prepare(context) : RenderPassResult{}; }
        RenderPassResult Record(const RenderPassContext& context) override { return m_Record ? m_Record(context) : RenderPassResult{}; }
        void Finalize(const RenderPassContext&, const RenderPassResult&) override {}

    private:
        std::string m_Name;
        Callback m_Configure;
        Callback m_Prepare;
        Callback m_Record;
        DeclareCallback m_Declare;
    };

    struct RenderPassSchedulerTimings {
        double ConfigureMs = 0.0;
        double DeclareMs = 0.0;
        double PrepareMs = 0.0;
        double CompileMs = 0.0;
        double RecordMs = 0.0;
        double FinalizeMs = 0.0;
        std::string SlowestPreparePass;
        double SlowestPrepareMs = 0.0;
        std::string SlowestRecordPass;
        double SlowestRecordMs = 0.0;
    };

    class RenderPassScheduler {
    public:
        KITE_API void Clear();
        KITE_API void Add(std::unique_ptr<IRenderPass> pass);
        KITE_API void AddBorrowed(IRenderPass& pass);
        size_t Size() const { return m_Passes.size(); }
        KITE_API std::vector<std::string> GetPassNames() const;
        KITE_API RenderPassResult Configure(const RenderPassContext& context);
        KITE_API void Declare(RenderGraph& graph);
        KITE_API RenderPassResult Prepare(const RenderPassContext& context);
        KITE_API RenderPassResult Record(const RenderPassContext& context);
        KITE_API void Finalize(const RenderPassContext& context, const RenderPassResult& result);
        // Execute a frame's complete lifecycle and release all pass callbacks
        // before returning, including failure paths. Submission belongs to ViewContext.
        KITE_API RenderPassResult Execute(const RenderPassContext& context, bool strictPhysicalResources = false,
                                          bool validateBindings = true);
        const std::string& GetDiagnostic() const { return m_Diagnostic; }
        const RenderPassSchedulerTimings& GetLastTimings() const { return m_LastTimings; }

    private:
        template<class Fn> RenderPassResult Run(Fn&& fn, const RenderPassContext& context, bool configuring = false);
        std::vector<IRenderPass*> m_Passes;
        std::vector<std::unique_ptr<IRenderPass>> m_OwnedPasses;
        std::vector<bool> m_Disabled;
        std::vector<std::pair<size_t, size_t>> m_PassGraphRanges;
        std::string m_Diagnostic;
        RenderPassSchedulerTimings m_LastTimings{};
    };

}
