#include <Axle/Scene.hpp>
#include <Axle/Entity.hpp>
#include <Axle/Components.hpp>
#include <Axle/DataComponents.hpp>
#include <Axle/PhysicsComponents.hpp>
#include <Axle/AnimationComponents.hpp>
#include <Axle/PhysicsEngine.hpp>
#include <Axle/PhysicsScene.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/Log.hpp>
#include <Axle/SceneAnimationSystem.hpp>
#include <Axle/SceneExtraction.hpp>
#include <Axle/ScenePhysicsBridge.hpp>
#include <Axle/SceneScriptBridge.hpp>
#include <Axle/SceneSignificance.hpp>
#include <Axle/SceneScheduler.hpp>
#include <Axle/ScriptComponents.hpp>
#include <Axle/ScriptableEntity.hpp>
#include <Axle/SimulationDriver.hpp>
#include <Axle/ScriptHotReloadManager.hpp>
#include <Axle/AnimationAssetCodec.hpp>
#include <Axle/AnimationDefinition.hpp>
#include <Axle/PrefabSerializer.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <new>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#if defined(_WIN32)
#include <malloc.h>
#endif

#define SCORECARD_CHECK(cond, msg)                                                                  \
    do {                                                                                            \
        if (!(cond)) {                                                                              \
            std::cerr << "SCORECARD FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n"; \
            return false;                                                                           \
        }                                                                                           \
    } while (false)

namespace {
    using namespace Axle;

    std::atomic<bool> g_TrackWindowAllocs{false};
    std::atomic<uint64_t> g_WindowAllocCount{0};
    std::atomic<uint64_t> g_WindowAllocBytes{0};

    void RecordTrackedAlloc(size_t bytes) noexcept {
        if (g_TrackWindowAllocs.load(std::memory_order_relaxed)) {
            g_WindowAllocCount.fetch_add(1, std::memory_order_relaxed);
            g_WindowAllocBytes.fetch_add(static_cast<uint64_t>(bytes), std::memory_order_relaxed);
        }
    }

    struct AllocMeasureScope {
        uint64_t Count = 0;
        uint64_t Bytes = 0;
        void Begin() noexcept {
            g_WindowAllocCount.store(0, std::memory_order_relaxed);
            g_WindowAllocBytes.store(0, std::memory_order_relaxed);
            g_TrackWindowAllocs.store(true, std::memory_order_release);
        }
        void End() noexcept {
            g_TrackWindowAllocs.store(false, std::memory_order_release);
            Count = g_WindowAllocCount.load(std::memory_order_acquire);
            Bytes = g_WindowAllocBytes.load(std::memory_order_acquire);
        }
    };

    void* AlignedAllocRaw(size_t size, size_t alignment) noexcept {
        const size_t safeSize = size ? size : 1;
        const size_t safeAlign = alignment < sizeof(void*) ? sizeof(void*) : alignment;
#if defined(_WIN32)
        return _aligned_malloc(safeSize, safeAlign);
#else
        void* ptr = nullptr;
        return posix_memalign(&ptr, safeAlign, safeSize) == 0 ? ptr : nullptr;
#endif
    }

    void AlignedFreeRaw(void* ptr) noexcept {
        if (!ptr) return;
#if defined(_WIN32)
        _aligned_free(ptr);
#else
        std::free(ptr);
#endif
    }
} // namespace

void* operator new(std::size_t size) {
    RecordTrackedAlloc(size);
    if (void* ptr = std::malloc(size ? size : 1)) return ptr;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) {
    RecordTrackedAlloc(size);
    if (void* ptr = std::malloc(size ? size : 1)) return ptr;
    throw std::bad_alloc();
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    RecordTrackedAlloc(size);
    return std::malloc(size ? size : 1);
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    RecordTrackedAlloc(size);
    return std::malloc(size ? size : 1);
}
void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete[](void* ptr) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { std::free(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { std::free(ptr); }
void operator delete(void* ptr, const std::nothrow_t&) noexcept { std::free(ptr); }
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { std::free(ptr); }

#if defined(__cpp_aligned_new)
void* operator new(std::size_t size, std::align_val_t al) {
    RecordTrackedAlloc(size);
    if (void* ptr = AlignedAllocRaw(size, static_cast<size_t>(al))) return ptr;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size, std::align_val_t al) {
    RecordTrackedAlloc(size);
    if (void* ptr = AlignedAllocRaw(size, static_cast<size_t>(al))) return ptr;
    throw std::bad_alloc();
}
void* operator new(std::size_t size, std::align_val_t al, const std::nothrow_t&) noexcept {
    RecordTrackedAlloc(size);
    return AlignedAllocRaw(size, static_cast<size_t>(al));
}
void* operator new[](std::size_t size, std::align_val_t al, const std::nothrow_t&) noexcept {
    RecordTrackedAlloc(size);
    return AlignedAllocRaw(size, static_cast<size_t>(al));
}
void operator delete(void* ptr, std::align_val_t) noexcept { AlignedFreeRaw(ptr); }
void operator delete[](void* ptr, std::align_val_t) noexcept { AlignedFreeRaw(ptr); }
void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept { AlignedFreeRaw(ptr); }
void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept { AlignedFreeRaw(ptr); }
void operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { AlignedFreeRaw(ptr); }
void operator delete[](void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { AlignedFreeRaw(ptr); }
#endif

namespace {
    constexpr uint64_t kBenchmarkSeed = 0x4D32325343414C45ull; // "M22SCALE"
    constexpr float kFixedDt = 1.0f / 60.0f;

    uint64_t HashMix(uint64_t h, uint64_t v) {
        h ^= v;
        h *= 1099511628211ull;
        return h;
    }

    uint64_t HashFloatQ(uint64_t h, float v) {
        const auto q = static_cast<int64_t>(std::llround(static_cast<double>(v) * 1000.0));
        return HashMix(h, static_cast<uint64_t>(q));
    }

    uint64_t HashSceneState(Scene& scene) {
        uint64_t h = 14695981039346656037ull;
        auto& reg = scene.GetRegistry();
        std::vector<std::pair<uint64_t, entt::entity>> ordered;
        for (auto e : reg.view<IDComponent, TransformComponent>()) {
            ordered.emplace_back(static_cast<uint64_t>(reg.get<IDComponent>(e).ID), e);
        }
        std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });
        for (const auto& [uuidVal, e] : ordered) {
            const auto& tc = reg.get<TransformComponent>(e);
            h = HashMix(h, uuidVal);
            h = HashFloatQ(h, tc.Translation.x);
            h = HashFloatQ(h, tc.Translation.y);
            h = HashFloatQ(h, tc.Translation.z);
        }
        h = HashMix(h, scene.GetLastCommittedTickId());
        return h;
    }

    struct PercentileStats {
        double P50Us = 0.0;
        double P95Us = 0.0;
        double P99Us = 0.0;
        double MeanUs = 0.0;
    };

    PercentileStats ComputePercentilesUs(std::vector<uint64_t> samplesNs) {
        PercentileStats out{};
        if (samplesNs.empty()) return out;
        std::sort(samplesNs.begin(), samplesNs.end());
        double sum = 0.0;
        for (uint64_t ns : samplesNs) sum += static_cast<double>(ns);
        const size_t n = samplesNs.size();
        out.P50Us = static_cast<double>(samplesNs[n / 2]) / 1000.0;
        out.P95Us = static_cast<double>(samplesNs[std::min(n - 1, (n * 95) / 100)]) / 1000.0;
        out.P99Us = static_cast<double>(samplesNs[std::min(n - 1, (n * 99) / 100)]) / 1000.0;
        out.MeanUs = (sum / static_cast<double>(n)) / 1000.0;
        return out;
    }

    struct RigAssets {
        std::shared_ptr<Skeleton> Rig;
        std::shared_ptr<const AnimationClip> Clip;
        std::shared_ptr<AnimationStateMachine> StateMachineProto;
        std::shared_ptr<const SkeletalMesh> SkelMesh;
    };

    RigAssets BuildScorecardRigAssets() {
        RigAssets assets;
        assets.Rig = std::make_shared<Skeleton>("ScorecardRig24");
        for (int b = 0; b < 24; ++b) {
            Bone bn;
            bn.Name = "B" + std::to_string(b);
            bn.ParentID = b - 1;
            bn.HasExplicitBindTRS = true;
            bn.BindTranslation = (b == 0) ? glm::vec3(0.0f) : glm::vec3(0.0f, 0.08f, 0.0f);
            bn.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            bn.BindScale = glm::vec3(1.0f);
            bn.LocalTransform = glm::translate(glm::mat4(1.0f), bn.BindTranslation);
            assets.Rig->AddBone(bn);
        }
        assets.Rig->ComputeInverseBindMatrices();

        auto clip = std::make_shared<AnimationClip>("IdleRun", 1.0f, 60.0f);
        std::vector<AnimationChannel> channels;
        for (int b = 0; b < 16; ++b) {
            AnimationChannel ch;
            ch.BoneName = "B" + std::to_string(b);
            ch.Rotations = {
                {0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)},
                {0.5f, glm::angleAxis(glm::radians(18.0f), glm::vec3(0.0f, 1.0f, 0.0f))},
                {1.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f)}
            };
            channels.push_back(std::move(ch));
        }
        clip->ReplaceChannels(std::move(channels), assets.Rig.get());
        assets.Clip = clip;

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "sc-ctrl";
        ctrl.Name = "ScorecardCtrl";
        ctrl.EntryStateId = "s-idle";
        ctrl.States = {{"s-idle", "Idle", AnimationNodeType::Clip, "inline:idle", 1.0f, true}};
        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> clips{{"inline:idle", clip}};
        assets.StateMachineProto = AnimationAssetCodec::CompileStateMachineFromDefinition(
            ctrl, assets.Rig, "", nullptr, &clips);

        SkeletalMeshData md;
        md.Name = "ScorecardMesh";
        md.SkeletonRef = assets.Rig;
        for (int v = 0; v < 3; ++v) {
            SkeletalVertex sv;
            sv.Position = {float(v) * 0.2f, 0.0f, 0.0f};
            sv.Normal = {0.0f, 1.0f, 0.0f};
            sv.TexCoord = {0.0f, 0.0f};
            sv.Color = {1.0f, 1.0f, 1.0f, 1.0f};
            sv.AddBoneData(20u, 1.0f);
            sv.NormalizeWeights(0);
            md.Vertices.push_back(sv);
        }
        md.Indices = {0u, 1u, 2u};
        md.Submeshes = {{0u, 3u, 0u}};
        md.MaterialSlots = {{"slot_0", "Mat", ""}};
        md.ComputeJointInfluenceBounds();
        assets.SkelMesh = SkeletalMesh::Create(md);
        return assets;
    }

    struct ScenarioMetrics {
        std::string Name;
        std::string Mode;
        size_t TotalEntities = 0;
        size_t WarmupTicks = 0;
        size_t MeasuredTicks = 0;
        PercentileStats TotalTick;
        double FixedControlsUsPerTick = 0.0;
        double PhysicsStepUsPerTick = 0.0;
        double PostStepSyncUsPerTick = 0.0;
        double AnimationVFXUsPerTick = 0.0;
        double ExtractionUs = 0.0;
        uint64_t SchedulerDispatches = 0;
        uint64_t PoseEvaluations = 0;
        uint64_t PoseSkips = 0;
        uint64_t PhysicsSynced = 0;
        uint64_t PhysicsJustDeactivated = 0;
        uint64_t FallbackAuditScans = 0;
        size_t SpatialCandidates = 0;
        size_t TransformHistoryEntries = 0;
        double AllocsPerTick = 0.0;
        double AllocBytesPerTick = 0.0;
        uint64_t StateHash = 0;
        uint64_t DispatchHash = 0;
    };

    void PrintMetricsLine(const ScenarioMetrics& m) {
        std::cout << std::fixed << std::setprecision(2)
                  << "  [" << m.Name << " | " << m.Mode << " | N=" << m.TotalEntities << "] "
                  << "p50=" << m.TotalTick.P50Us << "us p95=" << m.TotalTick.P95Us
                  << "us p99=" << m.TotalTick.P99Us << "us | phases(ctrl=" << m.FixedControlsUsPerTick
                  << ", phys=" << m.PhysicsStepUsPerTick << ", sync=" << m.PostStepSyncUsPerTick
                  << ", anim=" << m.AnimationVFXUsPerTick << ", ext=" << m.ExtractionUs << ")us | "
                  << "due=" << m.SchedulerDispatches << " pose=" << m.PoseEvaluations
                  << "(skip=" << m.PoseSkips << ") physSync=" << m.PhysicsSynced
                  << "(sleep=" << m.PhysicsJustDeactivated << ")"
                  << " cand=" << m.SpatialCandidates << " hist=" << m.TransformHistoryEntries
                  << " alloc=" << m.AllocsPerTick << "/t(" << m.AllocBytesPerTick << "B)"
                  << " audit=" << m.FallbackAuditScans << " hash=0x" << std::hex << m.StateHash
                  << " dhash=0x" << m.DispatchHash << std::dec << "\n";
    }

    ScenarioMetrics RunDenseScenarioA(size_t totalN, bool useM22Policy, const RigAssets& assets) {
        ScenarioMetrics m;
        m.Name = "ScenarioA_Sparse";
        m.Mode = useM22Policy ? "M22" : "FullRate";
        m.TotalEntities = totalN;
        m.WarmupTicks = 12;
        m.MeasuredTicks = 40;

        PhysicsScene physics;
        Scene scene;
        auto floor = scene.CreateEntityWithUUID(UUID(10000001ull), "Floor");
        scene.SetLocalTransform(floor, {0.0f, -0.5f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        floor.AddComponent<CollisionShape3D>().HalfExtent = {2500.0f, 0.5f, 2500.0f};
        floor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;

        auto obs = scene.CreateEntityWithUUID(UUID(10000002ull), "Observer");
        scene.SetLocalTransform(obs, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        auto& obsPolicy = obs.AddComponent<SimulationPolicyComponent>();
        obsPolicy.OptIn = true;
        obsPolicy.InterestPoint = true;
        obsPolicy.PinnedFullRate = true;

        constexpr size_t kNearActive = 32; // 16 Full (<18m) + 16 Near (<65m)
        uint64_t dispatchHash = kBenchmarkSeed;
        std::vector<Entity> actors;
        actors.reserve(totalN);

        for (size_t i = 0; i < totalN; ++i) {
            auto e = scene.CreateEntityWithUUID(UUID(100000ull + i), "Actor");
            float dist = 420.0f + static_cast<float>((i % 37) * 5);
            if (i < 16) dist = 6.0f + static_cast<float>(i) * 0.5f;
            else if (i < kNearActive) dist = 30.0f + static_cast<float>(i - 16) * 2.0f;
            const float angle = static_cast<float>(i) * 0.6180339f;
            const glm::vec3 pos(std::cos(angle) * dist, 0.5f, std::sin(angle) * dist);
            scene.SetLocalTransform(e, pos, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));

            auto& pol = e.AddComponent<SimulationPolicyComponent>();
            pol.OptIn = useM22Policy;
            pol.AllowThrottle = useM22Policy;
            pol.AllowDormancy = useM22Policy;
            pol.AllowPhysicsDetachment = useM22Policy;

            // Attach rigid body to every 4th actor and Animator+SkeletalMesh to every 4th actor
            if ((i % 4) == 0) {
                e.AddComponent<CollisionShape3D>().HalfExtent = {0.35f, 0.35f, 0.35f};
                auto& rb = e.AddComponent<RigidBody3D>();
                rb.MotionType = BodyMotionType::Dynamic;
                rb.Mass = 1.0f;
                rb.GravityFactor = 0.0f;
            }
            if ((i % 4) == 1) {
                auto anim = std::make_shared<Animator>(assets.Rig);
                anim->SetStateMachine(assets.StateMachineProto->Clone());
                e.AddComponent<SkeletalMeshComponent>(assets.SkelMesh);
                auto& ac = e.AddComponent<AnimatorComponent>(anim);
                ac.AllowSceneEventDispatch = false;
                if (useM22Policy && i >= kNearActive) {
                    ac.ActiveBoneCount = 8;
                }
            }
            actors.push_back(e);
        }

        scene.OnRuntimeStart(&physics);
        for (size_t i = 0; i < totalN; ++i) {
            const UUID entityUUID(100000ull + i);
            scene.GetScheduler().Register({entityUUID, UUID(200000ull + i), "ai"}, 1, 2, 0,
                [&dispatchHash, entityUUID](uint64_t elapsed) {
                    dispatchHash = HashMix(dispatchHash, static_cast<uint64_t>(entityUUID) ^ elapsed);
                });
        }

        for (size_t t = 0; t < m.WarmupTicks; ++t) {
            scene.ExecuteFixedTick(Timestep(kFixedDt), &physics);
        }

        scene.EnablePhaseTimings(true);
        scene.ClearPhaseTimings();
        const uint64_t dispatchesBefore = scene.GetScheduler().GetDispatchCount();
        uint64_t poseEvalBefore = 0;
        uint64_t poseSkipBefore = 0;
        for (auto e : actors) {
            if (auto* ac = scene.GetRegistry().try_get<AnimatorComponent>(e)) {
                poseEvalBefore += ac->ExecutedPoseEvalCount;
                poseSkipBefore += ac->SkippedPoseEvalCount;
            }
        }
        std::vector<uint64_t> tickNs;
        tickNs.reserve(m.MeasuredTicks);

        AllocMeasureScope allocScope;
        allocScope.Begin();
        for (size_t t = 0; t < m.MeasuredTicks; ++t) {
            const auto t0 = std::chrono::steady_clock::now();
            scene.ExecuteFixedTick(Timestep(kFixedDt), &physics);
            tickNs.push_back(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()));
            const auto& pStats = scene.GetPhysicsSyncStats();
            m.PhysicsSynced += pStats.ActiveBodiesSynced;
            m.PhysicsJustDeactivated += pStats.JustDeactivatedSynced;
        }
        allocScope.End();
        m.AllocsPerTick = static_cast<double>(allocScope.Count) / static_cast<double>(m.MeasuredTicks);
        m.AllocBytesPerTick = static_cast<double>(allocScope.Bytes) / static_cast<double>(m.MeasuredTicks);

        const auto& timings = scene.GetPhaseTimings();
        auto avgUs = [&](SimulationPhase phase) -> double {
            const auto& pt = timings[static_cast<size_t>(phase)];
            return pt.Invocations ? (static_cast<double>(pt.TotalNanoseconds) / static_cast<double>(pt.Invocations)) / 1000.0 : 0.0;
        };
        m.TotalTick = ComputePercentilesUs(std::move(tickNs));
        m.FixedControlsUsPerTick = avgUs(SimulationPhase::FixedControls);
        m.PhysicsStepUsPerTick = avgUs(SimulationPhase::Physics);
        m.PostStepSyncUsPerTick = avgUs(SimulationPhase::PostStepSync);
        m.AnimationVFXUsPerTick = avgUs(SimulationPhase::AnimationVFX);
        m.SchedulerDispatches = scene.GetScheduler().GetDispatchCount() - dispatchesBefore;
        m.FallbackAuditScans = scene.GetTransformPropagationMetrics().AuditPasses;
        m.SpatialCandidates = scene.GetSimulationSignificanceStats().EvaluatedEntities;
        m.TransformHistoryEntries = scene.GetTransformHistoryCount();

        uint64_t poseEvalAfter = 0;
        uint64_t poseSkipAfter = 0;
        for (auto e : actors) {
            if (auto* ac = scene.GetRegistry().try_get<AnimatorComponent>(e)) {
                poseEvalAfter += ac->ExecutedPoseEvalCount;
                poseSkipAfter += ac->SkippedPoseEvalCount;
            }
        }
        m.PoseEvaluations = poseEvalAfter - poseEvalBefore;
        m.PoseSkips = poseSkipAfter - poseSkipBefore;

        const auto ext0 = std::chrono::steady_clock::now();
        SceneExtractionOptions extOpts;
        extOpts.UpdateTransforms = false;
        extOpts.PresentationAlphaOverride = 0.5f;
        RenderWorld rw = ExtractRenderWorld(scene, extOpts);
        m.ExtractionUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - ext0).count();
        (void)rw;

        m.StateHash = HashSceneState(scene);
        m.DispatchHash = dispatchHash;
        scene.OnRuntimeStop(&physics);
        return m;
    }

    ScenarioMetrics RunScenarioBMovingSweep(size_t totalN, bool useM22Policy, const RigAssets& assets) {
        ScenarioMetrics m;
        m.Name = "ScenarioB_MovingSweep";
        m.Mode = useM22Policy ? "M22" : "FullRate";
        m.TotalEntities = totalN;
        m.WarmupTicks = 8;
        m.MeasuredTicks = 60;

        Scene scene;
        auto obs = scene.CreateEntityWithUUID(UUID(30000001ull), "SweepingObserver");
        scene.SetLocalTransform(obs, {-400.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        auto& obsPolicy = obs.AddComponent<SimulationPolicyComponent>();
        obsPolicy.OptIn = true;
        obsPolicy.InterestPoint = true;
        obsPolicy.PinnedFullRate = true;

        uint64_t dispatchHash = kBenchmarkSeed;
        std::vector<Entity> actors;
        actors.reserve(totalN);
        for (size_t i = 0; i < totalN; ++i) {
            auto e = scene.CreateEntityWithUUID(UUID(300000ull + i), "SweepActor");
            const float x = -400.0f + static_cast<float>(i) * 0.4f;
            const float z = static_cast<float>((static_cast<int>(i % 7) - 3) * 8);
            scene.SetLocalTransform(e, {x, 0.0f, z}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
            auto& pol = e.AddComponent<SimulationPolicyComponent>();
            pol.OptIn = useM22Policy;
            pol.AllowThrottle = useM22Policy;
            pol.AllowDormancy = useM22Policy;
            if ((i % 10) == 0) {
                auto anim = std::make_shared<Animator>(assets.Rig);
                anim->SetStateMachine(assets.StateMachineProto->Clone());
                e.AddComponent<SkeletalMeshComponent>(assets.SkelMesh);
                auto& ac = e.AddComponent<AnimatorComponent>(anim);
                ac.AllowSceneEventDispatch = false;
                if (useM22Policy) ac.ActiveBoneCount = 8;
            }
            actors.push_back(e);
        }

        scene.OnRuntimeStart();
        for (size_t i = 0; i < totalN; ++i) {
            const UUID uuid(300000ull + i);
            scene.GetScheduler().Register({uuid, UUID(400000ull + i), "sweep"}, 2, 2, 0,
                [&dispatchHash, uuid](uint64_t elapsed) {
                    dispatchHash = HashMix(dispatchHash, static_cast<uint64_t>(uuid) ^ elapsed);
                });
        }

        for (size_t t = 0; t < m.WarmupTicks; ++t) {
            scene.ExecuteFixedTick(Timestep(kFixedDt));
        }

        scene.EnablePhaseTimings(true);
        scene.ClearPhaseTimings();
        const uint64_t dispatchesBefore = scene.GetScheduler().GetDispatchCount();
        uint64_t poseEvalBefore = 0;
        uint64_t poseSkipBefore = 0;
        for (auto e : actors) {
            if (auto* ac = scene.GetRegistry().try_get<AnimatorComponent>(e)) {
                poseEvalBefore += ac->ExecutedPoseEvalCount;
                poseSkipBefore += ac->SkippedPoseEvalCount;
            }
        }
        std::vector<uint64_t> tickNs;
        tickNs.reserve(m.MeasuredTicks);

        double extAccumUs = 0.0;
        size_t extCount = 0;
        AllocMeasureScope allocScope;
        for (size_t t = 0; t < m.MeasuredTicks; ++t) {
            const float obsX = -400.0f + static_cast<float>(t) * 14.0f;
            scene.SetLocalTransform(obs, {obsX, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
            const auto t0 = std::chrono::steady_clock::now();
            allocScope.Begin();
            scene.ExecuteFixedTick(Timestep(kFixedDt));
            allocScope.End();
            m.AllocsPerTick += static_cast<double>(allocScope.Count);
            m.AllocBytesPerTick += static_cast<double>(allocScope.Bytes);
            tickNs.push_back(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()));

            if ((t % 10) == 0) {
                const auto e0 = std::chrono::steady_clock::now();
                SceneExtractionOptions opts;
                opts.UpdateTransforms = false;
                opts.PresentationAlphaOverride = 0.5f;
                RenderWorld w = ExtractRenderWorld(scene, opts);
                extAccumUs += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - e0).count();
                ++extCount;
                (void)w;
            }
        }
        m.AllocsPerTick /= static_cast<double>(m.MeasuredTicks);
        m.AllocBytesPerTick /= static_cast<double>(m.MeasuredTicks);

        const auto& timings = scene.GetPhaseTimings();
        auto avgUs = [&](SimulationPhase phase) -> double {
            const auto& pt = timings[static_cast<size_t>(phase)];
            return pt.Invocations ? (static_cast<double>(pt.TotalNanoseconds) / static_cast<double>(pt.Invocations)) / 1000.0 : 0.0;
        };
        m.TotalTick = ComputePercentilesUs(std::move(tickNs));
        m.FixedControlsUsPerTick = avgUs(SimulationPhase::FixedControls);
        m.PhysicsStepUsPerTick = avgUs(SimulationPhase::Physics);
        m.PostStepSyncUsPerTick = avgUs(SimulationPhase::PostStepSync);
        m.AnimationVFXUsPerTick = avgUs(SimulationPhase::AnimationVFX);
        m.ExtractionUs = extCount ? (extAccumUs / static_cast<double>(extCount)) : 0.0;
        m.SchedulerDispatches = scene.GetScheduler().GetDispatchCount() - dispatchesBefore;
        m.FallbackAuditScans = scene.GetTransformPropagationMetrics().AuditPasses;
        m.SpatialCandidates = scene.GetSimulationSignificanceStats().EvaluatedEntities;
        m.TransformHistoryEntries = scene.GetTransformHistoryCount();
        uint64_t poseEvalAfter = 0;
        uint64_t poseSkipAfter = 0;
        for (auto e : actors) {
            if (auto* ac = scene.GetRegistry().try_get<AnimatorComponent>(e)) {
                poseEvalAfter += ac->ExecutedPoseEvalCount;
                poseSkipAfter += ac->SkippedPoseEvalCount;
            }
        }
        m.PoseEvaluations = poseEvalAfter - poseEvalBefore;
        m.PoseSkips = poseSkipAfter - poseSkipBefore;
        m.StateHash = HashSceneState(scene);
        m.DispatchHash = dispatchHash;
        scene.OnRuntimeStop();
        return m;
    }

    ScenarioMetrics RunScenarioCAllNear(size_t totalN, bool useM22Policy, const RigAssets& assets) {
        ScenarioMetrics m;
        m.Name = "ScenarioC_AllNear";
        m.Mode = useM22Policy ? "M22" : "FullRate";
        m.TotalEntities = totalN;
        m.WarmupTicks = 10;
        m.MeasuredTicks = 40;

        Scene scene;
        auto obs = scene.CreateEntityWithUUID(UUID(50000001ull), "NearObserver");
        auto& obsPolicy = obs.AddComponent<SimulationPolicyComponent>();
        obsPolicy.OptIn = true;
        obsPolicy.InterestPoint = true;
        obsPolicy.PinnedFullRate = true;

        uint64_t dispatchHash = kBenchmarkSeed;
        std::vector<Entity> actors;
        actors.reserve(totalN);
        for (size_t i = 0; i < totalN; ++i) {
            auto e = scene.CreateEntityWithUUID(UUID(500000ull + i), "NearActor");
            const float angle = static_cast<float>(i) * 0.6180339f;
            const float radius = 1.0f + static_cast<float>(i % 15);
            scene.SetLocalTransform(e, {std::cos(angle) * radius, 0.0f, std::sin(angle) * radius},
                                    glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
            auto& pol = e.AddComponent<SimulationPolicyComponent>();
            pol.OptIn = useM22Policy;
            pol.AllowThrottle = useM22Policy;
            pol.AllowDormancy = useM22Policy;
            if ((i % 10) == 0) {
                auto anim = std::make_shared<Animator>(assets.Rig);
                anim->SetStateMachine(assets.StateMachineProto->Clone());
                e.AddComponent<SkeletalMeshComponent>(assets.SkelMesh);
                e.AddComponent<AnimatorComponent>(anim).AllowSceneEventDispatch = false;
            }
            actors.push_back(e);
        }

        scene.OnRuntimeStart();
        for (size_t i = 0; i < totalN; ++i) {
            const UUID uuid(500000ull + i);
            scene.GetScheduler().Register({uuid, UUID(600000ull + i), "all_near"}, 2, 2, 0,
                [&dispatchHash, uuid](uint64_t elapsed) {
                    dispatchHash = HashMix(dispatchHash, static_cast<uint64_t>(uuid) ^ elapsed);
                });
        }

        for (size_t t = 0; t < m.WarmupTicks; ++t) {
            scene.ExecuteFixedTick(Timestep(kFixedDt));
        }
        scene.EnablePhaseTimings(true);
        scene.ClearPhaseTimings();
        const uint64_t dispatchesBefore = scene.GetScheduler().GetDispatchCount();
        uint64_t poseEvalBefore = 0;
        uint64_t poseSkipBefore = 0;
        for (auto e : actors) {
            if (auto* ac = scene.GetRegistry().try_get<AnimatorComponent>(e)) {
                poseEvalBefore += ac->ExecutedPoseEvalCount;
                poseSkipBefore += ac->SkippedPoseEvalCount;
            }
        }
        std::vector<uint64_t> tickNs;
        tickNs.reserve(m.MeasuredTicks);

        AllocMeasureScope allocScope;
        allocScope.Begin();
        for (size_t t = 0; t < m.MeasuredTicks; ++t) {
            const auto t0 = std::chrono::steady_clock::now();
            scene.ExecuteFixedTick(Timestep(kFixedDt));
            tickNs.push_back(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()));
        }
        allocScope.End();
        m.AllocsPerTick = static_cast<double>(allocScope.Count) / static_cast<double>(m.MeasuredTicks);
        m.AllocBytesPerTick = static_cast<double>(allocScope.Bytes) / static_cast<double>(m.MeasuredTicks);

        const auto& timings = scene.GetPhaseTimings();
        auto avgUs = [&](SimulationPhase phase) -> double {
            const auto& pt = timings[static_cast<size_t>(phase)];
            return pt.Invocations ? (static_cast<double>(pt.TotalNanoseconds) / static_cast<double>(pt.Invocations)) / 1000.0 : 0.0;
        };
        m.TotalTick = ComputePercentilesUs(std::move(tickNs));
        m.FixedControlsUsPerTick = avgUs(SimulationPhase::FixedControls);
        m.PhysicsStepUsPerTick = avgUs(SimulationPhase::Physics);
        m.PostStepSyncUsPerTick = avgUs(SimulationPhase::PostStepSync);
        m.AnimationVFXUsPerTick = avgUs(SimulationPhase::AnimationVFX);
        m.SchedulerDispatches = scene.GetScheduler().GetDispatchCount() - dispatchesBefore;
        m.FallbackAuditScans = scene.GetTransformPropagationMetrics().AuditPasses;
        m.SpatialCandidates = scene.GetSimulationSignificanceStats().EvaluatedEntities;
        m.TransformHistoryEntries = scene.GetTransformHistoryCount();
        uint64_t poseEvalAfter = 0;
        uint64_t poseSkipAfter = 0;
        for (auto e : actors) {
            if (auto* ac = scene.GetRegistry().try_get<AnimatorComponent>(e)) {
                poseEvalAfter += ac->ExecutedPoseEvalCount;
                poseSkipAfter += ac->SkippedPoseEvalCount;
            }
        }
        m.PoseEvaluations = poseEvalAfter - poseEvalBefore;
        m.PoseSkips = poseSkipAfter - poseSkipBefore;
        m.StateHash = HashSceneState(scene);
        m.DispatchHash = dispatchHash;
        scene.OnRuntimeStop();
        return m;
    }

    struct MassWakeResult {
        double SteadyDormantUs = 0.0;
        double SpikeWakeUs = 0.0;
        double PostWakeRecoveryUs = 0.0;
        uint32_t DormantBodiesBeforeWake = 0;
        uint32_t WokenBodiesInOneTick = 0;
        uint32_t DetachedFailedRestores = 0;
        uint64_t AuditPasses = 0;
    };

    bool RunScenarioDMassWakeSpike(MassWakeResult& out) {
        PhysicsScene physics;
        Scene scene;

        auto floor = scene.CreateEntityWithUUID(UUID(70000001ull), "Floor");
        scene.SetLocalTransform(floor, {0.0f, -0.5f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        floor.AddComponent<CollisionShape3D>().HalfExtent = {1000.0f, 0.5f, 1000.0f};
        floor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;

        auto obs = scene.CreateEntityWithUUID(UUID(70000002ull), "Obs");
        scene.SetLocalTransform(obs, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        auto& obsPolicy = obs.AddComponent<SimulationPolicyComponent>();
        obsPolicy.OptIn = true;
        obsPolicy.InterestPoint = true;
        obsPolicy.PinnedFullRate = true;

        constexpr size_t kTotal = 1000;
        constexpr size_t kWakeGroup = 400;
        std::vector<Entity> wakeGroup;
        wakeGroup.reserve(kWakeGroup);

        for (size_t i = 0; i < kTotal; ++i) {
            auto e = scene.CreateEntityWithUUID(UUID(700000ull + i), "MassWakeActor");
            const bool inWakeCluster = (i < kWakeGroup);
            const float x = inWakeCluster ? (400.0f + float(i % 20) * 1.5f) : (2.0f + float((i - kWakeGroup) % 25) * 1.2f);
            const float z = inWakeCluster ? float(i / 20) * 1.5f : float((i - kWakeGroup) / 25) * 1.2f;
            scene.SetLocalTransform(e, {x, 0.5f, z}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
            auto& pol = e.AddComponent<SimulationPolicyComponent>();
            pol.OptIn = inWakeCluster;
            pol.AllowDormancy = inWakeCluster;
            pol.AllowPhysicsDetachment = inWakeCluster;
            e.AddComponent<CollisionShape3D>().HalfExtent = {0.35f, 0.35f, 0.35f};
            auto& rb = e.AddComponent<RigidBody3D>();
            rb.MotionType = BodyMotionType::Dynamic;
            rb.Mass = 1.0f;
            rb.GravityFactor = 0.0f;
            if (inWakeCluster) wakeGroup.push_back(e);
        }

        scene.OnRuntimeStart(&physics);
        for (int t = 0; t < 12; ++t) {
            scene.ExecuteFixedTick(Timestep(kFixedDt), &physics);
        }

        uint32_t dormantCount = 0;
        for (const auto& e : wakeGroup) {
            const auto& rb = e.GetComponent<RigidBody3D>();
            if (scene.IsSimulationDormant(static_cast<entt::entity>(e)) && !physics.IsBodyInSimulation(rb.RuntimeBodyID)) {
                ++dormantCount;
            }
        }
        out.DormantBodiesBeforeWake = dormantCount;
        SCORECARD_CHECK(dormantCount == kWakeGroup, "All 400 wakeCluster bodies dormant and detached prior to spike");

        const auto s0 = std::chrono::steady_clock::now();
        for (int t = 0; t < 5; ++t) scene.ExecuteFixedTick(Timestep(kFixedDt), &physics);
        out.SteadyDormantUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - s0).count() / 5.0;

        // Trigger simultaneous 400-body wake in 1 tick
        scene.SetLocalTransform(obs, {415.0f, 0.0f, 15.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        const auto w0 = std::chrono::steady_clock::now();
        scene.ExecuteFixedTick(Timestep(kFixedDt), &physics);
        out.SpikeWakeUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - w0).count();

        uint32_t woken = 0;
        uint32_t failed = 0;
        for (const auto& e : wakeGroup) {
            const auto& rb = e.GetComponent<RigidBody3D>();
            if (!scene.IsSimulationDormant(static_cast<entt::entity>(e)) && physics.IsBodyInSimulation(rb.RuntimeBodyID)) {
                ++woken;
            } else {
                ++failed;
            }
        }
        out.WokenBodiesInOneTick = woken;
        out.DetachedFailedRestores = failed;
        SCORECARD_CHECK(woken == kWakeGroup && failed == 0, "All 400 bodies woke cleanly within 1 fixed tick");

        const auto p0 = std::chrono::steady_clock::now();
        for (int t = 0; t < 5; ++t) scene.ExecuteFixedTick(Timestep(kFixedDt), &physics);
        out.PostWakeRecoveryUs = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - p0).count() / 5.0;
        out.AuditPasses = scene.GetTransformPropagationMetrics().AuditPasses;
        SCORECARD_CHECK(out.AuditPasses == 0, "Zero fallback audit scans in Scenario D");

        scene.OnRuntimeStop(&physics);
        return true;
    }

    struct DeterminismRunResult {
        uint64_t StateHash = 0;
        uint64_t DispatchHash = 0;
        uint64_t EventHash = 0;
        uint64_t CommittedTick = 0;
    };

    DeterminismRunResult RunGroupedTrace(const std::vector<float>& rawDts, bool useExternalPhysicsStep, const RigAssets& assets) {
        DeterminismRunResult res;
        PhysicsScene physics;
        Scene scene;

        auto floor = scene.CreateEntityWithUUID(UUID(800000ull), "Floor");
        scene.SetLocalTransform(floor, {0.0f, -0.5f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        floor.AddComponent<CollisionShape3D>().HalfExtent = {200.0f, 0.5f, 200.0f};
        floor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;

        auto obs = scene.CreateEntityWithUUID(UUID(800001ull), "Observer");
        scene.SetLocalTransform(obs, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        auto& obsPol = obs.AddComponent<SimulationPolicyComponent>();
        obsPol.OptIn = true;
        obsPol.InterestPoint = true;
        obsPol.PinnedFullRate = true;

        for (size_t i = 0; i < 40; ++i) {
            auto e = scene.CreateEntityWithUUID(UUID(810000ull + i), "DetActor");
            const float x = (i < 10) ? (4.0f + float(i)) : (45.0f + float(i) * 2.0f);
            scene.SetLocalTransform(e, {x, 0.5f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
            auto& pol = e.AddComponent<SimulationPolicyComponent>();
            pol.OptIn = true;
            pol.AllowThrottle = true;
            e.AddComponent<CollisionShape3D>().HalfExtent = {0.3f, 0.3f, 0.3f};
            auto& rb = e.AddComponent<RigidBody3D>();
            rb.MotionType = BodyMotionType::Dynamic;
            rb.Mass = 1.0f;
            rb.GravityFactor = 0.0f;

            if (i < 4) {
                auto anim = std::make_shared<Animator>(assets.Rig);
                anim->SetStateMachine(assets.StateMachineProto->Clone());
                e.AddComponent<AnimatorComponent>(anim).AllowSceneEventDispatch = false;
            }
        }

        uint64_t dispatchHash = kBenchmarkSeed;
        uint64_t eventHash = kBenchmarkSeed;
        scene.OnRuntimeStart(&physics);
        for (size_t i = 0; i < 40; ++i) {
            const UUID uuid(810000ull + i);
            auto ent = scene.GetEntityByUUID(uuid);
            scene.GetScheduler().Register({uuid, UUID(820000ull + i), "det"}, 2, 2, 0,
                [&, uuid, ent](uint64_t elapsed) mutable {
                    dispatchHash = HashMix(dispatchHash, static_cast<uint64_t>(uuid) ^ elapsed);
                    if (auto e = scene.GetEntityByUUID(uuid)) {
                        scene.QueuePhysicsLinearImpulse(e, {0.02f * static_cast<float>(elapsed), 0.0f, 0.0f}, false);
                    }
                });
        }

        if (!useExternalPhysicsStep) {
            SimulationDriver driver(kFixedDt);
            for (float rawDt : rawDts) {
                driver.AdvanceFrame(rawDt, scene, &physics);
            }
        } else {
            for (size_t t = 0; t < rawDts.size(); ++t) {
                physics.Step(kFixedDt);
                scene.OnUpdateRuntime(Timestep(kFixedDt), &physics);
            }
        }

        res.StateHash = HashSceneState(scene);
        res.DispatchHash = dispatchHash;
        res.EventHash = eventHash;
        res.CommittedTick = scene.GetLastCommittedTickId();
        scene.OnRuntimeStop(&physics);
        return res;
    }

    bool RunDeterminismAndParityMatrix(const RigAssets& assets) {
        // Groupings admitting exact 60 fixed ticks
        const std::vector<float> trace60x1(60, kFixedDt);
        const std::vector<float> trace30x2(30, kFixedDt * 2.0f);
        std::vector<float> traceJittery;
        for (int i = 0; i < 20; ++i) {
            traceJittery.push_back(kFixedDt * 0.5f);
            traceJittery.push_back(kFixedDt * 2.5f);
        } // 20 * 3.0 * kFixedDt == 60 fixed ticks

        const auto runA = RunGroupedTrace(trace60x1, false, assets);
        const auto runB = RunGroupedTrace(trace60x1, false, assets);
        const auto run2x = RunGroupedTrace(trace30x2, false, assets);
        const auto runJit = RunGroupedTrace(traceJittery, false, assets);
        const auto runExt = RunGroupedTrace(trace60x1, true, assets);

        std::cout << std::hex
                  << "  [Determinism Matrix]\n"
                  << "    1-tick/frame x1 : ticks=" << std::dec << runA.CommittedTick << std::hex
                  << " state=0x" << runA.StateHash << " dispatch=0x" << runA.DispatchHash << "\n"
                  << "    1-tick/frame rep: ticks=" << std::dec << runB.CommittedTick << std::hex
                  << " state=0x" << runB.StateHash << " dispatch=0x" << runB.DispatchHash << "\n"
                  << "    2-tick/frame    : ticks=" << std::dec << run2x.CommittedTick << std::hex
                  << " state=0x" << run2x.StateHash << " dispatch=0x" << run2x.DispatchHash << "\n"
                  << "    Jittery dt grp  : ticks=" << std::dec << runJit.CommittedTick << std::hex
                  << " state=0x" << runJit.StateHash << " dispatch=0x" << runJit.DispatchHash << "\n"
                  << "    OnUpdateRuntime : ticks=" << std::dec << runExt.CommittedTick << std::hex
                  << " state=0x" << runExt.StateHash << " dispatch=0x" << runExt.DispatchHash << std::dec << "\n";

        SCORECARD_CHECK(runA.CommittedTick == 60 && run2x.CommittedTick == 60 &&
                        runJit.CommittedTick == 60 && runExt.CommittedTick == 60,
                        "All frame groupings admitted and committed exact 60 fixed ticks");
        SCORECARD_CHECK(runA.StateHash == runB.StateHash && runA.DispatchHash == runB.DispatchHash,
                        "Repeat-run identical state & dispatch hashes");
        SCORECARD_CHECK(runA.StateHash == run2x.StateHash && runA.DispatchHash == run2x.DispatchHash,
                        "2-tick/frame grouping matches 1-tick/frame bit-for-bit");
        SCORECARD_CHECK(runA.StateHash == runJit.StateHash && runA.DispatchHash == runJit.DispatchHash,
                        "Variable jittery dt grouping matches 1-tick/frame bit-for-bit");
        SCORECARD_CHECK(runA.DispatchHash == runExt.DispatchHash,
                        "ExecuteFixedTick vs OnUpdateRuntime (external physics) dispatch parity");

        // Clock overload cap, FixedDt discontinuity, and reset check + Prefab round-trip check
        {
            Scene scene;
            auto obs = scene.CreateEntityWithUUID(UUID(900001ull), "ClockObs");
            auto& pol = obs.AddComponent<SimulationPolicyComponent>();
            pol.OptIn = true;
            pol.InterestPoint = true;
            pol.PinnedFullRate = true;

            SimulationDriver driver(kFixedDt);
            driver.GetClock().SetMaxAccumulator(0.25f);
            scene.OnRuntimeStart();

            const uint32_t clampedSteps = driver.AdvanceFrame(0.5f, scene, nullptr);
            SCORECARD_CHECK(clampedSteps == 8 && scene.GetLastCommittedTickId() == 8 &&
                            driver.GetClock().GetDiagnostics().OverloadDrops >= 1,
                            "Clock overload caps frame ticks at MaxTicksPerFrame=8");

            const uint64_t epochBefore = driver.GetClock().GetDiscontinuityEpoch();
            driver.GetClock().SetFixedTimestep(1.0f / 30.0f);
            driver.ExecuteFixedTick(1.0f / 30.0f, scene, nullptr);
            SCORECARD_CHECK(driver.GetClock().GetDiscontinuityEpoch() == epochBefore + 1 &&
                            scene.GetLastCommittedTickId() == 9,
                            "FixedDt discontinuity increments clock epoch while keeping monotonic ticks");

            const auto tmpDir = std::filesystem::temp_directory_path() / "axle_m22_scorecard_roundtrip";
            std::filesystem::create_directories(tmpDir);
            const auto prefabPath = tmpDir / "ScorecardActor.axleasset";
            SCORECARD_CHECK(PrefabSerializer::Serialize(prefabPath, obs), "Serialized SimulationPolicyComponent prefab");
            auto reloaded = PrefabSerializer::Deserialize(prefabPath, &scene);
            SCORECARD_CHECK(reloaded && reloaded.HasComponent<SimulationPolicyComponent>() &&
                            reloaded.GetComponent<SimulationPolicyComponent>().InterestPoint,
                            "Reloaded SimulationPolicyComponent cleanly via PrefabSerializer");
            std::error_code ec;
            std::filesystem::remove_all(tmpDir, ec);
            scene.OnRuntimeStop();
        }
        return true;
    }

    struct ContactCounters {
        uint32_t Enter = 0;
        uint32_t Stay = 0;
        uint32_t Exit = 0;
    };

    class ContactCounterScript final : public ScriptableEntity {
    public:
        ContactCounters* Counters = nullptr;
        void OnCollisionEnter(const CollisionInfo&) override {
            if (Counters) ++Counters->Enter;
        }
        void OnCollisionStay(const CollisionInfo&) override {
            if (Counters) ++Counters->Stay;
        }
        void OnCollisionExit(const CollisionInfo&) override {
            if (Counters) ++Counters->Exit;
        }
    };

    bool RunContactDivergenceGate() {
        auto runActiveParity = [](bool useM22) -> std::pair<ContactCounters, ContactCounters> {
            PhysicsScene physics;
            Scene scene;
            ContactCounters floorCounts{};
            ContactCounters boxCounts{};

            auto obs = scene.CreateEntityWithUUID(UUID(950001ull), "Obs");
            auto& obsPol = obs.AddComponent<SimulationPolicyComponent>();
            obsPol.OptIn = true;
            obsPol.InterestPoint = true;
            obsPol.PinnedFullRate = true;

            auto floor = scene.CreateEntityWithUUID(UUID(950002ull), "Floor");
            scene.SetLocalTransform(floor, {0.0f, -0.5f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
            floor.AddComponent<CollisionShape3D>().HalfExtent = {20.0f, 0.5f, 20.0f};
            floor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;
            auto& floorPol = floor.AddComponent<SimulationPolicyComponent>();
            floorPol.OptIn = useM22;
            floorPol.PinnedFullRate = true;
            floor.AddComponent<ScriptStackComponent>().AddScript<ContactCounterScript>("ContactCounter");

            auto box = scene.CreateEntityWithUUID(UUID(950003ull), "DropBox");
            scene.SetLocalTransform(box, {0.0f, 0.55f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
            box.AddComponent<CollisionShape3D>().HalfExtent = {0.5f, 0.5f, 0.5f};
            auto& rb = box.AddComponent<RigidBody3D>();
            rb.MotionType = BodyMotionType::Dynamic;
            rb.Mass = 1.0f;
            rb.GravityFactor = 1.0f;
            auto& boxPol = box.AddComponent<SimulationPolicyComponent>();
            boxPol.OptIn = useM22;
            boxPol.AllowThrottle = useM22;
            boxPol.AllowDormancy = useM22;
            boxPol.AllowPhysicsDetachment = useM22;
            box.AddComponent<ScriptStackComponent>().AddScript<ContactCounterScript>("ContactCounter");

            scene.OnRuntimeStart(&physics);
            dynamic_cast<ContactCounterScript*>(floor.GetComponent<ScriptStackComponent>().PrimarySlot()->GetInstance())->Counters = &floorCounts;
            dynamic_cast<ContactCounterScript*>(box.GetComponent<ScriptStackComponent>().PrimarySlot()->GetInstance())->Counters = &boxCounts;

            for (int t = 0; t < 20; ++t) {
                scene.ExecuteFixedTick(Timestep(kFixedDt), &physics);
            }
            scene.OnRuntimeStop(&physics);
            return {floorCounts, boxCounts};
        };

        const auto [floorFull, boxFull] = runActiveParity(false);
        const auto [floorM22, boxM22] = runActiveParity(true);
        SCORECARD_CHECK(floorFull.Enter >= 1 && boxFull.Enter >= 1 &&
                        floorFull.Enter == floorM22.Enter && floorFull.Stay == floorM22.Stay && floorFull.Exit == floorM22.Exit &&
                        boxFull.Enter == boxM22.Enter && boxFull.Stay == boxM22.Stay && boxFull.Exit == boxM22.Exit,
                        "Active contact Enter/Stay/Exit parity between FullRate and M22 has 0 divergence");

        // Sub-gate 2: Dormant detach emits synthetic Exit on surviving floor, and wake re-establishes Enter.
        PhysicsScene physics;
        Scene scene;
        ContactCounters floorCounts{};
        ContactCounters boxCounts{};

        auto obs = scene.CreateEntityWithUUID(UUID(960001ull), "Obs");
        auto& obsPol = obs.AddComponent<SimulationPolicyComponent>();
        obsPol.OptIn = true;
        obsPol.InterestPoint = true;
        obsPol.PinnedFullRate = true;

        auto floor = scene.CreateEntityWithUUID(UUID(960002ull), "Floor");
        scene.SetLocalTransform(floor, {0.0f, -0.5f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        floor.AddComponent<CollisionShape3D>().HalfExtent = {20.0f, 0.5f, 20.0f};
        floor.AddComponent<RigidBody3D>().MotionType = BodyMotionType::Static;
        auto& floorPol = floor.AddComponent<SimulationPolicyComponent>();
        floorPol.OptIn = true;
        floorPol.PinnedFullRate = true;
        floor.AddComponent<ScriptStackComponent>().AddScript<ContactCounterScript>("ContactCounter");

        auto box = scene.CreateEntityWithUUID(UUID(960003ull), "DormantBox");
        scene.SetLocalTransform(box, {0.0f, 0.55f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        box.AddComponent<CollisionShape3D>().HalfExtent = {0.5f, 0.5f, 0.5f};
        auto& rb = box.AddComponent<RigidBody3D>();
        rb.MotionType = BodyMotionType::Dynamic;
        rb.Mass = 1.0f;
        rb.GravityFactor = 1.0f;
        auto& boxPol = box.AddComponent<SimulationPolicyComponent>();
        boxPol.OptIn = true;
        boxPol.AllowDormancy = true;
        boxPol.AllowPhysicsDetachment = true;
        box.AddComponent<ScriptStackComponent>().AddScript<ContactCounterScript>("ContactCounter");

        scene.OnRuntimeStart(&physics);
        dynamic_cast<ContactCounterScript*>(floor.GetComponent<ScriptStackComponent>().PrimarySlot()->GetInstance())->Counters = &floorCounts;
        dynamic_cast<ContactCounterScript*>(box.GetComponent<ScriptStackComponent>().PrimarySlot()->GetInstance())->Counters = &boxCounts;

        for (int t = 0; t < 20; ++t) scene.ExecuteFixedTick(Timestep(kFixedDt), &physics);
        const uint32_t floorEnter1 = floorCounts.Enter;
        const uint32_t boxEnter1 = boxCounts.Enter;
        SCORECARD_CHECK(floorEnter1 >= 1 && boxEnter1 >= 1, "Initial active contact established");

        // Move observer far -> box detaches -> surviving floor observes Exit.
        scene.SetLocalTransform(obs, {600.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        for (int t = 0; t < 6; ++t) scene.ExecuteFixedTick(Timestep(kFixedDt), &physics);
        SCORECARD_CHECK(scene.IsSimulationDormant(static_cast<entt::entity>(box)) &&
                        !physics.IsBodyInSimulation(box.GetComponent<RigidBody3D>().RuntimeBodyID) &&
                        floorCounts.Exit >= 1,
                        "Dormant detachment emitted synthetic Exit on active floor");

        // Move observer back + slight lift -> box re-attaches and emits fresh Enter.
        scene.SetLocalTransform(box, {0.0f, 0.53f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        scene.SetLocalTransform(obs, {0.0f, 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
        for (int t = 0; t < 15; ++t) scene.ExecuteFixedTick(Timestep(kFixedDt), &physics);
        SCORECARD_CHECK(!scene.IsSimulationDormant(static_cast<entt::entity>(box)) &&
                        physics.IsBodyInSimulation(box.GetComponent<RigidBody3D>().RuntimeBodyID) &&
                        floorCounts.Enter > floorEnter1 && boxCounts.Enter > boxEnter1,
                        "Wake re-attachment re-establishes Enter contacts cleanly");

        std::cout << "  [ContactDivergence | ActiveDivergence=0 | DormantDetachExit=" << floorCounts.Exit
                  << " | WakeReEnter=" << floorCounts.Enter << "]\n";
        scene.OnRuntimeStop(&physics);
        return true;
    }

    class SteadyCounterScript final : public ScriptableEntity {
    public:
        inline static uint64_t FixedHits = 0;
        void OnFixedUpdate(Timestep) override { ++FixedHits; }
    };

    bool RunDormantScriptStackZeroScanCheck() {
        Scene scene;
        auto obs = scene.CreateEntityWithUUID(UUID(970001ull), "Obs");
        auto& obsPol = obs.AddComponent<SimulationPolicyComponent>();
        obsPol.OptIn = true;
        obsPol.InterestPoint = true;
        obsPol.PinnedFullRate = true;

        for (size_t i = 0; i < 4; ++i) {
            auto e = scene.CreateEntityWithUUID(UUID(970100ull + i), "NearScript");
            scene.SetLocalTransform(e, {2.0f + float(i), 0.0f, 0.0f}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
            auto& pol = e.AddComponent<SimulationPolicyComponent>();
            pol.OptIn = true;
            pol.AllowDormancy = true;
            e.AddComponent<ScriptStackComponent>().AddScript<SteadyCounterScript>("SteadyCounter");
        }
        for (size_t i = 0; i < 500; ++i) {
            auto e = scene.CreateEntityWithUUID(UUID(971000ull + i), "DormantScript");
            scene.SetLocalTransform(e, {500.0f + float(i % 20), 0.0f, float(i / 20)}, glm::quat(1, 0, 0, 0), glm::vec3(1.0f));
            auto& pol = e.AddComponent<SimulationPolicyComponent>();
            pol.OptIn = true;
            pol.AllowDormancy = true;
            e.AddComponent<ScriptStackComponent>().AddScript<SteadyCounterScript>("SteadyCounter");
        }

        scene.OnRuntimeStart();
        for (int t = 0; t < 4; ++t) scene.ExecuteFixedTick(Timestep(kFixedDt));
        const uint64_t scansBefore = SceneScriptBridge::GetFullSlotScanCount(scene);
        SteadyCounterScript::FixedHits = 0;

        AllocMeasureScope tickAllocScope;
        tickAllocScope.Begin();
        for (int t = 0; t < 40; ++t) {
            scene.ExecuteFixedTick(Timestep(kFixedDt));
        }
        tickAllocScope.End();

        const uint64_t scansAfter = SceneScriptBridge::GetFullSlotScanCount(scene);
        SCORECARD_CHECK(scansAfter == scansBefore, "Zero full ScriptStackComponent scans across 500 dormant entities");
        SCORECARD_CHECK(SteadyCounterScript::FixedHits == 40ull * 4ull, "Only 4 active scripts dispatched");

        AllocMeasureScope bridgeAllocScope;
        bridgeAllocScope.Begin();
        for (int t = 0; t < 40; ++t) {
            SceneScriptBridge::OnFixedUpdate(scene, Timestep(kFixedDt));
        }
        bridgeAllocScope.End();
        SCORECARD_CHECK(SteadyCounterScript::FixedHits == 80ull * 4ull, "40 direct OnFixedUpdate calls dispatched only 4 active scripts each");
        SCORECARD_CHECK(bridgeAllocScope.Count == 0, "Zero heap allocations in steady-state SceneScriptBridge::OnFixedUpdate with 500 dormant scripts");
        const double tickAllocsPerTick = static_cast<double>(tickAllocScope.Count) / 40.0;
        SCORECARD_CHECK(tickAllocsPerTick <= 120.0, "Steady-state 500-dormant-script ExecuteFixedTick stays bounded O(active)");

        std::cout << "  [DormantScriptGate | dormant=500 active=4 scans=" << (scansAfter - scansBefore)
                  << " bridgeAllocs=" << bridgeAllocScope.Count
                  << " tickAllocs=" << std::fixed << std::setprecision(2) << tickAllocsPerTick << "/t ("
                  << (static_cast<double>(tickAllocScope.Bytes) / 40.0) << "B)]\n";
        scene.OnRuntimeStop();
        return true;
    }

} // namespace

int main() {
    Axle::Log::Init();
    Axle::JobSystem::Init(4);
    Axle::PhysicsEngine::Init();

    struct ShutdownGuard {
        ~ShutdownGuard() {
            Axle::ScriptHotReloadManager::Get().Shutdown();
            Axle::PhysicsEngine::Shutdown();
            Axle::JobSystem::Shutdown();
        }
    } guard;

    const char* cfgName =
#if defined(_DEBUG)
        "Debug";
#else
        "Release";
#endif
    std::cout << "=====================================================================\n"
              << "  AxleEngine M22 Dense-Scene Scale Scorecard & Determinism Matrix\n"
              << "  Config=" << cfgName << " FixedDt=" << kFixedDt << "s Seed=0x"
              << std::hex << kBenchmarkSeed << std::dec
              << " WorkerThreads=" << Axle::JobSystem::GetTotalThreadCount()
              << " HWThreads=" << std::thread::hardware_concurrency() << "\n"
              << "=====================================================================\n";

    const auto assets = BuildScorecardRigAssets();

    // Scenario A: Sparse-Interest Scaling (N = 500, 5000, 10000)
    const auto a500Full = RunDenseScenarioA(500, false, assets);
    PrintMetricsLine(a500Full);
    const auto a500M22 = RunDenseScenarioA(500, true, assets);
    PrintMetricsLine(a500M22);
    const auto a5000Full = RunDenseScenarioA(5000, false, assets);
    PrintMetricsLine(a5000Full);
    const auto a5000M22 = RunDenseScenarioA(5000, true, assets);
    PrintMetricsLine(a5000M22);
    const auto a10000Full = RunDenseScenarioA(10000, false, assets);
    PrintMetricsLine(a10000Full);
    const auto a10000M22 = RunDenseScenarioA(10000, true, assets);
    PrintMetricsLine(a10000M22);
    for (const auto* m : {&a500Full, &a500M22, &a5000Full, &a5000M22, &a10000Full, &a10000M22}) {
        if (m->FallbackAuditScans != 0) {
            std::cerr << "FAIL: FallbackAuditScans != 0\n";
            return 1;
        }
    }
    if (a10000M22.SchedulerDispatches != a500M22.SchedulerDispatches ||
        a10000M22.DispatchHash != a500M22.DispatchHash ||
        a10000M22.PoseEvaluations != a500M22.PoseEvaluations ||
        a10000M22.PoseSkips == 0 ||
        a10000M22.TotalTick.P50Us >= a10000Full.TotalTick.P50Us ||
        a10000M22.AllocsPerTick > a500M22.AllocsPerTick + 4.0 ||
        a10000M22.AllocsPerTick > a10000Full.AllocsPerTick + 1.0) {
        std::cerr << "FAIL: Scenario A constant-active dispatch/scaling/alloc check failed\n";
        return 1;
    }

    // Scenario B: Moving-Interest Sweep (N = 2000)
    const auto bFull = RunScenarioBMovingSweep(2000, false, assets);
    PrintMetricsLine(bFull);
    const auto bM22 = RunScenarioBMovingSweep(2000, true, assets);
    PrintMetricsLine(bM22);
    if (bM22.FallbackAuditScans != 0 ||
        bM22.SchedulerDispatches >= bFull.SchedulerDispatches ||
        bM22.PoseEvaluations >= bFull.PoseEvaluations ||
        bM22.PoseSkips == 0) {
        std::cerr << "FAIL: Scenario B moving sweep check failed\n";
        return 1;
    }

    // Scenario C: All-Near Control (N = 500)
    const auto cFull = RunScenarioCAllNear(500, false, assets);
    PrintMetricsLine(cFull);
    const auto cM22 = RunScenarioCAllNear(500, true, assets);
    PrintMetricsLine(cM22);
    if (cM22.FallbackAuditScans != 0 ||
        cM22.StateHash != cFull.StateHash ||
        cM22.DispatchHash != cFull.DispatchHash) {
        std::cerr << "FAIL: Scenario C all-near parity check failed\n";
        return 1;
    }

    // Scenario D: Mass-Wake Spike (N = 1000, 400 simultaneous wakes)
    MassWakeResult dRes{};
    if (!RunScenarioDMassWakeSpike(dRes)) return 1;
    std::cout << std::fixed << std::setprecision(2)
              << "  [ScenarioD_MassWake | M22 | N=1000, wake=400] dormantBodies=" << dRes.DormantBodiesBeforeWake
              << " woken1Tick=" << dRes.WokenBodiesInOneTick
              << " failed=" << dRes.DetachedFailedRestores
              << " steadyDormant=" << dRes.SteadyDormantUs << "us"
              << " spikeWakeTick=" << dRes.SpikeWakeUs << "us"
              << " postWakeSteady=" << dRes.PostWakeRecoveryUs << "us"
              << " audit=" << dRes.AuditPasses << "\n";

    // Determinism & Frame-Grouping Parity Matrix
    if (!RunDeterminismAndParityMatrix(assets)) return 1;

    // Contact / Gameplay Divergence Gate & 500-Dormant-Script Zero-Scan Gate
    if (!RunContactDivergenceGate()) return 1;
    if (!RunDormantScriptStackZeroScanCheck()) return 1;

    std::cout << "M22 SCALE SCORECARD: ALL GATES PASS\n";
    return 0;
}
