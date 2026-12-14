#include <Kite/Components.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/WorldPartitionSystem.hpp>

#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_set>

using namespace Kite;

namespace {

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    std::string ReadTextFile(const std::filesystem::path& path) {
        std::ifstream f(path, std::ios::binary);
        if (!f.is_open()) return {};
        return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }

    bool TestProfilerSubStageScopes() {
        bool ok = true;
#if KITE_ENABLE_PROFILER
        ProfilerSession::Get().ClearHistory();
        ProfilerSession::Get().SetEnabled(true);
        ProfilerSession::Get().SetPaused(false);
        KITE_PROFILE_FRAME(1ull);

        Scene scene;
        for (int i = 0; i < 64; ++i) {
            auto e = scene.CreateEntity("Mesh_" + std::to_string(i));
            auto& tc = e.GetComponent<TransformComponent>();
            tc.Translation = glm::vec3(static_cast<float>(i % 8) * 3.0f, 0.0f, static_cast<float>(i / 8) * 3.0f);
            auto& mc = e.AddComponent<MeshInstance3D>();
            mc.AssetPath = "builtin://cube";
        }
        {
            auto sun = scene.CreateEntity("Sun");
            sun.AddComponent<DirectionalLightComponent>();
        }

        RenderWorld world;
        SceneExtractionOptions opts;
        ExtractRenderWorldInto(scene, world, opts);
        ok &= Check(world.Meshes.size() == 64u, "M54 P02: expected 64 extracted meshes");

        WorldPartitionSystem wp;
        WorldPartitionConfig wpCfg{};
        wpCfg.Enabled = true;
        wp.Configure(wpCfg);
        const std::array<glm::dvec3, 1> anchors{ glm::dvec3(0.0) };
        wp.UpdateWithAnchors(nullptr, nullptr, anchors);

        ProfilerSession::Get().EndFrame();

        const auto recent = ProfilerSession::Get().GetRecentFrames(4u);
        ok &= Check(!recent.empty(), "M54 P02: expected recorded ProfilerFrameRecord");
        if (!recent.empty()) {
            std::unordered_set<std::string> names;
            for (const auto& s : recent.back().Scopes) {
                if (s.Name) names.emplace(s.Name);
            }
            ok &= Check(names.contains("Scene::Extract"), "M54 P02: missing Scene::Extract scope");
            ok &= Check(names.contains("Scene::Extract::Meshes"), "M54 P02: missing Scene::Extract::Meshes scope");
            ok &= Check(names.contains("Scene::Extract::ProceduralAndFoliage"),
                        "M54 P02: missing Scene::Extract::ProceduralAndFoliage scope");
            ok &= Check(names.contains("Scene::Extract::SkeletalAndVFX"),
                        "M54 P02: missing Scene::Extract::SkeletalAndVFX scope");
            ok &= Check(names.contains("WorldPartition::Update"),
                        "M54 P02: missing WorldPartition::Update scope");
        }
        ProfilerSession::Get().SetEnabled(false);
        ProfilerSession::Get().ClearHistory();
#else
        std::cout << "[INFO] KITE_ENABLE_PROFILER=0; skipping scope emission assertions.\n";
#endif
        return ok;
    }

    bool TestExtractionScratchSteadyState() {
        bool ok = true;
        Scene scene;
        for (int i = 0; i < 512; ++i) {
            auto e = scene.CreateEntity("Box_" + std::to_string(i));
            auto& tc = e.GetComponent<TransformComponent>();
            tc.Translation = glm::vec3(static_cast<float>(i % 32) * 2.0f, 0.0f, static_cast<float>(i / 32) * 2.0f);
            auto& mc = e.AddComponent<MeshInstance3D>();
            mc.AssetPath = "builtin://cube";
        }

        RenderWorld world;
        SceneExtractionOptions opts;
        for (int i = 0; i < 10; ++i) {
            ExtractRenderWorldInto(scene, world, opts);
        }

        const auto before = GetSceneExtractionScratchStats();
        for (int i = 0; i < 30; ++i) {
            ExtractRenderWorldInto(scene, world, opts);
            ok &= Check(world.Meshes.size() == 512u, "M54 P02: steady-state extracted mesh count mismatch");
        }
        const auto after = GetSceneExtractionScratchStats();
        ok &= Check(after.OverflowCount == before.OverflowCount, "M54 P02: extraction scratch spilled in steady state");
        ok &= Check(after.LastUsedBytes > 0ull, "M54 P02: expected non-zero extraction scratch usage");
        ok &= Check(after.ExtractCount == before.ExtractCount + 30ull, "M54 P02: extract counter mismatch");
        return ok;
    }

    bool TestBaselineEvidenceExists() {
        const std::filesystem::path baselinePath =
            std::filesystem::path(KITE_SOURCE_DIR)
            / "docs"
            / "milestones"
            / "MILESTONE_54_RENDER_AND_MATERIAL_PERFORMANCE_HARDENING"
            / "evidence"
            / "wave0_baseline.json";
        bool ok = Check(std::filesystem::exists(baselinePath),
                        "M54 P02: missing baseline evidence file: " + baselinePath.string());
        if (ok) {
            const std::string text = ReadTextFile(baselinePath);
            ok &= Check(text.find("m50_open_world_1080p") != std::string::npos,
                        "M54 P02: baseline JSON missing m50_open_world_1080p");
            ok &= Check(text.find("sandbox_sculpted_2layer_terrain") != std::string::npos,
                        "M54 P02: baseline JSON missing sandbox_sculpted_2layer_terrain");
            ok &= Check(text.find("DrawList::BuildQueues") != std::string::npos,
                        "M54 P02: baseline JSON missing DrawList::BuildQueues");
            ok &= Check(text.find("DrawList::PrepareQueueResources") != std::string::npos,
                        "M54 P02: baseline JSON missing DrawList::PrepareQueueResources");
        }
        return ok;
    }

} // namespace

int main() {
    bool allOk = true;
    allOk &= TestProfilerSubStageScopes();
    allOk &= TestExtractionScratchSteadyState();
    allOk &= TestBaselineEvidenceExists();
    if (!allOk) {
        std::cerr << "[KiteM54PerformanceContractsTests] FAILED\n";
        return 1;
    }
    std::cout << "[KiteM54PerformanceContractsTests] PASS\n";
    return 0;
}
