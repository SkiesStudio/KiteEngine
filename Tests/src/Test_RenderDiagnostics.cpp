#include <Kite/RenderService.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/SceneViewDispatcher.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Entity.hpp>
#include <Kite/Components.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/ViewportDebugDrawSettings.hpp>
#include <Kite/RHIPhysicsDebugRenderer.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

extern bool VerifyProfilerPanelHeaderIsJoltFree();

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

    // 5. Pass group classification, extended RenderDiagnostics fields & 120-frame percentiles (M24-E1.2)
    {
        ok &= Check(Kite::ClassifyRenderPassGroup("ShadowPass") == "Shadow", "ShadowPass -> Shadow");
        ok &= Check(Kite::ClassifyRenderPassGroup("HiZBuild") == "Visibility", "HiZBuild -> Visibility");
        ok &= Check(Kite::ClassifyRenderPassGroup("ClusterLightCull") == "Visibility", "ClusterLightCull -> Visibility");
        ok &= Check(Kite::ClassifyRenderPassGroup("ForwardOpaque") == "Geometry", "ForwardOpaque -> Geometry");
        ok &= Check(Kite::ClassifyRenderPassGroup("GTAOPass") == "Lighting", "GTAOPass -> Lighting");
        ok &= Check(Kite::ClassifyRenderPassGroup("DDGIUpdate") == "GI", "DDGIUpdate -> GI");
        ok &= Check(Kite::ClassifyRenderPassGroup("PlanarReflection") == "Reflection", "PlanarReflection -> Reflection");
        ok &= Check(Kite::ClassifyRenderPassGroup("DecalProject") == "Decal", "DecalProject -> Decal");
        ok &= Check(Kite::ClassifyRenderPassGroup("TransparentAndRefraction") == "Transparent", "TransparentAndRefraction -> Transparent");
        ok &= Check(Kite::ClassifyRenderPassGroup("VFXSimulation") == "VFX", "VFXSimulation -> VFX");
        ok &= Check(Kite::ClassifyRenderPassGroup("PostProcess") == "PostProcess", "PostProcess -> PostProcess");
        ok &= Check(Kite::ClassifyRenderPassGroup("PhysicsDebugOverlay") == "Debug", "PhysicsDebugOverlay -> Debug");
        ok &= Check(Kite::ClassifyRenderPassGroup("NaniteVisualize") == "Debug", "NaniteVisualize -> Debug");
        ok &= Check(Kite::ClassifyRenderPassGroup("VisBufferDAGSelect") == "Visibility", "VisBufferDAGSelect -> Visibility");
        ok &= Check(Kite::ClassifyRenderPassGroup("VisBufferSWRaster") == "Visibility", "VisBufferSWRaster -> Visibility");
        ok &= Check(Kite::ClassifyRenderPassGroup("VisBufferDepthExport") == "Visibility", "VisBufferDepthExport -> Visibility");
        ok &= Check(Kite::ClassifyRenderPassGroup("VisBinClassify") == "Visibility", "VisBinClassify -> Visibility");
        ok &= Check(Kite::ClassifyRenderPassGroup("VisMaterialEvaluate") == "Geometry", "VisMaterialEvaluate -> Geometry");
        ok &= Check(Kite::ClassifyRenderPassGroup("VisDeferredLighting") == "Lighting", "VisDeferredLighting -> Lighting");
        ok &= Check(Kite::ClassifyRenderPassGroup("CustomUnknownStage") == "Other", "CustomUnknownStage -> Other");

        for (uint32_t m = 0u; m < Kite::kNaniteVisualizeModeCount; ++m) {
            const auto mode = static_cast<Kite::NaniteVisualizeMode>(m);
            const char* label = Kite::NaniteVisualizeModeName(mode);
            ok &= Check(label != nullptr && std::string_view(label).size() > 0u,
                        "NaniteVisualizeModeName must return non-empty label for all modes");
        }

        Kite::RenderDiagnostics diag;
        diag.BeginFrame(100ull, 3ull);
        auto& pass0 = diag.BeginPass("ForwardOpaque");
        ok &= Check(pass0.Group == "Geometry", "BeginPass must auto-classify pass group");
        diag.EndPass(Kite::DiagnosticStatus::Success, 1.25, 0.0, Kite::DiagnosticValidity::Unknown,
                     42u, 0u, {}, 7u, 15000ull, 15000ull, 12000ull);
        ok &= Check(diag.ApplyResolvedPassGPUTime("ForwardOpaque", 2.5, Kite::DiagnosticValidity::Valid),
                    "ApplyResolvedPassGPUTime must update matching pass");

        diag.SetFrameGPUTime(3.75, Kite::DiagnosticValidity::Valid, 98ull);
        diag.SetCounters(42u, 3u, 7u, 15000ull, 15000ull, 12000ull);
        diag.SetMemoryTelemetry(100000ull, 200000ull, true, 512ull * 1024ull, 128ull * 1024ull);

        Kite::RenderNaniteDiagnostic nt{};
        nt.Active = true;
        nt.TwoStageResolveActive = true;
        nt.SWRasterActive = true;
        nt.VisualizeMode = Kite::NaniteVisualizeModeName(Kite::NaniteVisualizeMode::Clusters);
        nt.EligibleVisDrawCount = 12u;
        nt.DAGCandidateInstances = 8u;
        nt.VisBufferBytes = 4096ull;
        nt.PagePoolUsedBytes = 1024ull;
        nt.StreamingActive = true;
        diag.SetNaniteDiagnostic(nt);

        const auto& f = diag.GetFrame();
        ok &= Check(f.Passes.size() == 1 &&
                    f.Passes[0].IndirectDrawCalls == 7u &&
                    f.Passes[0].TrianglesSubmitted == 15000ull &&
                    f.Passes[0].TrianglesRendered == 12000ull &&
                    f.Passes[0].PrimitivesSubmitted == 15000ull &&
                    f.Passes[0].GPUValidity == Kite::DiagnosticValidity::Valid &&
                    std::abs(f.Passes[0].GPUTimeMilliseconds - 2.5) < 1e-6,
                    "Extended pass telemetry fields must populate cleanly");
        ok &= Check(f.ResolvedGPUFrameIndex == 98ull &&
                    f.VRAMCommittedBytes == 100000ull &&
                    f.VRAMBudgetBytes == 200000ull &&
                    f.VRAMQueryValid &&
                    std::abs(f.TransientAliasingRatio - 4.0f) < 1e-4f,
                    "Extended frame VRAM, aliasing ratio, and ResolvedGPUFrameIndex must populate cleanly");
        ok &= Check(f.NaniteTelemetry.Active &&
                    f.NaniteTelemetry.TwoStageResolveActive &&
                    f.NaniteTelemetry.SWRasterActive &&
                    f.NaniteTelemetry.VisualizeMode == "Clusters" &&
                    f.NaniteTelemetry.EligibleVisDrawCount == 12u &&
                    f.NaniteTelemetry.StreamingActive,
                    "RenderNaniteDiagnostic telemetry fields must populate cleanly");

        // 150-frame rollover + skipping Unavailable GPU frames in 120-frame percentile window
        for (uint64_t i = 1; i <= 150; ++i) {
            diag.BeginFrame(200ull + i, 3ull);
            const auto gpuVal = (i % 5 == 0) ? Kite::DiagnosticValidity::Unavailable : Kite::DiagnosticValidity::Valid;
            diag.RecordFrameTimingHistory(static_cast<double>(i), static_cast<double>(i) * 0.5, gpuVal);
        }
        const auto& after = diag.GetFrame();
        ok &= Check(after.ResolvedGPUFrameIndex == 98ull && after.GPUValidity == Kite::DiagnosticValidity::Valid,
                    "BeginFrame must preserve ResolvedGPUFrameIndex and GPUValidity across frames");
        ok &= Check(after.CPUPercentiles.SampleCount == 120u &&
                    std::abs(after.CPUPercentiles.Max - 150.0) < 1e-6 &&
                    after.CPUPercentiles.P50 <= after.CPUPercentiles.P95 &&
                    after.CPUPercentiles.P95 <= after.CPUPercentiles.P99 &&
                    after.CPUPercentiles.P99 <= after.CPUPercentiles.Max,
                    "CPU 120-frame percentile rollover must track latest 120 samples monotonically");
        ok &= Check(after.GPUPercentiles.SampleCount == 120u &&
                    std::abs(after.GPUPercentiles.Max - 74.5) < 1e-6 &&
                    after.GPUPercentiles.P50 <= after.GPUPercentiles.P99 &&
                    after.GPUPercentiles.P99 <= after.GPUPercentiles.Max,
                    "GPU percentile window must skip Unavailable GPU frames cleanly");
    }

    // 6. ProfilerPanel.hpp must remain strictly free of Jolt & ImGui headers (M24-E2.1)
    ok &= Check(VerifyProfilerPanelHeaderIsJoltFree(),
                "ProfilerPanel.hpp must compile cleanly with zero Jolt or ImGui transitive includes");

    // 7. ViewportDebugDrawSettings, Zero-Physics Extraction Emitters, PiP Suppression & Dual Buckets (M24-F1)
    {
        Kite::ViewportDebugDrawSettings dbg{};
        ok &= Check(!dbg.Enabled && !dbg.HasAnyOverlayEnabled() && dbg.IsChannelEnabled("NavMesh"),
                    "ViewportDebugDrawSettings default state must be disabled with default extension channels allowed");
        dbg.Enabled = true;
        dbg.ShowEntityBounds = true;
        dbg.SetChannelEnabled("CustomNav", false);
        ok &= Check(dbg.HasAnyOverlayEnabled() && !dbg.IsChannelEnabled("CustomNav") && dbg.IsChannelEnabled("Physics"),
                    "ViewportDebugDrawSettings custom channel filtering must work");

        const auto disabledCfg = Kite::ViewportDebugDrawSettings::Disabled();
        ok &= Check(!disabledCfg.Enabled && !disabledCfg.ShowExtensionDebug && !disabledCfg.IsChannelEnabled("CustomNav"),
                    "ViewportDebugDrawSettings::Disabled must suppress all overlays and extensions on PiP/Preview");

        // Zero-physics Scene extraction (mesh + point light + spot light + reflection probe)
        auto scene = std::make_shared<Kite::Scene>();
        {
            auto eMesh = scene->CreateEntity("Cube");
            auto& tr = eMesh.GetComponent<Kite::TransformComponent>();
            tr.Scale = glm::vec3(2.0f);
            auto& mc = eMesh.AddComponent<Kite::MeshInstance3D>();
            mc.AssetPath = "builtin://cube";

            auto eLight = scene->CreateEntity("PointLight");
            auto& pl = eLight.AddComponent<Kite::PointLightComponent>();
            pl.Radius = 6.0f;

            auto eSpot = scene->CreateEntity("SpotLight");
            auto& sl = eSpot.AddComponent<Kite::SpotLightComponent>();
            sl.Range = 12.0f;

            auto eProbe = scene->CreateEntity("Probe");
            auto& rp = eProbe.AddComponent<Kite::ReflectionProbeComponent>();
            rp.Radius = 8.0f;
        }

        Kite::SceneExtractionOptions opts{};
        opts.DebugDraw.Enabled = true;
        opts.DebugDraw.ShowEntityBounds = true;
        opts.DebugDraw.ShowLightVolumes = true;
        opts.DebugDraw.ShowReflectionProbes = true;
        opts.DebugDraw.DepthTestEnabled = true;
        const Kite::RenderWorld mainWorld = Kite::ExtractRenderWorld(*scene, opts);

        size_t depthCount = 0;
        size_t xrayCount = 0;
        for (const auto& l : mainWorld.DebugLines) {
            if (l.DepthTest) ++depthCount;
            else ++xrayCount;
        }
        ok &= Check(!mainWorld.DebugLines.empty() && depthCount > 0 && xrayCount > 0,
                    "ExtractRenderWorld with zero PhysicsScene must emit both DepthTest and X-Ray DebugLines");

        Kite::SceneExtractionOptions pipOpts{};
        pipOpts.DebugDraw = Kite::ViewportDebugDrawSettings::Disabled();
        const Kite::RenderWorld pipWorld = Kite::ExtractRenderWorld(*scene, pipOpts);
        ok &= Check(pipWorld.DebugLines.empty(),
                    "ExtractRenderWorld with ViewportDebugDrawSettings::Disabled must emit zero debug lines");

        // Dual depth/X-Ray buckets inside RHIPhysicsDebugRenderer without PhysicsScene/PhysicsEngine init
        Kite::RHIPhysicsDebugRenderer lineRenderer;
        lineRenderer.DrawLineSegment({0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.0f}, true);
        lineRenderer.DrawLineSegment({0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 1.0f}, true);
        lineRenderer.DrawLineSegment({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f, 0.0f, 1.0f}, false);
        ok &= Check(lineRenderer.GetLineCount() == 3u &&
                    lineRenderer.GetDepthTestedLineCount() == 2u &&
                    lineRenderer.GetXRayLineCount() == 1u,
                    "RHIPhysicsDebugRenderer must separate depth-tested and X-Ray debug lines independently of physics init");
        lineRenderer.Clear();
    }

    // Verify selective shader cache invalidation & SourceName contract (with no active device)
    {
        Kite::RHI::RHIShaderBytecode shaderTag{};
        shaderTag.SourceName = "DecalProjectCS.hlsl";
        ok &= Check(shaderTag.SourceName == "DecalProjectCS.hlsl",
                    "RHIShaderBytecode::SourceName must store shader filename for selective invalidation");
        const size_t evictedEmpty = Kite::RHI::RHIPipelineCache::Get().InvalidateByShaders({ "DecalProjectCS.hlsl" });
        ok &= Check(evictedEmpty == 0u,
                    "RHIPipelineCache::InvalidateByShaders on empty cache must return 0");
    }

    if (!ok) {
        std::cerr << "KiteRenderDiagnosticsTests: FAIL\n";
        return 1;
    }

    std::cout << "KiteRenderDiagnosticsTests: PASS\n";
    return 0;
}
