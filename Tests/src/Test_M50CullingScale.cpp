#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/MeshCulling.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneSpatialGrid.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

namespace {
    using namespace Kite;
    using Clock = std::chrono::steady_clock;
    constexpr uint32_t Count = 100000;
    constexpr double Limit = 60.0;
    constexpr double HalfView = 32.125;

    double Milliseconds(Clock::time_point start) {
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }

    void Check(bool condition, const char* message) {
        if (!condition) throw std::runtime_error(message);
    }

#if defined(_MSC_VER) && defined(_DEBUG)
    thread_local size_t* allocationCounter = nullptr;
    int __cdecl CountGridAllocation(int type, void*, size_t, int block, long, const unsigned char*, int) {
        if (allocationCounter && block != _CRT_BLOCK && (type == _HOOK_ALLOC || type == _HOOK_REALLOC))
            ++*allocationCounter;
        return 1;
    }

    struct GridAllocationProbe {
        size_t Counted = 0;
        _CRT_ALLOC_HOOK Previous = _CrtSetAllocHook(CountGridAllocation);
        GridAllocationProbe() { allocationCounter = &Counted; }
        ~GridAllocationProbe() {
            allocationCounter = nullptr;
            _CrtSetAllocHook(Previous);
        }
    };
#endif

    SpatialView MakeBox(uint32_t bit, glm::dvec3 center) {
        glm::dmat4 projection(1.0 / HalfView);
        projection[2][2] *= 0.5;
        projection[3] = {0., 0., 0.5, 1.};
        return SpatialView::FromClipZO(bit, projection, center);
    }

    // Independent axis-aligned oracle. The generated cubes have no rotation.
    // Both membership and final eligibility are derived from the authored
    // positions, never from a render snapshot or the grid's culling routines.
    uint32_t Membership(glm::dvec3 position, glm::dvec3 extent) {
        uint32_t mask = 0;
        for (unsigned index = 0; index < 2; ++index) {
            const auto offset = position - glm::dvec3(index ? 24 : -24, 0, -64);
            if (std::abs(offset.x) <= HalfView + extent.x &&
                std::abs(offset.y) <= HalfView + extent.y &&
                std::abs(offset.z) <= HalfView + extent.z) mask |= 1u << index;
        }
        return mask;
    }

    bool Survives(uint32_t id, glm::dvec3 position, glm::dvec3 extent) {
        double closestSquared = 0;
        for (int axis = 0; axis < 3; ++axis) {
            const double nearest = std::max(std::abs(position[axis]) - extent[axis], 0.);
            closestSquared += nearest * nearest;
        }
        if (id % 3 == 0 && closestSquared > Limit * Limit) return false;
        // All fixture corners lie in front of the camera. Project each
        // axis interval at both depths using the 60 degree pinhole model.
        if (id % 5) return true;
        const double focal = 540. / std::tan(std::acos(-1.) / 6.);
        for (int axis = 0; axis < 2; ++axis) {
            double minimum = 1.e30, maximum = -1.e30;
            for (int side : {-1, 1}) for (int depth : {-1, 1}) {
                const double pixel = focal * (position[axis] + side * extent[axis]) /
                    (-position.z + depth * extent.z);
                minimum = std::min(minimum, pixel);
                maximum = std::max(maximum, pixel);
            }
            if (maximum - minimum >= 100.0) return true;
        }
        return false;
    }
}

void RunM50Scale(std::string_view layout) {
    const bool dense = layout == "dense";
    const bool large = layout == "large";
    Check(dense || large || layout == "sparse", "Unknown scale layout");
    const glm::dvec3 extent = large ? glm::dvec3(100, 8, 24) : glm::dvec3(0.5);
    Scene scene;
    SceneRenderSettings settings;
    settings.EnableSpatialGridExtraction = true;
    PerspectiveCamera camera(60, 16.f / 9.f, 0.1f, 10000);
    SceneExtractionOptions options;
    options.CameraOverride = &camera;
    options.Settings = &settings;
    options.UpdateTransforms = false;
    RenderWorld world;
    auto& registry = scene.GetRegistry();
    std::vector<entt::entity> handles(Count + 1);
    std::vector<uint32_t> expected(Count), seen(Count);
    std::vector<uint8_t> eligible(Count);
    std::vector<SpatialMeshEntry> entries(Count);
    std::vector<SpatialMeshBucket> buckets(Count / 8);
    auto parent = scene.CreateEntityWithUUID(UUID(Count + 1), "Moving root");
    handles.back() = static_cast<entt::entity>(parent);
    for (uint32_t i = 0; i < Count; ++i) {
        const uint32_t id = i + 1;
        auto entity = scene.CreateEntityWithUUID(UUID(id));
        handles[i] = static_cast<entt::entity>(entity);
        if (!i) entity.SetParent(parent, false);
        auto& mesh = entity.AddComponent<MeshInstance3D>();
        mesh.AssetPath = "builtin:cube";
        mesh.MaxDrawDistance = id % 3 ? 0.f : float(Limit);
        mesh.MinScreenSizePx = id % 5 ? -1.f : 100.f;
        entity.GetComponent<TransformComponent>().Scale = glm::vec3(2. * extent);
    }

    for (const int km : {0, 50, -50}) {
        const glm::dvec3 cameraD(km * 1000., 0., 0.);
        const glm::dvec3 snapped(std::round(cameraD.x / 1024.) * 1024., 0., 0.);
        camera.SetPositionD(cameraD);
        const std::array views{MakeBox(1, cameraD + glm::dvec3(-24, 0, -64)),
                               MakeBox(2, cameraD + glm::dvec3(24, 0, -64))};
        options.MeshViews = views;
        const auto generate = Clock::now();
        uint32_t wanted = 0, finalWanted = 0;
        for (uint32_t i = 0; i < Count; ++i) {
            const auto column = static_cast<int>(i % 500) - 250;
            const auto row = i / 500;
            const glm::dvec3 position = i == 0 ? glm::dvec3(km, 0, -64) :
                glm::dvec3(column * (dense ? 0.25 : 4.), int(i % 7) - 3,
                           -(large ? 48. : 16.) - row * (dense ? 0.5 : 4.));
            const auto absolute = cameraD + position;
            if (i == 0) registry.get<TransformComponent>(handles.back()).SetTranslationD(absolute);
            else registry.get<TransformComponent>(handles[i]).SetTranslationD(absolute);
            expected[i] = Membership(position, extent);
            eligible[i] = expected[i] && Survives(i + 1, position, extent);
            wanted += expected[i] != 0;
            finalWanted += eligible[i];
            entries[i].Bounds = {glm::vec3(absolute - snapped - extent), glm::vec3(absolute - snapped + extent)};
            entries[i].Mask = 0;
        }
        const auto referenceMs = Milliseconds(generate);
        const auto transformStart = Clock::now();
        scene.MarkTransformsDirtyBatch(handles.data(), static_cast<uint32_t>(handles.size()));
        scene.UpdateWorldTransforms();
        const auto transformMs = Milliseconds(transformStart);

        SceneSpatialGrid::GatherViewMasks(entries, buckets, snapped, views);
        for (auto& entry : entries) entry.Mask = 0;
        const auto queryStart = Clock::now();
        {
#if defined(_MSC_VER) && defined(_DEBUG)
            GridAllocationProbe probe;
#endif
            SceneSpatialGrid::GatherViewMasks(entries, buckets, snapped, views);
#if defined(_MSC_VER) && defined(_DEBUG)
            Check(probe.Counted == 0, "Warmed grid allocated on the heap");
#endif
        }
        const auto warmMs = Milliseconds(queryStart);
        for (uint32_t i = 0; i < Count; ++i)
            Check(entries[i].Mask == expected[i], "Warmed grid differs from independent mask");

        const auto before = GetSceneExtractionScratchStats();
        const auto extractStart = Clock::now();
        ExtractRenderWorldInto(scene, world, options);
        const auto extractMs = Milliseconds(extractStart);
        const auto& stats = world.MeshExtraction;
        Check(GetSceneExtractionScratchStats().OverflowCount == before.OverflowCount, "Extraction spilled scratch");
        Check(world.ViewOriginD == snapped && stats.UsedGrid && !stats.ScratchFallback &&
              stats.Active == Count && !stats.AlwaysIncluded, "100K grid and snapped origin");
        Check(world.Meshes.size() == wanted && stats.Candidates == wanted, "100K candidate count");
        const auto policyStart = Clock::now();
        MeshCullView view;
        view.Camera = cameraD - snapped;
        view.ClipZO = glm::dmat4(camera.GetProjectionMatrixZO()) * glm::translate(glm::dmat4(1), -view.Camera);
        view.Viewport = {1920,1080};
        auto counters = BeginMeshCullStats(world);
        std::fill(seen.begin(), seen.end(), 0u);
        for (size_t index = 0; index < world.Meshes.size(); ++index) {
            const auto& mesh = world.Meshes[index];
            const auto id = uint64_t(mesh.StableUUID);
            Check(id && id <= Count && !seen[id - 1] && mesh.CandidateViewMask, "Duplicate or invalid instance");
            seen[id - 1] = mesh.CandidateViewMask;
            MeshCullBounds bounds;
            Check(ResolvedMeshBounds(world, index, glm::vec3(-0.5f), glm::vec3(0.5f), bounds), "Known cube bounds");
            const auto reason = EvaluateMeshCulling(view, bounds, mesh.MaxDrawDistance, mesh.MinScreenSizePx);
            Check((reason == MeshCullReason::Keep) == bool(eligible[id - 1]), "Final eligibility mismatch");
            counters.Record(reason, true);
        }
        const auto policyMs = Milliseconds(policyStart);
        Check(seen == expected && counters.Reconciles() && counters.InstancesRetained == finalWanted,
              "Final stable IDs, per-view masks or counts differ");
        std::cout << "[M50-06] PASS layout=" << layout << " km=" << km << " input=" << Count
                  << " candidates=" << wanted << " eligible=" << finalWanted << " missed=0"
#if defined(_MSC_VER) && defined(_DEBUG)
                  << " grid_heap_allocs=0"
#else
                  << " grid_heap_allocs=unmeasured"
#endif
                  << " spill=0 scratch_bytes=" << stats.ScratchBytes
                  << " fixture_oracle_ms=" << referenceMs << " transforms_ms=" << transformMs
                  << " bounds_ms=" << stats.BoundsTimeNs / 1.e6 << " grid_ms=" << stats.QueryTimeNs / 1.e6
                  << " warm_grid_ms=" << warmMs << " extraction_ms=" << extractMs << " policy_check_ms=" << policyMs
                  << std::endl;
    }
}
