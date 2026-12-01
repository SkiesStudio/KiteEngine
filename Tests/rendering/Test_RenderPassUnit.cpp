#include "RenderTestCommon.hpp"
#include "../../Engine/SceneRendering/src/Passes/GTAOPass.hpp"
#include "../../Engine/SceneRendering/src/Passes/HiZGenerationPass.hpp"
#include "../../Engine/SceneRendering/src/Passes/PlanarReflectionPass.hpp"
#include "../../Engine/SceneRendering/src/Passes/ReflectionCapturePass.hpp"
#include "../../Engine/SceneRendering/src/Passes/ScreenSpaceReflectionPass.hpp"
#include "../../Engine/SceneRendering/src/Passes/SubsurfaceScatteringPass.hpp"
#include "../../Engine/SceneRendering/src/Passes/FroxelFogPass.hpp"
#include "../../Engine/SceneRendering/src/Passes/DDGIPass.hpp"
#include "../../Engine/SceneRendering/src/Passes/PostProcessPass.hpp"
#include "../../Engine/SceneRendering/src/Passes/ShadowPass.hpp"
#include "../../Engine/SceneRendering/src/Passes/SceneDrawListBuilder.hpp"
#include "../../Engine/SceneRendering/src/Passes/GeometrySurfacePass.hpp"
#include "../../Engine/SceneRendering/src/Passes/EnvironmentCoordinator.hpp"
#include "../../Engine/SceneRendering/src/Passes/CaptureCoordinator.hpp"
#include "../../Engine/SceneRendering/src/Passes/ForwardOpaquePass.hpp"
#include "../../Engine/SceneRendering/src/Passes/TransparentAndRefractionPass.hpp"
#include "../../Engine/SceneRendering/src/Passes/SkyboxAndResolvePass.hpp"
#include <Kite/CustomMaterialProgram.hpp>
#include <Kite/LocalShadowMap.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <filesystem>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderPass.hpp>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <type_traits>

namespace {
    class TracedPass final : public Kite::IRenderPass {
    public:
        TracedPass(std::string name, std::vector<std::string>& events, std::shared_ptr<int> owner = {})
            : Name(std::move(name)), Events(events), Owner(std::move(owner)) {}
        const char* GetName() const override { return Name.c_str(); }
        Kite::RenderPassResult Configure(const Kite::RenderPassContext&) override {
            Events.push_back(Name + ":configure");
            if (ThrowAt == 0) throw std::runtime_error("configure interrupted");
            return ConfigureResult;
        }
        void Declare(Kite::RenderGraph& graph) override {
            Events.push_back(Name + ":declare");
            if (ThrowAt == 1) throw std::runtime_error("declare interrupted");
            if (InvalidRead) {
                const auto undefined = graph.Import("undefined", nullptr);
                graph.AddPass(Name, {{undefined, Kite::RHI::RHIResourceLayout::ShaderResource}});
            } else graph.AddPass(Name, {});
        }
        Kite::RenderPassResult Prepare(const Kite::RenderPassContext&) override {
            Events.push_back(Name + ":prepare");
            if (ThrowAt == 2) throw std::runtime_error("prepare interrupted");
            return PrepareResult;
        }
        Kite::RenderPassResult Record(const Kite::RenderPassContext&) override {
            Events.push_back(Name + ":record");
            if (ThrowAt == 3) throw std::runtime_error("record interrupted");
            return RecordResult;
        }
        void Finalize(const Kite::RenderPassContext&, const Kite::RenderPassResult& result) override {
            Events.push_back(Name + ":finalize:" + std::to_string(static_cast<int>(result.Status)));
        }
        Kite::RenderPassResult ConfigureResult, PrepareResult, RecordResult;
        bool InvalidRead = false;
        int ThrowAt = -1;
    private:
        std::string Name;
        std::vector<std::string>& Events;
        std::shared_ptr<int> Owner;
    };
}

bool RunRenderPassUnitTests() {
    using namespace Kite;
    std::cout << "  [RenderPass] Running pass lifecycle and orchestration tests...\n";
    RenderPassScheduler scheduler;
    std::vector<std::string> events;
    RenderPassContext context;
    RenderGraph graph;
    context.Graph = &graph;
    auto owner = std::make_shared<int>(42);
    std::weak_ptr<int> lifetime = owner;
    scheduler.Add(std::make_unique<TracedPass>("Opaque", events, owner));
    scheduler.Add(std::make_unique<TracedPass>("Post", events, owner));
    owner.reset();
    RENDER_CHECK(scheduler.GetPassNames() == std::vector<std::string>({"Opaque", "Post"}),
        "schedule preserves explicit order");
    const auto success = scheduler.Execute(context);
    RENDER_CHECK(success.Status == RenderPassStatus::Supported && scheduler.Size() == 0 && lifetime.expired(),
        "successful execution releases every frame capture before returning");
    RENDER_CHECK(events == std::vector<std::string>({
        "Opaque:configure", "Post:configure", "Opaque:declare", "Post:declare",
        "Opaque:prepare", "Post:prepare", "Opaque:record", "Post:record",
        "Opaque:finalize:0", "Post:finalize:0"}),
        "all lifecycle phases use the same order and finalize once");

    for (int phase = 0; phase < 4; ++phase) {
        events.clear(); graph.Reset();
        owner = std::make_shared<int>(phase); lifetime = owner;
        auto first = std::make_unique<TracedPass>("Failing", events, owner);
        if (phase == 0) first->ConfigureResult = RenderPassResult::Failed("configure failure");
        if (phase == 1) first->InvalidRead = true;
        if (phase == 2) first->PrepareResult = RenderPassResult::Failed("prepare failure");
        if (phase == 3) first->RecordResult = RenderPassResult::Failed("record failure");
        scheduler.Add(std::move(first));
        scheduler.Add(std::make_unique<TracedPass>("Later", events, owner));
        owner.reset();
        const auto result = scheduler.Execute(context);
        RENDER_CHECK(!result && scheduler.Size() == 0 && lifetime.expired() && !scheduler.GetDiagnostic().empty(),
            "configure/compile/prepare/record failures retain diagnostics and release captures");
        RENDER_CHECK(events.size() >= 3 && events[events.size()-2] == "Failing:finalize:3" &&
            events.back() == "Later:finalize:3", "failure finalizes every adapter exactly once");
        RENDER_CHECK(std::find(events.begin(), events.end(), "Later:record") == events.end(),
            "failed execution never records subsequent passes");
        if (phase < 3) RENDER_CHECK(std::find(events.begin(), events.end(), "Failing:record") == events.end(),
            "preparation and graph rejection record no commands");
    }

    for (int phase = 0; phase < 4; ++phase) {
        events.clear(); graph.Reset();
        owner = std::make_shared<int>(phase); lifetime = owner;
        auto throwing = std::make_unique<TracedPass>("Throwing", events, owner);
        throwing->ThrowAt = phase;
        scheduler.Add(std::move(throwing));
        owner.reset();
        bool caught = false;
        try { scheduler.Execute(context); } catch (const std::runtime_error&) { caught = true; }
        RENDER_CHECK(caught && scheduler.Size() == 0 && lifetime.expired() && events.back() == "Throwing:finalize:3",
            "exceptions in every lifecycle phase finalize as failed and release captures");
    }
    for (bool inPrepare : {false, true}) {
        events.clear(); graph.Reset();
        auto lateDisabled = std::make_unique<TracedPass>("LateDisabled", events);
        (inPrepare ? lateDisabled->PrepareResult : lateDisabled->RecordResult) = {RenderPassStatus::Disabled, "too late"};
        scheduler.Add(std::move(lateDisabled));
        RENDER_CHECK(!scheduler.Execute(context) && scheduler.GetDiagnostic().find("LateDisabled") != std::string::npos &&
            events.back() == "LateDisabled:finalize:3", "late disabling cannot skip already-declared graph work");
    }

    events.clear(); graph.Reset();
    auto disabled = std::make_unique<TracedPass>("Disabled", events);
    disabled->ConfigureResult = {RenderPassStatus::Disabled, "feature disabled"};
    disabled->InvalidRead = true;
    scheduler.Add(std::move(disabled));
    auto fallback = std::make_unique<TracedPass>("Fallback", events);
    fallback->ConfigureResult = RenderPassResult::Fallback("portable path");
    scheduler.Add(std::move(fallback));
    const auto fallbackResult = scheduler.Execute(context);
    RENDER_CHECK(fallbackResult.Status == RenderPassStatus::Fallback && fallbackResult.Diagnostic == "portable path",
        "fallback result survives later successful lifecycle phases");
    RENDER_CHECK(events == std::vector<std::string>({
        "Disabled:configure", "Fallback:configure", "Fallback:declare", "Fallback:prepare", "Fallback:record",
        "Disabled:finalize:2", "Fallback:finalize:2"}),
        "disabled passes skip declare/prepare/record, while fallback remains executable");

    graph.Reset(); owner = std::make_shared<int>(7); lifetime = owner;
    scheduler.Add(std::make_unique<CallbackRenderPass>("Adapter", CallbackRenderPass::Callback{},
        [owner](const RenderPassContext&) { return RenderPassResult{}; },
        [](RenderGraph& g) { g.AddPass("Adapter", {}); }));
    owner.reset();
    RENDER_CHECK(static_cast<bool>(scheduler.Execute(context)) && lifetime.expired(),
        "legacy callback adapter releases borrowed frame owners after execution");
    graph.Reset();
    bool recordedInvalidInputs = false;
    scheduler.Add(std::make_unique<CallbackRenderPass>("PreparedInputs",
        [](const RenderPassContext& ctx) {
            ctx.Graph->DeclareRead("declared", nullptr);
            return RenderPassResult{};
        },
        [&](const RenderPassContext&) { recordedInvalidInputs = true; return RenderPassResult{}; },
        [](RenderGraph& g) { g.AddPass("declared", {}); }));
    RENDER_CHECK(!scheduler.Execute(context) && !recordedInvalidInputs,
        "preparation input errors are compiled and rejected before any recording");
    context.Graph = nullptr;
    scheduler.Add(std::make_unique<CallbackRenderPass>("MissingGraph"));
    RENDER_CHECK(!scheduler.Execute(context) && scheduler.Size() == 0 &&
        scheduler.GetDiagnostic() == "missing render graph", "missing graph rejects and clears frame schedule");

    // U11-B1: Stateful Group-1 passes conform to IRenderPass, reject uninitialized execution safely,
    // and retain zero friend-class coupling inside RHISceneRenderer.hpp.
    static_assert(std::is_base_of_v<IRenderPass, Passes::HiZGenerationPass>, "HiZGenerationPass implements IRenderPass");
    static_assert(std::is_base_of_v<IRenderPass, Passes::GTAOPass>, "GTAOPass implements IRenderPass");
    static_assert(std::is_base_of_v<IRenderPass, Passes::ScreenSpaceReflectionPass>, "ScreenSpaceReflectionPass implements IRenderPass");
    static_assert(std::is_base_of_v<IRenderPass, Passes::PlanarReflectionPass>, "PlanarReflectionPass implements IRenderPass");
    static_assert(std::is_base_of_v<IRenderPass, Passes::ReflectionCapturePass>, "ReflectionCapturePass implements IRenderPass");
    {
        RenderPassScheduler group1Scheduler;
        RenderGraph group1Graph;
        RenderPassContext group1Ctx;
        group1Ctx.Graph = &group1Graph;
        group1Ctx.Capabilities = {true, true, true, false, false};
        group1Scheduler.Add(std::make_unique<Passes::HiZGenerationPass>());
        group1Scheduler.Add(std::make_unique<Passes::GTAOPass>());
        group1Scheduler.Add(std::make_unique<Passes::ScreenSpaceReflectionPass>());
        group1Scheduler.Add(std::make_unique<Passes::PlanarReflectionPass>());
        group1Scheduler.Add(std::make_unique<Passes::ReflectionCapturePass>());
        const auto uninitResult = group1Scheduler.Execute(group1Ctx);
        RENDER_CHECK(!uninitResult && group1Scheduler.Size() == 0 &&
            group1Scheduler.GetDiagnostic().find("not initialized") != std::string::npos,
            "U11-B1: uninitialized stateful Group-1 passes fail Configure cleanly before graph/record");

#ifdef KITE_SCENE_RENDERER_HEADER_PATH
        std::ifstream rendererHeader(KITE_SCENE_RENDERER_HEADER_PATH);
        std::stringstream rendererHeaderBuf;
        rendererHeaderBuf << rendererHeader.rdbuf();
        const std::string headerText = rendererHeaderBuf.str();
        RENDER_CHECK(!headerText.empty(), "RHISceneRenderer.hpp readable for U11-B1 friend audit");
        RENDER_CHECK(
            headerText.find("friend class Passes::HiZGenerationPass;") == std::string::npos &&
            headerText.find("friend class Passes::GTAOPass;") == std::string::npos &&
            headerText.find("friend class Passes::ScreenSpaceReflectionPass;") == std::string::npos &&
            headerText.find("friend class Passes::PlanarReflectionPass;") == std::string::npos &&
            headerText.find("friend class Passes::ReflectionCapturePass;") == std::string::npos &&
            headerText.find("friend class Passes::SubsurfaceScatteringPass;") == std::string::npos &&
            headerText.find("friend class Passes::FroxelFogPass;") == std::string::npos &&
            headerText.find("friend class Passes::DDGIPass;") == std::string::npos &&
            headerText.find("friend class Passes::PostProcessPass;") == std::string::npos &&
            headerText.find("friend class ") == std::string::npos,
            "U11-B2: RHISceneRenderer declares zero friend-class grants for passes");
#endif
    }

    // U11-B2: Group-2 stateful pass contracts & removal of per-frame TAA pool re-initialization.
    static_assert(std::is_base_of_v<IRenderPass, Passes::SubsurfaceScatteringPass>,
                  "SubsurfaceScatteringPass implements IRenderPass");
    static_assert(std::is_base_of_v<IRenderPass, Passes::FroxelFogPass>,
                  "FroxelFogPass implements IRenderPass");
    static_assert(std::is_base_of_v<IRenderPass, Passes::DDGIPass>,
                  "DDGIPass implements IRenderPass");
    static_assert(std::is_base_of_v<IRenderPass, Passes::PostProcessPass>,
                  "PostProcessPass implements IRenderPass");
    {
        RenderPassScheduler group2Scheduler;
        RenderGraph group2Graph;
        RenderPassContext group2Ctx;
        group2Ctx.Graph = &group2Graph;
        group2Ctx.Capabilities = {true, true, true, false, false};
        auto* sssPtr = new Passes::SubsurfaceScatteringPass();
        auto* fogPtr = new Passes::FroxelFogPass();
        auto* ddgiPtr = new Passes::DDGIPass();
        auto* postPtr = new Passes::PostProcessPass();
        RENDER_CHECK(!sssPtr->IsInitialized() && !fogPtr->IsInitialized() &&
                     !ddgiPtr->IsInitialized() && !postPtr->IsInitialized(),
                     "Group-2 passes report uninitialized prior to Init()");
        group2Scheduler.Add(std::unique_ptr<IRenderPass>(sssPtr));
        group2Scheduler.Add(std::unique_ptr<IRenderPass>(fogPtr));
        group2Scheduler.Add(std::unique_ptr<IRenderPass>(ddgiPtr));
        group2Scheduler.Add(std::unique_ptr<IRenderPass>(postPtr));
        const RenderPassResult uninitRes = group2Scheduler.Execute(group2Ctx);
        RENDER_CHECK(!uninitRes && uninitRes.Status == RenderPassStatus::Failed,
                     "U11-B2: Uninitialized Group-2 pass fails cleanly inside scheduler");

#ifdef KITE_SCENE_RENDERER_HEADER_PATH
        const std::filesystem::path passesSrcPath =
            std::filesystem::path(KITE_SCENE_RENDERER_HEADER_PATH)
                .parent_path().parent_path().parent_path() / "src" / "RHISceneRendererPasses.cpp";
        std::ifstream passesIn(passesSrcPath);
        RENDER_CHECK(passesIn.is_open(), "U11-B2 locates RHISceneRendererPasses.cpp for static audit");
        std::string passesText((std::istreambuf_iterator<char>(passesIn)), std::istreambuf_iterator<char>());
        RENDER_CHECK(passesText.find("m_TAADescriptorPool.Init") == std::string::npos,
                     "U11-B2 removes per-frame m_TAADescriptorPool.Init re-initialization");
#endif
    }

    // U11-B3: Core pass extraction (ShadowPass, SceneDrawListBuilder, GeometrySurfacePass, CustomProgramCache helpers).
    static_assert(std::is_base_of_v<IRenderPass, Passes::ShadowPass>, "ShadowPass implements IRenderPass");
    static_assert(std::is_base_of_v<IRenderPass, Passes::GeometrySurfacePass>, "GeometrySurfacePass implements IRenderPass");
    {
        const CustomProgramKey k1 = CustomProgramCache::MakeProgramKey("Shaders/Materials/Sample.hlsl", RHI::RHIType::Vulkan);
        const CustomProgramKey k2 = CustomProgramCache::MakeProgramKey("Shaders\\Materials\\Sample.hlsl", RHI::RHIType::Vulkan);
        RENDER_CHECK(!k1.ShaderPath.empty() && k1.Backend == RHI::RHIType::Vulkan && k1 == k2,
                     "U11-B3: CustomProgramCache::MakeProgramKey normalizes shader paths identically");

        CustomProgramCache cache;
        std::unordered_map<CustomProgramKey, std::string, CustomProgramKeyHash> frameFingerprints;
        CustomProgramKey outKey;
        const SelectedProgram emptySel = cache.SelectDrawProgram("", RHI::RHIType::Direct3D12, frameFingerprints, &outKey);
        RENDER_CHECK(emptySel.Kind == ProgramSelectionKind::BuiltIn && cache.GetFingerprintScanCountForDiagnostics() == 0,
                     "U11-B3: SelectDrawProgram returns BuiltIn for empty path without fingerprint scans");

        const RHISceneRenderer::CustomPipelineKey aliasKey{42ull, nri::Format::RGBA8_UNORM, nri::Format::D32_SFLOAT, 1, SurfaceType::Opaque, CullMode::None, true};
        std::unordered_map<RHISceneRenderer::CustomPipelineKey, int, RHISceneRenderer::CustomPipelineKeyHash> keyMap;
        keyMap.emplace(aliasKey, 1);
        RENDER_CHECK(keyMap.at(aliasKey) == 1, "U11-B3: RHISceneRenderer::CustomPipelineKey compatibility alias works");

        Passes::SceneDrawListBuilder builder;
        RENDER_CHECK(!builder.IsInitialized(), "U11-B3: SceneDrawListBuilder starts uninitialized");

        RenderPassScheduler coreScheduler;
        RenderGraph coreGraph;
        RenderPassContext coreCtx;
        coreCtx.Graph = &coreGraph;
        coreCtx.Capabilities = {true, true, true, false, false};
        auto shadowPass = std::make_unique<Passes::ShadowPass>();
        auto geoPass = std::make_unique<Passes::GeometrySurfacePass>();
        RENDER_CHECK(!shadowPass->IsInitialized() && !geoPass->IsInitialized(),
                     "U11-B3: ShadowPass and GeometrySurfacePass start uninitialized");
        coreScheduler.Add(std::move(shadowPass));
        coreScheduler.Add(std::move(geoPass));
        const RenderPassResult coreUninit = coreScheduler.Execute(coreCtx);
        RENDER_CHECK(!coreUninit && coreUninit.Status == RenderPassStatus::Failed,
                     "U11-B3: Uninitialized ShadowPass / GeometrySurfacePass fail Configure cleanly");

#ifdef KITE_SCENE_RENDERER_HEADER_PATH
        const std::filesystem::path headerPath(KITE_SCENE_RENDERER_HEADER_PATH);
        std::ifstream headerIn(headerPath);
        std::string headerText((std::istreambuf_iterator<char>(headerIn)), std::istreambuf_iterator<char>());
        RENDER_CHECK(
            headerText.find("m_CascadedShadows;") == std::string::npos &&
            headerText.find("m_LocalShadows;") == std::string::npos &&
            headerText.find("m_MaterialDraws;") == std::string::npos &&
            headerText.find("m_CustomDraws;") == std::string::npos &&
            headerText.find("m_VelocityBgPipeline;") == std::string::npos &&
            headerText.find("m_SurfaceNormalPixelShader;") == std::string::npos &&
            headerText.find("m_ShadowPass;") != std::string::npos &&
            headerText.find("m_DrawListBuilder;") != std::string::npos &&
            headerText.find("m_GeometrySurfacePass;") != std::string::npos,
            "U11-B3: RHISceneRenderer delegates shadow/draw-list/geometry state to extracted owners");

        const std::filesystem::path passesSrcDir = headerPath.parent_path().parent_path().parent_path() / "src";
        const std::filesystem::path passesDir = passesSrcDir / "Passes";
        auto readFileText = [](const std::filesystem::path& path) {
            std::ifstream in(path);
            return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        };
        const std::filesystem::path passesCppPath = passesSrcDir / "RHISceneRendererPasses.cpp";
        const std::string passesCppText = readFileText(passesCppPath);
        const std::string forwardPassText = readFileText(passesDir / "ForwardOpaquePass.cpp");
        const std::string frameStateText = readFileText(passesDir / "SceneFrameState.cpp");
        const std::string geometryPassText = readFileText(passesDir / "GeometrySurfacePass.cpp");
        RENDER_CHECK(
            passesCppText.find("struct DrawItem") == std::string::npos &&
            forwardPassText.find("DeclareShadowAtlases") != std::string::npos &&
            frameStateText.find("BuildQueues") != std::string::npos &&
            geometryPassText.find("RecordMotionVectors") != std::string::npos &&
            geometryPassText.find("RecordReactiveMask") != std::string::npos,
            "U11-B3: Extracted passes delegate shadow, draw-list, and geometry surface passes");

        // U11-B4: Dissolve CallbackRenderPass & PassRecordOps; extract core scene passes & coordinators.
        RENDER_CHECK(
            headerText.find("friend ") == std::string::npos &&
            headerText.find("m_PipelineLayout;") == std::string::npos &&
            headerText.find("m_Pipeline;") == std::string::npos &&
            headerText.find("m_PipelineHDR;") == std::string::npos &&
            headerText.find("m_DescriptorPool;") == std::string::npos &&
            headerText.find("m_Environment;") == std::string::npos &&
            headerText.find("m_CaptureTargets;") == std::string::npos &&
            headerText.find("m_CaptureSession;") == std::string::npos &&
            headerText.find("m_PlanarSession;") == std::string::npos &&
            headerText.find("m_EnvironmentCoordinator;") != std::string::npos &&
            headerText.find("m_CaptureCoordinator;") != std::string::npos &&
            headerText.find("m_ForwardOpaquePass;") != std::string::npos &&
            headerText.find("m_TransparentAndRefractionPass;") != std::string::npos &&
            headerText.find("m_SkyboxAndResolvePass;") != std::string::npos,
            "U11-B4: RHISceneRenderer.hpp is a friendless thin facade delegating core scene passes and coordinators");

        RENDER_CHECK(
            passesCppText.find("CallbackRenderPass") == std::string::npos &&
            passesCppText.find("PassRecordOps") == std::string::npos &&
            passesCppText.find("addPass(") == std::string::npos &&
            passesCppText.find("AddBorrowed(*m_ForwardOpaquePass)") != std::string::npos &&
            passesCppText.find("AddBorrowed(*m_TransparentAndRefractionPass)") != std::string::npos &&
            passesCppText.find("AddBorrowed(m_SkyboxAndResolvePass->ParticlesAndResolveStage())") != std::string::npos &&
            passesCppText.find("AddBorrowed(m_SkyboxAndResolvePass->ExportStage())") != std::string::npos,
            "U11-B4: RHISceneRendererPasses.cpp schedules extracted IRenderPass objects via AddBorrowed without CallbackRenderPass");

        RENDER_CHECK(!std::filesystem::exists(passesDir / "PassRecordOps.hpp"),
                     "U11-B4: PassRecordOps.hpp is retired and deleted");
        bool legacyPassOpFound = false;
        for (const auto& entry : std::filesystem::directory_iterator(passesDir)) {
            if (!entry.is_regular_file()) continue;
            const std::string ext = entry.path().extension().string();
            if (ext != ".hpp" && ext != ".cpp") continue;
            const std::string txt = readFileText(entry.path());
            if (txt.find("PassRecordOps") != std::string::npos ||
                txt.find("StandalonePassOpState") != std::string::npos ||
                txt.find("MakeStandalonePassOps") != std::string::npos) {
                legacyPassOpFound = true;
                break;
            }
        }
        RENDER_CHECK(!legacyPassOpFound,
                     "U11-B4: Zero PassRecordOps/StandalonePassOpState/MakeStandalonePassOps symbols remain in Engine/SceneRendering/src/Passes");
#endif
    }

    {
        static_assert(std::is_base_of_v<IRenderPass, Passes::ForwardOpaquePass>, "ForwardOpaquePass implements IRenderPass");
        static_assert(std::is_base_of_v<IRenderPass, Passes::ForwardOpaquePass::LightingAndShadowsStagePass>,
                      "LightingAndShadowsStagePass implements IRenderPass");
        static_assert(std::is_base_of_v<IRenderPass, Passes::TransparentAndRefractionPass>,
                      "TransparentAndRefractionPass implements IRenderPass");
        static_assert(std::is_base_of_v<IRenderPass, Passes::SkyboxAndResolvePass::ParticlesAndResolveStagePass>,
                      "ParticlesAndResolveStagePass implements IRenderPass");
        static_assert(std::is_base_of_v<IRenderPass, Passes::SkyboxAndResolvePass::PhysicsDebugOverlayStagePass>,
                      "PhysicsDebugOverlayStagePass implements IRenderPass");
        static_assert(std::is_base_of_v<IRenderPass, Passes::SkyboxAndResolvePass::ExportStagePass>,
                      "ExportStagePass implements IRenderPass");

        Passes::ForwardOpaquePass forwardPass;
        Passes::TransparentAndRefractionPass transparentPass;
        Passes::SkyboxAndResolvePass skyboxPass;
        Passes::EnvironmentCoordinator envCoordinator;
        Passes::CaptureCoordinator captureCoordinator;
        RENDER_CHECK(!forwardPass.IsInitialized() && !skyboxPass.IsInitialized(),
                     "U11-B4: ForwardOpaquePass and SkyboxAndResolvePass start uninitialized");

        RenderPassScheduler borrowedScheduler;
        RenderGraph borrowedGraph;
        RenderPassContext borrowedCtx;
        borrowedCtx.Graph = &borrowedGraph;
        borrowedCtx.Capabilities = {true, true, true, false, false};
        borrowedScheduler.AddBorrowed(forwardPass.LightingAndShadowsStage());
        const RenderPassResult uninitFwd = borrowedScheduler.Execute(borrowedCtx);
        RENDER_CHECK(!uninitFwd && uninitFwd.Status == RenderPassStatus::Failed && borrowedScheduler.Size() == 0,
                     "U11-B4: AddBorrowed runs uninitialized LightingAndShadowsStagePass Configure failure cleanly");

        RenderPassScheduler disabledScheduler;
        RenderGraph disabledGraph;
        RenderPassContext disabledCtx;
        disabledCtx.Graph = &disabledGraph;
        disabledCtx.Capabilities = {true, true, true, false, false};
        disabledScheduler.AddBorrowed(transparentPass);
        disabledScheduler.AddBorrowed(skyboxPass.ParticlesAndResolveStage());
        const RenderPassResult disabledRes = disabledScheduler.Execute(disabledCtx);
        RENDER_CHECK(static_cast<bool>(disabledRes) && disabledRes.Status == RenderPassStatus::Supported &&
                     disabledScheduler.Size() == 0,
                     "U11-B4: Disabled TransparentAndRefractionPass & ParticlesAndResolveStagePass are skipped cleanly via AddBorrowed");

        RHISceneRenderer uninitRenderer;
        const auto probeStats = uninitRenderer.GetDynamicReflectionCaptureCacheStats();
        const auto planarStats = uninitRenderer.GetPlanarReflectionCacheStats();
        RENDER_CHECK(probeStats.CachedProbeCount == 0 && planarStats.ActiveEntries == 0 &&
                     !captureCoordinator.IsAnySessionActive(),
                     "U11-B4: Uninitialized RHISceneRenderer capture stats and CaptureCoordinator session state are valid");
        (void)envCoordinator;
    }

    // U11-B5: Main-view frustum culling bounds & opaque/transparent queue sorting contracts.
    {
        static_assert(sizeof(RHIBatchInstanceConstants) == 4352 && (sizeof(RHIBatchInstanceConstants) % 256) == 0,
                      "U11-B5 batch instance constant buffer must remain 256-byte aligned");

        PerspectiveCamera cam(60.0f, 1.0f, 0.1f, 50.0f);
        cam.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 5.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f, 0.0f, 5.0f));
        const glm::mat4 vp = cam.GetViewProjectionMatrixZO();
        const glm::vec3 bMin(-0.5f), bMax(0.5f);
        RENDER_CHECK(FrustumIntersectsBounds(vp, glm::mat4(1.0f), bMin, bMax),
                     "U11-B5: In-frustum box intersects view frustum");
        RENDER_CHECK(!FrustumIntersectsBounds(vp, glm::translate(glm::mat4(1.0f), glm::vec3(20.0f, 0.0f, 0.0f)), bMin, bMax),
                     "U11-B5: Off-screen right box is frustum-culled");
        RENDER_CHECK(!FrustumIntersectsBounds(vp, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 20.0f)), bMin, bMax),
                     "U11-B5: Box behind camera is frustum-culled");
        RENDER_CHECK(!FrustumIntersectsBounds(vp, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -60.0f)), bMin, bMax),
                     "U11-B5: Box beyond far plane is frustum-culled");
        RENDER_CHECK(FrustumIntersectsBounds(vp, glm::translate(glm::mat4(1.0f), glm::vec3(200.0f, 0.0f, 0.0f)),
                                             glm::vec3(1.0f), glm::vec3(-1.0f)),
                     "U11-B5: Empty/inverted bounds stay conservative rather than falsely culled");

        Passes::SceneDrawList sortList;
        auto* psoA = reinterpret_cast<nri::Pipeline*>(0x1000);
        auto* psoB = reinterpret_cast<nri::Pipeline*>(0x2000);
        auto pushOpaque = [&](uint32_t id, int rq, nri::Pipeline* pso, uint32_t resIdx, float distSq) {
            Passes::DrawItem item;
            item.DiagnosticEntity = static_cast<entt::entity>(id);
            item.RenderQueue = rq;
            item.PreparedPipeline = pso;
            item.DrawResourceIndex = resIdx;
            item.DistanceSq = distSq;
            sortList.OpaqueQueue.push_back(std::move(item));
        };
        pushOpaque(1, 2000, psoB, 1, 4.0f);
        pushOpaque(2, 2000, psoA, 2, 1.0f);
        pushOpaque(3, 2000, psoA, 0, 9.0f);
        pushOpaque(4, 2000, psoA, 0, 2.0f);
        pushOpaque(5, 2450, psoA, 0, 1.0f);
        Passes::SceneDrawListBuilder::SortOpaqueQueue(sortList);
        RENDER_CHECK(sortList.OpaqueQueue.size() == 5 &&
                     static_cast<uint32_t>(sortList.OpaqueQueue[0].DiagnosticEntity) == 4 &&
                     static_cast<uint32_t>(sortList.OpaqueQueue[1].DiagnosticEntity) == 3 &&
                     static_cast<uint32_t>(sortList.OpaqueQueue[2].DiagnosticEntity) == 2 &&
                     static_cast<uint32_t>(sortList.OpaqueQueue[3].DiagnosticEntity) == 1 &&
                     static_cast<uint32_t>(sortList.OpaqueQueue[4].DiagnosticEntity) == 5,
                     "U11-B5: SortOpaqueQueue groups by RenderQueue -> PSO -> Material -> Front-to-back distance");

        auto pushTrans = [&](uint32_t id, int rq, nri::Pipeline* pso, float distSq) {
            Passes::DrawItem item;
            item.DiagnosticEntity = static_cast<entt::entity>(id);
            item.RenderQueue = rq;
            item.PreparedPipeline = pso;
            item.DistanceSq = distSq;
            sortList.TransparentQueue.push_back(std::move(item));
        };
        pushTrans(10, 3000, psoA, 2.0f);
        pushTrans(11, 3000, psoB, 10.0f);
        pushTrans(12, 3000, psoA, 6.0f);
        pushTrans(13, 3100, psoA, 100.0f);
        Passes::SceneDrawListBuilder::SortTransparentQueue(sortList);
        RENDER_CHECK(sortList.TransparentQueue.size() == 4 &&
                     static_cast<uint32_t>(sortList.TransparentQueue[0].DiagnosticEntity) == 11 &&
                     static_cast<uint32_t>(sortList.TransparentQueue[1].DiagnosticEntity) == 12 &&
                     static_cast<uint32_t>(sortList.TransparentQueue[2].DiagnosticEntity) == 10 &&
                     static_cast<uint32_t>(sortList.TransparentQueue[3].DiagnosticEntity) == 13,
                     "U11-B5: SortTransparentQueue preserves strict RenderQueue asc + back-to-front ordering");
    }

    std::cout << "  [RenderPass] Pass lifecycle and orchestration tests passed.\n";
    return true;
}
