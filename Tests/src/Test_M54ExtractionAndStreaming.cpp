#include <Kite/Components.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/StaticHLODResources.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace Kite;

namespace {

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    bool ApproxEqualMat4(const glm::mat4& a, const glm::mat4& b, float eps = 1e-5f) {
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                if (std::fabs(a[c][r] - b[c][r]) > eps) {
                    return false;
                }
            }
        }
        return true;
    }

    bool TestProceduralMaterialCacheCounters() {
        ResetProceduralMaterialCacheForTest();
        const auto stats = GetProceduralMaterialCacheStats();
        bool ok = true;
        ok &= Check(stats.Hits == 0ull, "M54 P08: expected Hits == 0 immediately after reset");
        ok &= Check(stats.Misses == 0ull, "M54 P08: expected Misses == 0 immediately after reset");
        return ok;
    }

    bool TestDirtyEntityExtractionParity() {
        bool ok = true;
        Scene scene;

        std::vector<Entity> parents;
        std::vector<Entity> children;
        std::vector<Entity> roots;
        parents.reserve(256);
        children.reserve(256);
        roots.reserve(512);

        // Build 1,024 mesh entities positioned inside a wide forward frustum:
        // 256 parent-child pairs + 512 independent root meshes.
        for (int i = 0; i < 256; ++i) {
            const float px = static_cast<float>(i % 16) * 2.0f - 15.0f;
            const float py = static_cast<float>(i / 16) * 2.0f - 15.0f;

            auto parent = scene.CreateEntity("Parent_" + std::to_string(i));
            auto& pt = parent.GetComponent<TransformComponent>();
            pt.Translation = glm::vec3(px, py, -120.0f);
            auto& pm = parent.AddComponent<MeshInstance3D>();
            pm.AssetPath = "builtin://cube";

            auto child = scene.CreateEntity("Child_" + std::to_string(i));
            child.SetParent(parent, false);
            auto& ct = child.GetComponent<TransformComponent>();
            ct.Translation = glm::vec3(0.5f, 0.25f, 0.0f);
            auto& cm = child.AddComponent<MeshInstance3D>();
            cm.AssetPath = "builtin://cube";

            parents.push_back(parent);
            children.push_back(child);
        }

        for (int i = 0; i < 512; ++i) {
            const float rx = static_cast<float>(i % 32) * 1.5f - 23.0f;
            const float ry = static_cast<float>(i / 32) * 1.5f - 12.0f;

            auto root = scene.CreateEntity("Root_" + std::to_string(i));
            auto& rt = root.GetComponent<TransformComponent>();
            rt.Translation = glm::vec3(rx, ry, -160.0f);
            auto& rm = root.AddComponent<MeshInstance3D>();
            rm.AssetPath = "builtin://cube";
            roots.push_back(root);
        }

        PerspectiveCamera camera(90.0f, 16.0f / 9.0f, 0.1f, 2000.0f);
        camera.SetPosition(glm::vec3(0.0f, 0.0f, 150.0f));

        SceneRenderSettings settings{};
        settings.EnableSpatialGridExtraction = true;
        settings.SpatialGridExtractionThreshold = 256;

        SceneExtractionOptions cachedOpts{};
        cachedOpts.CameraOverride = &camera;
        cachedOpts.Settings = &settings;
        cachedOpts.ForceMeshReferenceScan = false;

        RenderWorld cachedWorld;
        for (int frame = 0; frame < 5; ++frame) {
            ExtractRenderWorldInto(scene, cachedWorld, cachedOpts);
        }
        ok &= Check(cachedWorld.Meshes.size() == 1024u,
                    "M54 P08: expected 1024 active meshes after warm-up, got " + std::to_string(cachedWorld.Meshes.size()));
        ok &= Check(cachedWorld.MeshExtraction.UsedGrid, "M54 P08: expected SpatialGrid extraction during warm-up");
        ok &= Check(!cachedWorld.MeshExtraction.ScratchFallback, "M54 P08: unexpected scratch fallback during warm-up");

        // Mutate scene:
        // - move 8 parents (cascading to 8 children) + 8 roots = 16 direct transform moves (24 effective)
        // - destroy & recreate 16 root entities
        // - toggle SetEnabled(false) on 8 root entities
        for (size_t i = 0; i < 8; ++i) {
            parents[i].GetComponent<TransformComponent>().Translation += glm::vec3(1.25f, -0.75f, 2.0f);
            roots[i].GetComponent<TransformComponent>().Translation += glm::vec3(-1.0f, 1.5f, -2.0f);
        }
        for (size_t i = 16; i < 32; ++i) {
            roots[i].Destroy();
            auto replacement = scene.CreateEntity("RootReplaced_" + std::to_string(i));
            replacement.GetComponent<TransformComponent>().Translation =
                glm::vec3(static_cast<float>(i) - 24.0f, 3.0f, -150.0f);
            replacement.AddComponent<MeshInstance3D>().AssetPath = "builtin://cube";
            roots[i] = replacement;
        }
        for (size_t i = 32; i < 40; ++i) {
            roots[i].SetEnabled(false);
        }

        // First cached extraction after mutations, plus uncached ForceMeshReferenceScan parity check.
        ExtractRenderWorldInto(scene, cachedWorld, cachedOpts);

        SceneExtractionOptions refOpts = cachedOpts;
        refOpts.ForceMeshReferenceScan = true;
        RenderWorld refWorld;
        ExtractRenderWorldInto(scene, refWorld, refOpts);

        const size_t expectedActive = 1024u - 8u;
        ok &= Check(cachedWorld.Meshes.size() == expectedActive,
                    "M54 P08: cachedWorld post-mutation mesh count mismatch: " + std::to_string(cachedWorld.Meshes.size()));
        ok &= Check(refWorld.Meshes.size() == expectedActive,
                    "M54 P08: refWorld post-mutation mesh count mismatch: " + std::to_string(refWorld.Meshes.size()));

        if (cachedWorld.Meshes.size() == refWorld.Meshes.size()) {
            std::vector<RenderMeshInstance> sortedCached = cachedWorld.Meshes;
            std::vector<RenderMeshInstance> sortedRef = refWorld.Meshes;
            auto byUUID = [](const RenderMeshInstance& lhs, const RenderMeshInstance& rhs) {
                return lhs.StableUUID < rhs.StableUUID;
            };
            std::sort(sortedCached.begin(), sortedCached.end(), byUUID);
            std::sort(sortedRef.begin(), sortedRef.end(), byUUID);

            for (size_t i = 0; i < sortedCached.size(); ++i) {
                if (sortedCached[i].StableUUID != sortedRef[i].StableUUID) {
                    ok &= Check(false, "M54 P08: StableUUID mismatch at index " + std::to_string(i));
                    break;
                }
                if ((sortedCached[i].CandidateViewMask & MeshView::Main) == 0u) {
                    ok &= Check(false, "M54 P08: missing MeshView::Main bit in CandidateViewMask");
                    break;
                }
                if (!ApproxEqualMat4(sortedCached[i].WorldTransform, sortedRef[i].WorldTransform, 1e-5f)) {
                    ok &= Check(false, "M54 P08: WorldTransform mismatch after dirty hierarchy/move mutation");
                    break;
                }
            }
        }

        // Verify steady-state zero-spill scratch arena contract after cache settles.
        for (int i = 0; i < 3; ++i) {
            ExtractRenderWorldInto(scene, cachedWorld, cachedOpts);
        }
        const auto scratchBefore = GetSceneExtractionScratchStats();
        for (int i = 0; i < 10; ++i) {
            ExtractRenderWorldInto(scene, cachedWorld, cachedOpts);
        }
        const auto scratchAfter = GetSceneExtractionScratchStats();
        ok &= Check(scratchAfter.OverflowCount == scratchBefore.OverflowCount,
                    "M54 P08: TrackedTempArena spilled during steady-state cached extraction");

        return ok;
    }

    bool TestStaticHLODDecodePayloadValidation() {
        bool ok = true;

        // Case 1: Empty spans must fail cleanly without crashing.
        {
            StaticHLODDecodedPayload payload{};
            std::string error;
            const std::array<std::span<const uint8_t>, 3> emptyPages{};
            const bool decoded = StaticHLODResources::DecodePayload({}, emptyPages, payload, error);
            ok &= Check(!decoded, "M54 P08: expected empty StaticHLOD DecodePayload to return false");
            ok &= Check(!error.empty(), "M54 P08: expected non-empty error string for empty HLOD payload");
        }

        // Case 2: Malformed / truncated header bytes must fail cleanly with a diagnostic error.
        {
            const std::array<uint8_t, 16> corruptGeom{
                0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04,
                0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88
            };
            const std::array<uint8_t, 8> corruptPage{ 0x99, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22 };
            const std::array<std::span<const uint8_t>, 3> pages{ corruptPage, corruptPage, corruptPage };
            StaticHLODDecodedPayload payload{};
            std::string error;
            const bool decoded = StaticHLODResources::DecodePayload(corruptGeom, pages, payload, error);
            ok &= Check(!decoded, "M54 P08: expected corrupt StaticHLOD DecodePayload to return false");
            ok &= Check(!error.empty(), "M54 P08: expected non-empty error string for corrupt HLOD payload");
        }

        return ok;
    }

} // namespace

int main() {
    bool allOk = true;
    allOk &= TestProceduralMaterialCacheCounters();
    allOk &= TestDirtyEntityExtractionParity();
    allOk &= TestStaticHLODDecodePayloadValidation();
    if (!allOk) {
        std::cerr << "[KiteM54ExtractionAndStreamingTests] FAILED\n";
        return 1;
    }
    std::cout << "[KiteM54ExtractionAndStreamingTests] PASS\n";
    return 0;
}
