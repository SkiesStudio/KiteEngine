#include <Kite/RenderService.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/SceneViewDispatcher.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>

#include <iostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

    template<typename T, typename = void>
    struct IsCompleteType : std::false_type {};

    template<typename T>
    struct IsCompleteType<T, std::void_t<decltype(sizeof(T))>> : std::true_type {};

    static_assert(!IsCompleteType<Kite::RHISceneRenderer>::value,
                  "M24-C3.1: RenderService.hpp must forward-declare RHISceneRenderer without including RHISceneRenderer.hpp");

    bool Check(bool condition, const char* message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    class RecordingPassObserver final : public Kite::IRenderGraphPassObserver {
    public:
        std::vector<std::pair<std::string, std::string>> Events;

        void OnPassBegin(std::string_view passName, const Kite::RHI::RHICommandBuffer&) override {
            Events.emplace_back("begin", std::string(passName));
        }

        void OnPassEnd(std::string_view passName, const Kite::RHI::RHICommandBuffer&) override {
            Events.emplace_back("end", std::string(passName));
        }
    };

} // namespace

int main() {
    bool ok = true;

    // 1. RHICommandCounters default values & ResetCounters() contract
    {
        Kite::RHI::RHICommandCounters empty{};
        ok &= Check(empty.DrawCalls == 0 &&
                    empty.IndirectDrawCalls == 0 &&
                    empty.Dispatches == 0 &&
                    empty.TrianglesSubmitted == 0 &&
                    empty.PrimitivesSubmitted == 0,
                    "RHICommandCounters must default-initialize all fields to zero");

        Kite::RHI::RHICommandBuffer cmd;
        const auto& c0 = cmd.GetCounters();
        ok &= Check(c0.DrawCalls == 0 && c0.IndirectDrawCalls == 0 && c0.Dispatches == 0 &&
                    c0.TrianglesSubmitted == 0 && c0.PrimitivesSubmitted == 0,
                    "RHICommandBuffer::GetCounters must start zeroed");
        cmd.ResetCounters();
        ok &= Check(cmd.GetCounters().DrawCalls == 0, "RHICommandBuffer::ResetCounters must keep counters zeroed");
    }

    // 2. RenderGraph + IRenderGraphPassObserver paired Begin/End callbacks
    {
        Kite::RenderGraph graph;
        RecordingPassObserver observer;
        graph.SetPassObserver(&observer);

        graph.AddPass("Pass0_Cull", {});
        graph.AddPass("Pass1_Opaque", {});
        graph.AddPass("Pass2_Post", {});
        ok &= Check(graph.Compile(false, false), "RenderGraph::Compile(false, false) must succeed on headless passes");

        Kite::RHI::RHICommandBuffer dummyCommands;
        ok &= Check(graph.BeginPass("Pass0_Cull", dummyCommands), "BeginPass(Pass0_Cull) must succeed");
        ok &= Check(graph.BeginPass("Pass1_Opaque", dummyCommands), "BeginPass(Pass1_Opaque) must succeed");
        ok &= Check(graph.BeginPass("Pass2_Post", dummyCommands), "BeginPass(Pass2_Post) must succeed");
        graph.EndRecording();
        ok &= Check(graph.IsComplete(), "RenderGraph::IsComplete must be true after executing all passes");

        const std::vector<std::pair<std::string, std::string>> expected = {
            { "begin", "Pass0_Cull" },
            { "end",   "Pass0_Cull" },
            { "begin", "Pass1_Opaque" },
            { "end",   "Pass1_Opaque" },
            { "begin", "Pass2_Post" },
            { "end",   "Pass2_Post" }
        };
        ok &= Check(observer.Events == expected,
                    "IRenderGraphPassObserver must receive paired OnPassBegin/OnPassEnd events in exact pass order");

        graph.Reset();
    }

    // 3. RenderService stopped-state thread-safe diagnostics & physics debug line count
    {
        auto& service = Kite::RenderService::Get();
        const auto diag = service.GetLastFrameDiagnostics();
        ok &= Check(diag.FrameIndex == 0 && diag.Passes.empty(),
                    "RenderService::GetLastFrameDiagnostics must return empty snapshot when stopped");
        ok &= Check(service.GetPhysicsDebugLineCount() == 0u,
                    "RenderService::GetPhysicsDebugLineCount must return 0 when renderer is stopped");
    }

    // 4. ProfilerFrameIndex defaults & propagation fields on ViewRequest / RenderViewOverrides / ViewDispatchParams
    {
        Kite::ViewRequest req{};
        Kite::RenderViewOverrides ov{};
        Kite::ViewDispatchParams dispatch{};
        ok &= Check(req.ProfilerFrameIndex == 0 && ov.ProfilerFrameIndex == 0 && dispatch.ProfilerFrameIndex == 0,
                    "ProfilerFrameIndex must default-initialize to 0 on request structs");
        req.ProfilerFrameIndex = 42ull;
        ov.ProfilerFrameIndex = req.ProfilerFrameIndex;
        dispatch.ProfilerFrameIndex = req.ProfilerFrameIndex;
        ok &= Check(ov.ProfilerFrameIndex == 42ull && dispatch.ProfilerFrameIndex == 42ull,
                    "ProfilerFrameIndex must propagate cleanly across view dispatch structs");
    }

    if (!ok) {
        std::cerr << "KiteRenderDiagnosticsTests: FAIL\n";
        return 1;
    }

    std::cout << "KiteRenderDiagnosticsTests: PASS\n";
    return 0;
}
