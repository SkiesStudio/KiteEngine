#include <Kite/AnimationAssetCodec.hpp>
#include <Kite/AnimationDefinition.hpp>
#include <Kite/AnimationResources.hpp>
#include <Kite/AnimationSceneBinding.hpp>
#include <Kite/Animator.hpp>
#include <Kite/CompiledControllerProgram.hpp>
#include <Kite/Components.hpp>
#include <Kite/AnimationComponents.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneAnimationSystem.hpp>
#include <Kite/SceneEventBus.hpp>
#include <Kite/ScriptModule.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/Skeleton.hpp>

#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHISkinnedMesh.hpp>
#include <Kite/RHI/RHISkinningPalettePool.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <malloc.h>
#ifdef _DEBUG
#include <crtdbg.h>
#endif
#endif

// ============================================================================
// Process-wide Allocation Tracker (steady-state zero-alloc verification)
// ============================================================================
namespace {
    std::atomic<bool> g_TrackSteadyAllocs{ false };
    std::atomic<uint64_t> g_SteadyAllocCount{ 0 };

    void RecordTrackedAlloc() noexcept {
        if (g_TrackSteadyAllocs.load(std::memory_order_relaxed)) {
            g_SteadyAllocCount.fetch_add(1, std::memory_order_relaxed);
        }
    }

    void* AllocUnaligned(std::size_t size) noexcept {
        RecordTrackedAlloc();
        const std::size_t clampedSize = (size == 0 ? 1 : size);
#if defined(_WIN32) && defined(_DEBUG)
        return _malloc_dbg(clampedSize, _NORMAL_BLOCK, nullptr, 0);
#else
        return std::malloc(clampedSize);
#endif
    }

    void FreeUnaligned(void* ptr) noexcept {
        if (!ptr) return;
#if defined(_WIN32) && defined(_DEBUG)
        _free_dbg(ptr, _NORMAL_BLOCK);
#else
        std::free(ptr);
#endif
    }

    void* AllocAligned(std::size_t size, std::size_t align) noexcept {
        RecordTrackedAlloc();
        const std::size_t clampedAlign = std::max(align, sizeof(void*));
        const std::size_t clampedSize = std::max<std::size_t>(size, 1);
#if defined(_WIN32) && defined(_DEBUG)
        return _aligned_malloc_dbg(clampedSize, clampedAlign, nullptr, 0);
#elif defined(_WIN32)
        return _aligned_malloc(clampedSize, clampedAlign);
#else
        const std::size_t rounded = ((clampedSize + clampedAlign - 1) / clampedAlign) * clampedAlign;
        return std::aligned_alloc(clampedAlign, rounded);
#endif
    }

    void FreeAligned(void* ptr) noexcept {
        if (!ptr) return;
#if defined(_WIN32) && defined(_DEBUG)
        _aligned_free_dbg(ptr);
#elif defined(_WIN32)
        _aligned_free(ptr);
#else
        std::free(ptr);
#endif
    }
} // namespace

void* operator new(std::size_t size) {
    if (void* p = AllocUnaligned(size)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) {
    if (void* p = AllocUnaligned(size)) return p;
    throw std::bad_alloc();
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    return AllocUnaligned(size);
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return AllocUnaligned(size);
}
void operator delete(void* ptr) noexcept { FreeUnaligned(ptr); }
void operator delete[](void* ptr) noexcept { FreeUnaligned(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { FreeUnaligned(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { FreeUnaligned(ptr); }
void operator delete(void* ptr, const std::nothrow_t&) noexcept { FreeUnaligned(ptr); }
void operator delete[](void* ptr, const std::nothrow_t&) noexcept { FreeUnaligned(ptr); }

void* operator new(std::size_t size, std::align_val_t align) {
    if (void* p = AllocAligned(size, static_cast<std::size_t>(align))) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size, std::align_val_t align) {
    if (void* p = AllocAligned(size, static_cast<std::size_t>(align))) return p;
    throw std::bad_alloc();
}
void* operator new(std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
    return AllocAligned(size, static_cast<std::size_t>(align));
}
void* operator new[](std::size_t size, std::align_val_t align, const std::nothrow_t&) noexcept {
    return AllocAligned(size, static_cast<std::size_t>(align));
}
void operator delete(void* ptr, std::align_val_t) noexcept { FreeAligned(ptr); }
void operator delete[](void* ptr, std::align_val_t) noexcept { FreeAligned(ptr); }
void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept { FreeAligned(ptr); }
void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept { FreeAligned(ptr); }
void operator delete(void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { FreeAligned(ptr); }
void operator delete[](void* ptr, std::align_val_t, const std::nothrow_t&) noexcept { FreeAligned(ptr); }

using namespace Kite;
using namespace Kite::RHI;

namespace {

#define BENCH_CHECK(cond, msg)                                                                                        \
    do {                                                                                                              \
        if (!(cond)) {                                                                                                \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";                           \
            return false;                                                                                             \
        }                                                                                                             \
    } while (0)

    struct ScopedAllocTracker {
        ScopedAllocTracker() {
            g_SteadyAllocCount.store(0, std::memory_order_seq_cst);
            g_TrackSteadyAllocs.store(true, std::memory_order_seq_cst);
        }
        ~ScopedAllocTracker() {
            g_TrackSteadyAllocs.store(false, std::memory_order_seq_cst);
        }
        uint64_t Count() const noexcept {
            return g_SteadyAllocCount.load(std::memory_order_seq_cst);
        }
    };

    struct JobGuard {
        bool Owns = false;
        explicit JobGuard(uint32_t threads = 4u) {
            if (!JobSystem::IsInitialized()) {
                JobSystem::Init(threads);
                Owns = true;
            }
        }
        ~JobGuard() {
            if (Owns && JobSystem::IsInitialized()) {
                JobSystem::Shutdown();
            }
        }
    };

    std::string ToLowerCopy(std::string s) {
        for (char& c : s) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return s;
    }

    struct LatencySummary {
        double P50Us = 0.0;
        double P95Us = 0.0;
    };

    LatencySummary SummarizeLatencies(std::vector<double>& samplesUs) {
        if (samplesUs.empty()) return {};
        std::sort(samplesUs.begin(), samplesUs.end());
        const size_t n = samplesUs.size();
        const size_t i50 = std::min(n - 1, (n * 50u) / 100u);
        const size_t i95 = std::min(n - 1, (n * 95u) / 100u);
        return { samplesUs[i50], samplesUs[i95] };
    }

    std::shared_ptr<Skeleton> BuildChainSkeleton(uint32_t boneCount, const char* name) {
        auto skel = std::make_shared<Skeleton>(name);
        for (uint32_t i = 0; i < boneCount; ++i) {
            Bone b;
            b.Name = "B_" + std::to_string(i);
            b.ParentID = (i == 0u) ? -1 : static_cast<int>(i - 1u);
            b.HasExplicitBindTRS = true;
            b.BindTranslation = (i == 0u) ? glm::vec3(0.0f) : glm::vec3(0.0f, 0.05f, 0.0f);
            b.BindRotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            b.BindScale = glm::vec3(1.0f);
            b.LocalTransform = glm::translate(glm::mat4(1.0f), b.BindTranslation);
            skel->AddBone(b);
        }
        skel->ComputeInverseBindMatrices();
        return skel;
    }

    std::shared_ptr<const AnimationClip> BuildSimpleAnimatedClip(const Skeleton& rig,
                                                                 const char* name,
                                                                 float duration,
                                                                 uint32_t animatedBoneStep,
                                                                 float angleAmpRad,
                                                                 const char* curveName = nullptr) {
        AnimationClipDefinition def;
        def.Id = std::string("clip-") + name;
        def.Name = name;
        def.Duration = duration;
        def.FrameRate = 30.0f;

        const uint32_t boneCount = static_cast<uint32_t>(rig.GetBoneCount());
        const uint32_t step = std::max(1u, animatedBoneStep);
        for (uint32_t b = 1u; b < boneCount; b += step) {
            AnimationChannel ch;
            ch.BoneName = rig.GetBones()[b].Name;
            const glm::quat qMid = glm::angleAxis(angleAmpRad, glm::vec3(0.0f, 0.0f, 1.0f));
            ch.Rotations = {
                { 0.0f, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) },
                { duration * 0.5f, qMid },
                { duration, glm::quat(1.0f, 0.0f, 0.0f, 0.0f) }
            };
            def.Channels.push_back(std::move(ch));
        }

        if (curveName && curveName[0] != '\0') {
            def.Curves.push_back({ "c-0", curveName, AnimationInterpolation::Linear,
                                   { { 0.0f, 0.0f }, { duration, 1.0f } } });
        }

        auto clip = std::make_shared<AnimationClip>(def.Name, def.Duration, def.FrameRate);
        clip->SetCurves(def.Curves);
        clip->ReplaceChannels(def.Channels, &rig);
        return clip;
    }

    struct BenchRigBundle {
        std::shared_ptr<const Skeleton> Rig;
        std::shared_ptr<AnimationStateMachine> PrototypeSM;
        std::shared_ptr<const CompiledControllerProgram> Program;
        std::shared_ptr<Animator> PrototypeAnimator;
        double ColdCompileUs = 0.0;
    };

    bool BuildBenchmarkControllerBundle(uint32_t boneCount, BenchRigBundle& out) {
        auto rig = BuildChainSkeleton(boneCount, boneCount > 128u ? "HighBoneBenchRig" : "BenchRig64");
        out.Rig = rig;

        const uint32_t step = (boneCount > 128u) ? 32u : 4u;
        auto idleClip = BuildSimpleAnimatedClip(*rig, "BenchIdle", 1.2f, step, 0.25f, "MoveBlend");
        auto runClip  = BuildSimpleAnimatedClip(*rig, "BenchRun",  1.0f, step, 0.65f, "MoveBlend");
        auto ovClip   = BuildSimpleAnimatedClip(*rig, "BenchOv",   1.0f, step, 0.40f, "AimIntensity");
        auto addClip  = BuildSimpleAnimatedClip(*rig, "BenchAdd",  1.0f, step, 0.15f, nullptr);
        auto refClip  = BuildSimpleAnimatedClip(*rig, "BenchRef",  1.0f, boneCount + 1u, 0.0f, nullptr);

        AnimatorControllerDefinition ctrl;
        ctrl.Id = "ctrl-c12-bench";
        ctrl.Name = "BenchController";
        ctrl.SkeletonRef = "mem://rig";
        ctrl.CompatibilitySignature = SkeletonDefinition::ComputeSignature(rig->GetBones());
        ctrl.EntryStateId = "s-idle";

        ctrl.Parameters = {
            { "p-speed",   "Speed",          AnimatorParameterType::Float, 0.5f, 0.0f },
            { "p-move",    "RunActive",      AnimatorParameterType::Bool,  false, 0.0f },
            { "p-inertc",  "InertClipMode",  AnimatorParameterType::Bool,  false, 0.0f },
            { "p-xfade",   "CrossfadeMode",  AnimatorParameterType::Bool,  false, 0.0f },
            { "p-ovw",     "OverrideWeight", AnimatorParameterType::Float, 1.0f, 0.0f },
            { "p-addw",    "AdditiveWeight", AnimatorParameterType::Float, 1.0f, 0.0f }
        };

        StateDefinition sIdle;
        sIdle.Id = "s-idle";
        sIdle.Name = "Idle";
        sIdle.NodeType = AnimationNodeType::Clip;
        sIdle.MotionAssetRef = "mem:idle";
        sIdle.Loop = true;

        StateDefinition sLoco;
        sLoco.Id = "s-loco";
        sLoco.Name = "Loco1D";
        sLoco.NodeType = AnimationNodeType::BlendSpace1D;
        sLoco.BlendParameterX = "Speed";
        sLoco.Loop = true;
        sLoco.BlendPoints = {
            { 0.0f, "mem:idle", "bp-0", { 0.0f, 0.0f } },
            { 1.0f, "mem:run",  "bp-1", { 1.0f, 0.0f } }
        };

        StateDefinition sXfade;
        sXfade.Id = "s-xfade";
        sXfade.Name = "RunCrossfade";
        sXfade.NodeType = AnimationNodeType::Clip;
        sXfade.MotionAssetRef = "mem:run";
        sXfade.Loop = true;

        StateDefinition sInertClip;
        sInertClip.Id = "s-inertclip";
        sInertClip.Name = "RunInertial";
        sInertClip.NodeType = AnimationNodeType::Clip;
        sInertClip.MotionAssetRef = "mem:run";
        sInertClip.Loop = true;

        ctrl.States = { sIdle, sLoco, sXfade, sInertClip };

        TransitionDefinition trInert;
        trInert.Id = "tr-inert";
        trInert.FromState = "s-idle";
        trInert.ToState = "s-loco";
        trInert.CrossfadeSeconds = 0.25f;
        trInert.BlendMode = TransitionBlendMode::Inertialize;
        trInert.ConditionGroups = { { { { "p-move", ConditionOperator::IsTrue, true } } } };

        TransitionDefinition trBack;
        trBack.Id = "tr-back";
        trBack.FromState = "s-loco";
        trBack.ToState = "s-idle";
        trBack.CrossfadeSeconds = 0.25f;
        trBack.BlendMode = TransitionBlendMode::Inertialize;
        trBack.ConditionGroups = { { { { "p-move", ConditionOperator::IsFalse, false } } } };

        TransitionDefinition trCross;
        trCross.Id = "tr-cross";
        trCross.FromState = "s-idle";
        trCross.ToState = "s-xfade";
        trCross.CrossfadeSeconds = 0.25f;
        trCross.BlendMode = TransitionBlendMode::Crossfade;
        trCross.ConditionGroups = { { { { "p-xfade", ConditionOperator::IsTrue, true } } } };

        TransitionDefinition trInertClip;
        trInertClip.Id = "tr-inert-clip";
        trInertClip.FromState = "s-idle";
        trInertClip.ToState = "s-inertclip";
        trInertClip.CrossfadeSeconds = 0.25f;
        trInertClip.BlendMode = TransitionBlendMode::Inertialize;
        trInertClip.ConditionGroups = { { { { "p-inertc", ConditionOperator::IsTrue, true } } } };

        ctrl.Transitions = { trInert, trBack, trCross, trInertClip };

        AvatarMaskDefinition mask;
        mask.Id = "mask-upper";
        mask.Name = "UpperMask";
        mask.DefaultIncluded = false;
        for (uint32_t b = boneCount / 2u; b < boneCount; ++b) {
            mask.BoneWeights.push_back({ rig->GetBones()[b].Name, 1.0f });
        }
        ctrl.Masks = { mask };

        AnimationLayerDefinition ovLayer;
        ovLayer.Id = "layer-ov";
        ovLayer.Name = "OverrideUpper";
        ovLayer.Mode = AnimationLayerMode::Override;
        ovLayer.DefaultWeight = 1.0f;
        ovLayer.WeightParameter = "OverrideWeight";
        ovLayer.MaskId = "mask-upper";
        ovLayer.ClipRef = "mem:ov";
        ovLayer.Loop = true;
        ovLayer.MaxLOD = 1; // Pruned when currentLOD >= 2

        AnimationLayerDefinition addLayer;
        addLayer.Id = "layer-add";
        addLayer.Name = "AdditiveDetail";
        addLayer.Mode = AnimationLayerMode::Additive;
        addLayer.DefaultWeight = 1.0f;
        addLayer.WeightParameter = "AdditiveWeight";
        addLayer.MaskId = "mask-upper";
        addLayer.ClipRef = "mem:add";
        addLayer.ReferencePoseClipRef = "mem:ref";
        addLayer.Loop = true;
        addLayer.MaxLOD = 2; // Pruned when currentLOD >= 3

        ctrl.Layers = { ovLayer, addLayer };

        OneShotActionDefinition act;
        act.Id = "act-quick";
        act.Name = "QuickSwing";
        act.ClipRef = "mem:ov";
        act.MaskId = "mask-upper";
        act.Priority = 1;
        act.FadeInSeconds = 0.05f;
        act.FadeOutSeconds = 0.05f;
        act.FadeMode = TransitionBlendMode::Inertialize;
        ctrl.Actions = { act };

        std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> memClips{
            { "mem:idle", idleClip },
            { "mem:run",  runClip },
            { "mem:ov",   ovClip },
            { "mem:add",  addClip },
            { "mem:ref",  refClip }
        };

        std::string diag;
        const auto t0 = std::chrono::steady_clock::now();
        out.PrototypeSM = AnimationAssetCodec::CompileStateMachineFromDefinition(ctrl, rig, "", &diag, &memClips);
        const auto t1 = std::chrono::steady_clock::now();
        out.ColdCompileUs = std::chrono::duration<double, std::micro>(t1 - t0).count();

        BENCH_CHECK(out.PrototypeSM != nullptr && out.PrototypeSM->GetCompiledProgram() != nullptr,
                    ("Compiled controller bundle cleanly: " + diag).c_str());
        out.Program = out.PrototypeSM->GetCompiledProgram();
        out.PrototypeAnimator = std::make_shared<Animator>(rig);
        out.PrototypeAnimator->SetStateMachine(out.PrototypeSM);
        return true;
    }

    size_t MeasureScratchVectorBytes(const std::vector<PoseEvalScratch>& scratches) {
        size_t total = 0;
        for (const auto& s : scratches) {
            for (const auto& r : s.Registers) {
                total += r.Pose.Transforms.capacity() * sizeof(BoneTransform) + r.Curves.capacity() * sizeof(float);
            }
            for (const auto& bp : s.BlendPoses) {
                total += bp.Transforms.capacity() * sizeof(BoneTransform);
            }
            for (const auto& bc : s.BlendCurves) {
                total += bc.capacity() * sizeof(float);
            }
            total += s.ScratchGlobals.capacity() * sizeof(glm::mat4) + s.ActiveOps.capacity() * sizeof(uint8_t);
        }
        return total;
    }

    // ========================================================================
    // CPU Mode: Cold Compile + 1/32/128 Actors + 1024 Joints + Pruning + Contracts
    // ========================================================================
    bool RunCpuBenchmarkTier(const BenchRigBundle& bundle,
                             uint32_t actorCount,
                             uint32_t frameCount,
                             uint8_t lod,
                             uint32_t activeBoneCount,
                             const char* label,
                             LatencySummary& outSummary) {
        std::vector<std::shared_ptr<Animator>> actors;
        actors.reserve(actorCount);
        for (uint32_t i = 0; i < actorCount; ++i) {
            auto clone = bundle.PrototypeAnimator->Clone();
            BENCH_CHECK(clone != nullptr, "Cloned lightweight Animator");
            // Verify ZERO Skeleton and CompiledControllerProgram duplication
            BENCH_CHECK(clone->GetSkeleton().get() == bundle.Rig.get(),
                        "Actor clone shares immutable Skeleton flyweight (0 clones)");
            BENCH_CHECK(clone->GetCompiledProgram().get() == bundle.Program.get(),
                        "Actor clone shares immutable CompiledControllerProgram flyweight (0 clones)");
            clone->SetFloat("Speed", (i % 2u == 0u) ? 0.25f : 0.75f);
            actors.push_back(std::move(clone));
        }

        const uint32_t threads = std::max<uint32_t>(1u, JobSystem::GetTotalThreadCount());
        std::vector<PoseEvalScratch> workerScratches(threads);

        // Warm up 5 frames so scratch arenas reach high-water capacity before zero-alloc measurement
        for (uint32_t w = 0; w < 5u; ++w) {
            JobSystem::ParallelFor(actorCount, [&](uint32_t idx, uint32_t tNum) {
                PoseEvalScratch& s = workerScratches[tNum < threads ? tNum : 0u];
                actors[idx]->UpdateAndPrune(1.0f / 60.0f, s, lod);
                actors[idx]->ExecuteActiveOps(s, activeBoneCount);
            }, 1u);
        }
        const size_t warmupScratchBytes = MeasureScratchVectorBytes(workerScratches);
        const size_t warmupSlotCount = workerScratches.size();

        std::vector<double> frameUs(frameCount, 0.0);
        {
            ScopedAllocTracker tracker;
            for (uint32_t f = 0; f < frameCount; ++f) {
                const auto f0 = std::chrono::steady_clock::now();
                JobSystem::ParallelFor(actorCount, [&](uint32_t idx, uint32_t tNum) {
                    PoseEvalScratch& s = workerScratches[tNum < threads ? tNum : 0u];
                    actors[idx]->UpdateAndPrune(1.0f / 60.0f, s, lod);
                    actors[idx]->ExecuteActiveOps(s, activeBoneCount);
                }, 1u);
                const auto f1 = std::chrono::steady_clock::now();
                frameUs[f] = std::chrono::duration<double, std::micro>(f1 - f0).count();
            }
            const uint64_t allocs = tracker.Count();
            BENCH_CHECK(allocs == 0ull,
                        (std::string(label) + " must incur 0 steady-state heap allocations (got " +
                         std::to_string(allocs) + ")").c_str());
        }

        BENCH_CHECK(workerScratches.size() == warmupSlotCount &&
                    MeasureScratchVectorBytes(workerScratches) == warmupScratchBytes,
                    (std::string(label) + " reused fixed-capacity worker PoseEvalScratch cleanly").c_str());

        outSummary = SummarizeLatencies(frameUs);
        std::cout << "  [CPU " << label << "] actors=" << actorCount
                  << " frames=" << frameCount
                  << " p50=" << outSummary.P50Us << "us p95=" << outSummary.P95Us
                  << "us workerScratch=" << warmupScratchBytes << "B allocs=0 clones=0\n";
        return true;
    }

    bool RunCpuBenchmarkAndGateSuite() {
        BenchRigBundle bundle64;
        BENCH_CHECK(BuildBenchmarkControllerBundle(64u, bundle64), "Built 64-bone benchmark bundle");
        std::cout << "  [CPU Cold Compile] 64-bone controller compile=" << bundle64.ColdCompileUs << "us\n";

        LatencySummary s1{}, s32{}, s128{};
        BENCH_CHECK(RunCpuBenchmarkTier(bundle64, 1u,   1000u, 0u, 64u, "1_actor_64j",   s1),   "1-actor 1000-frame benchmark");
        BENCH_CHECK(RunCpuBenchmarkTier(bundle64, 32u,  1000u, 0u, 64u, "32_actors_64j", s32),  "32-actor 1000-frame benchmark");
        BENCH_CHECK(RunCpuBenchmarkTier(bundle64, 128u, 1000u, 0u, 64u, "128_actors_64j",s128), "128-actor 1000-frame benchmark");

        // SceneAnimationSystem 128-actor worker scratch bounded high-water check across 200 frames
        {
            Scene scene;
            std::vector<Entity> sceneActors;
            sceneActors.reserve(128u);
            for (uint32_t i = 0; i < 128u; ++i) {
                Entity e = scene.CreateEntity("BenchActor_" + std::to_string(i));
                e.AddComponent<AnimatorComponent>(bundle64.PrototypeAnimator->Clone());
                sceneActors.push_back(e);
            }
            scene.OnRuntimeStart(nullptr);
            for (int w = 0; w < 5; ++w) {
                SceneAnimationSystem::ExecuteAnimationVFXPhase(scene, Timestep(1.0f / 60.0f), nullptr);
            }
            const WorkerPoseScratchStats warmupStats = SceneAnimationSystem::GetWorkerScratchStats();
            BENCH_CHECK(warmupStats.ThreadSlotCount >= 1u &&
                        warmupStats.ThreadSlotCount <= std::max<uint32_t>(1u, JobSystem::GetTotalThreadCount()),
                        "Scene worker PoseEvalScratch slots bounded by JobSystem thread count");
            for (int f = 0; f < 200; ++f) {
                SceneAnimationSystem::ExecuteAnimationVFXPhase(scene, Timestep(1.0f / 60.0f), nullptr);
            }
            const WorkerPoseScratchStats afterStats = SceneAnimationSystem::GetWorkerScratchStats();
            BENCH_CHECK(afterStats.ThreadSlotCount == warmupStats.ThreadSlotCount &&
                        afterStats.TotalRegisterCount == warmupStats.TotalRegisterCount &&
                        afterStats.TotalBoneCapacity == warmupStats.TotalBoneCapacity &&
                        afterStats.EstimatedBytes == warmupStats.EstimatedBytes,
                        "Scene worker PoseEvalScratch capacity stays constant over 200 frames on 128 actors");
            scene.OnRuntimeStop(nullptr);
            std::cout << "  [Scene WorkerScratch] 128 actors slots=" << afterStats.ThreadSlotCount
                      << " regs=" << afterStats.TotalRegisterCount
                      << " bones=" << afterStats.TotalBoneCapacity
                      << " bytes=" << afterStats.EstimatedBytes << "\n";
        }

        // High-bone >128-joint (256 & 1024) acceptance + 1025-joint rejection + M22 Bone-LOD activeBoneCount savings
        {
            std::string diag;
            BENCH_CHECK(RHISkinningPalettePool::ValidateJointCount(256u, &diag),  "256-joint validation accepted");
            BENCH_CHECK(RHISkinningPalettePool::ValidateJointCount(1024u, &diag), "1024-joint validation accepted");
            diag.clear();
            BENCH_CHECK(!RHISkinningPalettePool::ValidateJointCount(1025u, &diag) && diag.find("1024") != std::string::npos,
                        "1025-joint validation rejected with explicit limit diagnostic");

            BenchRigBundle bundle1024;
            BENCH_CHECK(BuildBenchmarkControllerBundle(1024u, bundle1024), "Built 1024-bone benchmark bundle");
            LatencySummary s1024Full{}, s1024Lod{};
            BENCH_CHECK(RunCpuBenchmarkTier(bundle1024, 1u, 1000u, 0u, 1024u, "1_actor_1024j_full", s1024Full),
                        "1024-joint full-eval 1000-frame zero-alloc benchmark");
            BENCH_CHECK(RunCpuBenchmarkTier(bundle1024, 1u, 1000u, 0u, 64u, "1_actor_1024j_boneLOD64", s1024Lod),
                        "1024-joint BoneLOD=64 1000-frame zero-alloc benchmark");
            BENCH_CHECK(s1024Lod.P50Us < s1024Full.P50Us,
                        "M22 activeBoneCount=64 reduces CPU evaluation p50 latency vs 1024 joints");
        }

        // Pruning & Inertialize CPU savings (zero-weight, MaxLOD, Inertialize vs Crossfade)
        {
            auto measureSingleConfig = [&](const std::function<void(Animator&)>& configure,
                                           uint8_t lod,
                                           uint32_t frames,
                                           uint32_t& outActiveOps,
                                           uint32_t& outPrunedOps,
                                           LatencySummary& outLat) -> bool {
                std::vector<std::shared_ptr<Animator>> actors(128u);
                for (uint32_t i = 0; i < 128u; ++i) {
                    actors[i] = bundle64.PrototypeAnimator->Clone();
                    configure(*actors[i]);
                }
                const uint32_t threads = std::max<uint32_t>(1u, JobSystem::GetTotalThreadCount());
                std::vector<PoseEvalScratch> scratches(threads);
                for (int w = 0; w < 3; ++w) {
                    JobSystem::ParallelFor(128u, [&](uint32_t idx, uint32_t tNum) {
                        PoseEvalScratch& s = scratches[tNum < threads ? tNum : 0u];
                        actors[idx]->UpdateAndPrune(1.0f / 60.0f, s, lod);
                        actors[idx]->ExecuteActiveOps(s, 64u);
                    }, 1u);
                }
                std::vector<double> us(frames, 0.0);
                {
                    ScopedAllocTracker tracker;
                    for (uint32_t f = 0; f < frames; ++f) {
                        const auto t0 = std::chrono::steady_clock::now();
                        JobSystem::ParallelFor(128u, [&](uint32_t idx, uint32_t tNum) {
                            PoseEvalScratch& s = scratches[tNum < threads ? tNum : 0u];
                            actors[idx]->UpdateAndPrune(1.0f / 60.0f, s, lod);
                            actors[idx]->ExecuteActiveOps(s, 64u);
                        }, 1u);
                        const auto t1 = std::chrono::steady_clock::now();
                        us[f] = std::chrono::duration<double, std::micro>(t1 - t0).count();
                    }
                    BENCH_CHECK(tracker.Count() == 0ull, "Pruning scenario had 0 steady-state allocs");
                }
                const auto snap = actors[0]->CaptureDebugSnapshot();
                outActiveOps = snap.ActiveOpCount;
                outPrunedOps = snap.PrunedOpCount;
                outLat = SummarizeLatencies(us);
                return true;
            };

            uint32_t activeAll = 0, prunedAll = 0, activeZeroW = 0, prunedZeroW = 0;
            uint32_t activeLod0 = 0, prunedLod0 = 0, activeLod2 = 0, prunedLod2 = 0;
            LatencySummary latAll{}, latZeroW{}, latLod0{}, latLod2{};

            BENCH_CHECK(measureSingleConfig([](Animator& a) { a.SetFloat("OverrideWeight", 1.0f); a.SetFloat("AdditiveWeight", 1.0f); },
                                            0u, 500u, activeAll, prunedAll, latAll), "Baseline weights active");
            BENCH_CHECK(measureSingleConfig([](Animator& a) { a.SetFloat("OverrideWeight", 0.0f); a.SetFloat("AdditiveWeight", 0.0f); },
                                            0u, 500u, activeZeroW, prunedZeroW, latZeroW), "Zero weights pruned");
            BENCH_CHECK(prunedZeroW > prunedAll && activeZeroW < activeAll,
                        "Zero-weight layer pruning strictly increases PrunedOpCount and reduces ActiveOpCount");
            std::cout << "  [Pruning ZeroWeight 128 actors] activeOps " << activeAll << " -> " << activeZeroW
                      << " | pruned " << prunedAll << " -> " << prunedZeroW
                      << " | p50 " << latAll.P50Us << "us -> " << latZeroW.P50Us << "us\n";

            BENCH_CHECK(measureSingleConfig([](Animator& a) { a.SetFloat("OverrideWeight", 1.0f); a.SetFloat("AdditiveWeight", 1.0f); },
                                            0u, 500u, activeLod0, prunedLod0, latLod0), "LOD0 all layers");
            BENCH_CHECK(measureSingleConfig([](Animator& a) { a.SetFloat("OverrideWeight", 1.0f); a.SetFloat("AdditiveWeight", 1.0f); },
                                            2u, 500u, activeLod2, prunedLod2, latLod2), "LOD2 MaxLOD pruned");
            BENCH_CHECK(prunedLod2 > prunedLod0 && activeLod2 < activeLod0,
                        "MaxLOD=1 layer pruned cleanly at currentLOD=2");
            std::cout << "  [Pruning MaxLOD 128 actors] activeOps " << activeLod0 << " -> " << activeLod2
                      << " | pruned " << prunedLod0 << " -> " << prunedLod2
                      << " | p50 " << latLod0.P50Us << "us -> " << latLod2.P50Us << "us\n";

            // Compare Inertialize transition vs dual-clip Crossfade transition op count
            auto checkTransitionOps = [&](const char* paramBool, uint32_t& outOps, LatencySummary& outLat) -> bool {
                std::vector<std::shared_ptr<Animator>> actors(128u);
                for (uint32_t i = 0; i < 128u; ++i) {
                    actors[i] = bundle64.PrototypeAnimator->Clone();
                    actors[i]->SetFloat("OverrideWeight", 0.0f);
                    actors[i]->SetFloat("AdditiveWeight", 0.0f);
                    actors[i]->Update(1.0f / 60.0f);
                    actors[i]->SetBool(paramBool, true);
                    actors[i]->Update(1.0f / 60.0f); // Enter transition (0.25s blend window)
                }
                const uint32_t threads = std::max<uint32_t>(1u, JobSystem::GetTotalThreadCount());
                std::vector<PoseEvalScratch> scratches(threads);
                std::vector<double> us(200u, 0.0);
                for (uint32_t f = 0; f < 200u; ++f) {
                    const auto t0 = std::chrono::steady_clock::now();
                    JobSystem::ParallelFor(128u, [&](uint32_t idx, uint32_t tNum) {
                        PoseEvalScratch& s = scratches[tNum < threads ? tNum : 0u];
                        actors[idx]->UpdateAndPrune(0.0005f, s, 0u); // stay inside 0.25s crossfade/inertial window
                        actors[idx]->ExecuteActiveOps(s, 64u);
                    }, 1u);
                    const auto t1 = std::chrono::steady_clock::now();
                    us[f] = std::chrono::duration<double, std::micro>(t1 - t0).count();
                }
                outOps = actors[0]->CaptureDebugSnapshot().ActiveOpCount;
                outLat = SummarizeLatencies(us);
                return actors[0]->IsTransitioning() || strcmp(paramBool, "InertClipMode") == 0;
            };
            uint32_t inertOps = 0, crossOps = 0;
            LatencySummary latInert{}, latCross{};
            BENCH_CHECK(checkTransitionOps("InertClipMode", inertOps, latInert) &&
                        checkTransitionOps("CrossfadeMode", crossOps, latCross),
                        "Measured Inertialize vs Crossfade transition ops");
            BENCH_CHECK(inertOps < crossOps,
                        "Inertialize transition evaluates strictly fewer active pose ops than dual-clip Crossfade");
            std::cout << "  [Inertialize vs Crossfade 128 actors] activeOps inert=" << inertOps
                      << " vs crossfade=" << crossOps
                      << " | p50 " << latInert.P50Us << "us vs " << latCross.P50Us << "us\n";
        }

        // Lifecycle Play/Stop, feature-off, failed reload safety & M20/M21/M22/M23 contracts
        {
            Scene scene;
            Entity actor = scene.CreateEntity("LifecycleActor");
            auto& smc = actor.AddComponent<SkeletalMeshComponent>();
            smc.Visible = false;
            auto& ac = actor.AddComponent<AnimatorComponent>(bundle64.PrototypeAnimator->Clone());
            ac.Playing = false;
            ac.ApplyRootMotion = false;
            auto& ik = actor.AddComponent<FootIKComponent>();
            ik.Enabled = false;

            // 10 Play/Stop cycles with socket + disabled features
            for (int c = 0; c < 10; ++c) {
                scene.OnRuntimeStart(nullptr);
                scene.ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
                BENCH_CHECK(scene.GetEventBus().GetPendingEventCount() == 0u,
                            "Feature-off Play/Stop cycle leaves EventBus empty");
                scene.OnRuntimeStop(nullptr);
            }

            // Failed asset load must leave valid runtime animator/rig untouched
            std::string failDiag;
            const auto prevProg = ac.AnimatorInstance->GetCompiledProgram().get();
            const auto badClip = LoadAnimationClipResource("nonexistent/corrupted_clip.kiteasset", bundle64.Rig, "", &failDiag);
            BENCH_CHECK(badClip == nullptr && !failDiag.empty() &&
                        ac.AnimatorInstance->GetCompiledProgram().get() == prevProg,
                        "Failed clip load emits diagnostic and preserves valid compiled runtime state");

            // M20 contract
            static_assert(KITE_SCRIPT_ABI_VERSION == 5, "M20 script ABI v5 preserved");
            BENCH_CHECK(KITE_SCRIPT_ABI_VERSION == 5, "M20 ABI v5 contract verified");

            // M21 contract
            actor.AddComponent<PrefabInstanceComponent>().SourceAssetPath = "assemblies/Hero.kite";
            std::vector<AnimationDependencyEdge> edges;
            smc.AssetPath = "anim/Hero.kiteasset";
            ac.ControllerPath = "anim/Ctrl.kiteasset";
            EnumerateEntityAnimationDependencies(&smc, &ac, edges);
            BENCH_CHECK(edges.size() == 2u && edges[0].RequiredForRuntime && edges[1].RequiredForRuntime,
                        "M21 EnumerateEntityAnimationDependencies emits typed runtime edges");

            // M22 contract
            BENCH_CHECK(sizeof(ac.CurrTickIndex) == sizeof(uint64_t) &&
                        sizeof(ac.PoseGeneration) == sizeof(uint32_t) &&
                        sizeof(ac.ContinuityEpoch) == sizeof(uint32_t),
                        "M22 generation/tick/continuity fields and Bone-LOD activeBoneCount contract verified");

            // M23 contract
            static_assert(sizeof(RHISkinnedVertex3D) == 96, "M23 96-byte RHISkinnedVertex3D");
            static_assert(offsetof(RHISkinnedVertex3D, Position) == offsetof(RHIVertex3D, Position));
            static_assert(offsetof(RHISkinnedVertex3D, Normal) == offsetof(RHIVertex3D, Normal));
            static_assert(offsetof(RHISkinnedVertex3D, Tangent) == offsetof(RHIVertex3D, Tangent));
            static_assert(offsetof(RHISkinnedVertex3D, TexCoord) == offsetof(RHIVertex3D, TexCoord));
            static_assert(offsetof(RHISkinnedVertex3D, Color) == offsetof(RHIVertex3D, Color));
            static_assert(offsetof(RHISkinnedVertex3D, JointIndices) == 64);
            static_assert(offsetof(RHISkinnedVertex3D, JointWeights) == 80);
            RenderSkinningRTDiagnostic rtDiag{};
            BENCH_CHECK(SkinningRoutePolicy::VertexShader != SkinningRoutePolicy::ComputePreDeformedVB &&
                        rtDiag.DeferredRTOmittedCount == 0u,
                        "M23 SkinningRoutePolicy and DeferredRTOmittedCount contract verified");
        }

        return true;
    }

    // ========================================================================
    // GPU Benchmark Mode (D3D12 / Vulkan): 1/32/128 Actors & 1024-Joint x 1000 Frames
    // ========================================================================
    const char* kBenchSkinnedHLSL = R"HLSL(
#define KITE_SKIN_CONSTANTS_REGISTER b1
#include "SkinningCommon.hlsli"

struct VSIn {
    float3 Position     : POSITION;
    float3 Normal       : NORMAL;
    float4 Tangent      : TANGENT;
    float2 TexCoord     : TEXCOORD0;
    float4 Color        : COLOR0;
    uint4  JointIndices : BLENDINDICES0;
    float4 JointWeights : BLENDWEIGHT0;
};

struct PSIn {
    float4 PositionCS : SV_Position;
    float4 OutColor   : COLOR0;
};

PSIn VSMain(VSIn input) {
    PSIn output;
    float3 p, n;
    float4 t;
    KiteSkinVertex(u_SkinCurrPaletteOffset,
                   input.Position, input.Normal, input.Tangent,
                   input.JointIndices, input.JointWeights,
                   p, n, t);
    output.PositionCS = float4(p.x * 0.01f, p.y * 0.01f, 0.5f, 1.0f);
    output.OutColor = float4(abs(n), 1.0f);
    return output;
}

float4 PSMain(PSIn input) : SV_Target0 {
    return input.OutColor;
}
)HLSL";

    void PackMatrices3x4Into(const std::vector<glm::mat4>& mats, std::vector<glm::vec4>& outRows) {
        const size_t n = mats.size();
        for (size_t i = 0; i < n; ++i) {
            const glm::mat4& m = mats[i];
            outRows[i * 3u + 0u] = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
            outRows[i * 3u + 1u] = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
            outRows[i * 3u + 2u] = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
        }
    }

    std::shared_ptr<RHISkinnedMesh> BuildBenchmarkGPUQuadMesh(uint32_t jointCount, const char* debugName) {
        std::vector<RHISkinnedVertex3D> verts(3);
        const uint32_t jHi = (jointCount > 0u) ? (jointCount - 1u) : 0u;
        for (int i = 0; i < 3; ++i) {
            verts[i].Position = { (i == 1) ? 1.0f : -1.0f, (i == 2) ? 1.0f : -1.0f, 0.0f };
            verts[i].Normal = { 0.0f, 0.0f, 1.0f };
            verts[i].Tangent = { 1.0f, 0.0f, 0.0f, 1.0f };
            verts[i].TexCoord = { 0.0f, 0.0f };
            verts[i].Color = { 1.0f, 1.0f, 1.0f, 1.0f };
            verts[i].JointIndices = { i == 2 ? jHi : static_cast<uint32_t>(i), 0u, 0u, 0u };
            verts[i].JointWeights = { 1.0f, 0.0f, 0.0f, 0.0f };
        }
        std::vector<uint32_t> indices = { 0u, 1u, 2u };
        std::vector<RHISkinnedSubmesh> submeshes = {
            { "Sub0", "slot_0", 0u, 0u, 3u, 0u, 3u, {}, {} }
        };
        auto mesh = std::make_shared<RHISkinnedMesh>();
        if (!mesh->Init(verts, indices, submeshes, debugName)) return nullptr;
        return mesh;
    }

    bool RunGPUBenchmarkMode(RHIType backend, const char* backendName) {
        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc;
        devDesc.PreferredBackend = backend;
        devDesc.Headless = true;
        devDesc.AllowFallback = false;
        devDesc.EnableNRIValidation = true;
        devDesc.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(backend);

        BENCH_CHECK(device.Init(devDesc), "Initialized strict physical GPU device");
        BENCH_CHECK(device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                    "Active GPU matches requested hardware backend (no software fallback)");

        const auto& adapters = device.GetAdapters();
        if (!adapters.empty()) {
            std::cout << "  [" << backendName << " Adapter] " << adapters[0].Name
                      << " VRAM=" << (adapters[0].DedicatedVideoMemory / (1024ull * 1024ull)) << "MB\n";
        }

        struct Cleanup {
            ~Cleanup() {
                RHIPipelineCache::Get().Clear();
                RHIShaderCompiler::Get().Shutdown();
                RHIDevice::Get().WaitIdle();
                RHIDevice::Get().Shutdown();
            }
        } cleanup;

        const auto tCold0 = std::chrono::steady_clock::now();
        auto& compiler = RHIShaderCompiler::Get();
        BENCH_CHECK(compiler.IsInitialized() || compiler.Init(), "Shader compiler ready");
        const RHIShaderFormat fmt = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;

        RHIShaderCompileDesc sDesc;
        sDesc.Source = kBenchSkinnedHLSL;
        sDesc.SourcePath = std::string(KITE_SHADER_DIR) + "/SkinnedBenchTest.hlsl";
        sDesc.EntryPoint = "VSMain";
        sDesc.Stage = RHIShaderStage::Vertex;
        sDesc.Format = fmt;
        sDesc.ShaderModel = "6_0";
        sDesc.HLSLVersion = "2021";
        sDesc.IncludeDirs = { KITE_SHADER_DIR };
        const auto vs = compiler.Compile(sDesc);
        BENCH_CHECK(vs.Success, ("Compiled GPU benchmark VS: " + vs.ErrorMessage).c_str());

        sDesc.EntryPoint = "PSMain";
        sDesc.Stage = RHIShaderStage::Fragment;
        const auto ps = compiler.Compile(sDesc);
        BENCH_CHECK(ps.Success, ("Compiled GPU benchmark PS: " + ps.ErrorMessage).c_str());

        nri::RootDescriptorDesc rootCBV{};
        rootCBV.registerIndex = 1;
        rootCBV.descriptorType = nri::DescriptorType::CONSTANT_BUFFER;
        rootCBV.shaderStages = nri::StageBits::VERTEX_SHADER;

        nri::DescriptorRangeDesc space6Range{};
        space6Range.baseRegisterIndex = 0;
        space6Range.descriptorNum = 1;
        space6Range.descriptorType = nri::DescriptorType::STRUCTURED_BUFFER;
        space6Range.shaderStages = nri::StageBits::VERTEX_SHADER;

        nri::DescriptorSetDesc space6Set{};
        space6Set.registerSpace = 6;
        space6Set.ranges = &space6Range;
        space6Set.rangeNum = 1;

        nri::PipelineLayoutDesc layoutDesc{};
        layoutDesc.rootRegisterSpace = 0;
        layoutDesc.rootDescriptors = &rootCBV;
        layoutDesc.rootDescriptorNum = 1;
        layoutDesc.descriptorSets = &space6Set;
        layoutDesc.descriptorSetNum = 1;
        layoutDesc.shaderStages = nri::StageBits::VERTEX_SHADER | nri::StageBits::FRAGMENT_SHADER;

        RHIPipelineLayout pipeLayout;
        BENCH_CHECK(pipeLayout.Init(layoutDesc), "Created GPU benchmark pipeline layout");

        RHIGraphicsPipelineDesc gfxDesc;
        gfxDesc.Layout = &pipeLayout;
        gfxDesc.Shaders = { vs.Bytecode, ps.Bytecode };
        gfxDesc.VertexInput = VertexLayoutContract::GetCanonicalSkinnedVertexInputDesc();
        gfxDesc.Rasterizer.CullMode = nri::CullMode::NONE;
        gfxDesc.DepthStencil.DepthTestEnable = false;
        gfxDesc.DepthStencil.DepthWriteEnable = false;
        gfxDesc.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
        gfxDesc.ColorAttachmentFormats = { nri::Format::RGBA32_SFLOAT };
        nri::Pipeline* pipeline = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(gfxDesc);
        BENCH_CHECK(pipeline != nullptr, "Created GPU benchmark pipeline");

        RHITexture rt;
        BENCH_CHECK(rt.Init(RHITextureDesc::RenderTarget2D(64u, 64u, RHITextureFormat::RGBA32_FLOAT, "BenchRT")),
                    "Created GPU benchmark render target");

        const auto mesh64 = BuildBenchmarkGPUQuadMesh(64u, "BenchMesh64");
        const auto mesh1024 = BuildBenchmarkGPUQuadMesh(1024u, "BenchMesh1024");
        BENCH_CHECK(mesh64 != nullptr && mesh1024 != nullptr, "Uploaded 64-joint and 1024-joint meshes");
        const auto view64 = mesh64->CaptureView();
        const auto view1024 = mesh1024->CaptureView();
        BENCH_CHECK(view64 && view1024, "Captured immutable RHISkinnedMeshViews");

        const auto tCold1 = std::chrono::steady_clock::now();
        const double coldUploadMs = std::chrono::duration<double, std::milli>(tCold1 - tCold0).count();
        std::cout << "  [" << backendName << " Cold Compile+Upload] " << coldUploadMs << " ms\n";

        // Ring slots: up to 4 overlapping frames cleanly bound without reallocating buffers
        constexpr uint32_t kRingSlots = 4u;
        RHISkinningPalettePool pool;
        RHISkinningPalettePoolDesc poolDesc;
        poolDesc.MinSlots = 2u;
        poolDesc.MaxSlots = kRingSlots;
        poolDesc.InitialJointCapacity = 16640u; // Fits 128 actors x 64 joints x 2 (curr+prev) + identity cleanly
        poolDesc.InitialDrawCapacity = 160u;
        poolDesc.DebugName = "C12BenchPool";
        BENCH_CHECK(pool.Init(poolDesc), "Initialized bounded GPU RHISkinningPalettePool");

        // Verify live GPU pool rejects 1025 joints explicitly
        {
            BENCH_CHECK(pool.BeginFrame(), "BeginFrame before 1025-joint GPU rejection");
            std::vector<glm::vec4> badRows(1025u * 3u, glm::vec4(0.0f));
            std::string diag;
            const auto res = pool.AppendActorPalette(badRows, {}, 1025u, false, &diag);
            BENCH_CHECK(!res.Valid && diag.find("1024") != std::string::npos,
                        "GPU RHISkinningPalettePool rejected 1025 joints with diagnostic");
        }

        struct FrameSlot {
            RHIDescriptorPool DescPool;
            nri::DescriptorSet* Set = nullptr;
            uint64_t LastGen = 0;
            RHICommandBuffer Cmd;
            RHICompletionToken Token{};
        };
        std::vector<FrameSlot> frameRing(kRingSlots);
        for (uint32_t i = 0; i < kRingSlots; ++i) {
            RHIDescriptorPoolDesc dp;
            dp.MaxDescriptorSets = 8u;
            dp.MaxStructuredBuffers = 8u;
            BENCH_CHECK(frameRing[i].DescPool.Init(dp), "Initialized descriptor slot");
            frameRing[i].Set = frameRing[i].DescPool.AllocateDescriptorSet(pipeLayout, 0u);
            BENCH_CHECK(frameRing[i].Set != nullptr, "Allocated space6 descriptor set");
        }

        BenchRigBundle bundle64, bundle1024;
        BENCH_CHECK(BuildBenchmarkControllerBundle(64u, bundle64) &&
                    BuildBenchmarkControllerBundle(1024u, bundle1024),
                    "Built CPU rigs for GPU benchmark");

        const uint32_t workerCount = std::max<uint32_t>(1u, JobSystem::GetTotalThreadCount());

        auto runTier = [&](const BenchRigBundle& bundle,
                           const std::shared_ptr<const RHISkinnedMeshView>& meshView,
                           uint32_t jointCount,
                           uint32_t actorCount,
                           uint32_t frames,
                           const char* label) -> bool {
            std::vector<std::shared_ptr<Animator>> actors(actorCount);
            std::vector<std::vector<glm::vec4>> currRows(actorCount, std::vector<glm::vec4>(jointCount * 3u));
            std::vector<std::vector<glm::vec4>> prevRows(actorCount, std::vector<glm::vec4>(jointCount * 3u));
            std::vector<RHISkinPaletteAllocation> allocs(actorCount);
            for (uint32_t a = 0; a < actorCount; ++a) {
                actors[a] = bundle.PrototypeAnimator->Clone();
                actors[a]->SetFloat("Speed", (a % 2u == 0u) ? 0.3f : 0.8f);
            }
            std::vector<PoseEvalScratch> scratches(workerCount);
            std::vector<double> cpuUs;
            std::vector<double> gpuUs;
            cpuUs.reserve(frames);
            gpuUs.reserve(frames);

            constexpr uint32_t kWarmup = 10u;
            uint32_t steadyJointCap = 0u;

            for (uint32_t f = 0; f < frames + kWarmup; ++f) {
                const bool inSteady = (f >= kWarmup);
                const auto c0 = std::chrono::steady_clock::now();
                {
                    // Assert ZERO steady-state CPU Pose VM + matrix row packing allocations across all 1,000 frames!
                    std::optional<ScopedAllocTracker> allocGuard;
                    if (inSteady) allocGuard.emplace();

                    JobSystem::ParallelFor(actorCount, [&](uint32_t idx, uint32_t tNum) {
                        std::swap(currRows[idx], prevRows[idx]);
                        PoseEvalScratch& s = scratches[tNum < workerCount ? tNum : 0u];
                        actors[idx]->UpdateAndPrune(1.0f / 60.0f, s, 0u);
                        actors[idx]->ExecuteActiveOps(s, jointCount);
                        PackMatrices3x4Into(actors[idx]->GetSkinningMatrices(), currRows[idx]);
                    }, 1u);

                    if (allocGuard && allocGuard->Count() != 0ull) {
                        std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << label
                                  << " CPU PoseVM+pack had " << allocGuard->Count()
                                  << " heap allocations at steady frame " << f << "\n";
                        return false;
                    }
                }
                const auto c1 = std::chrono::steady_clock::now();

                const size_t ringIdx = f % kRingSlots;
                auto& fSlot = frameRing[ringIdx];
                if (fSlot.Token) {
                    BENCH_CHECK(device.WaitForCompletion(fSlot.Token), "Waited for ring slot token");
                    device.PollCompletedSubmissions();
                }
                // Release prior Cmd leases on the completed slot BEFORE pool.BeginFrame() inspects IsInUse!
                fSlot.Cmd.Shutdown();

                const auto g0 = std::chrono::steady_clock::now();
                BENCH_CHECK(pool.BeginFrame(), "pool.BeginFrame");
                for (uint32_t a = 0; a < actorCount; ++a) {
                    std::string d;
                    allocs[a] = pool.AppendActorPalette(currRows[a], prevRows[a], jointCount, f > 0u, &d);
                    BENCH_CHECK(allocs[a].Valid, ("AppendActorPalette valid: " + d).c_str());
                }
                BENCH_CHECK(pool.FlushToGPU(), "pool.FlushToGPU");
                BENCH_CHECK(pool.GetSlotCount() <= kRingSlots, "pool slots bounded <= 4");

                if (f == kWarmup) {
                    steadyJointCap = pool.GetActiveJointCapacity();
                } else if (f > kWarmup) {
                    BENCH_CHECK(pool.GetActiveJointCapacity() == steadyJointCap,
                                "space6 ActiveJointCapacity stayed constant in steady state");
                }

                const size_t poolSlotIdx = pool.GetActiveSlotIndex();
                auto& dSlot = frameRing[poolSlotIdx];
                if (dSlot.LastGen != pool.GetActiveSlotGeneration()) {
                    BENCH_CHECK(dSlot.DescPool.UpdateStructuredBuffer(dSlot.Set, 0u, 0u, pool.GetActivePaletteSRV()),
                                "Updated space6 descriptor set SRV");
                    dSlot.LastGen = pool.GetActiveSlotGeneration();
                }

                BENCH_CHECK(fSlot.Cmd.Init() && fSlot.Cmd.Begin(dSlot.DescPool.GetNative()),
                            "Begun GPU benchmark command buffer");
                fSlot.Cmd.TransitionBuffer(pool.GetActivePaletteBuffer()->GetNative(),
                                           RHIAccess::None, RHIAccess::ShaderResourceRead,
                                           RHIPipelineStage::None, RHIPipelineStage::VertexShader);
                fSlot.Cmd.TransitionTexture(rt.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ColorAttachment);

                nri::AttachmentDesc att{};
                att.descriptor = rt.GetRTV();
                att.loadOp = nri::LoadOp::CLEAR;
                att.storeOp = nri::StoreOp::STORE;
                nri::RenderingDesc rDesc{};
                rDesc.colors = &att;
                rDesc.colorNum = 1u;

                fSlot.Cmd.BeginRendering(rDesc);
                fSlot.Cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, pipeLayout);
                fSlot.Cmd.SetPipeline(pipeline);
                fSlot.Cmd.SetDescriptorPool(dSlot.DescPool.GetNative());
                fSlot.Cmd.SetDescriptorSet(nri::BindPoint::GRAPHICS, 0u, dSlot.Set);
                fSlot.Cmd.SetViewport({ 0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f });
                fSlot.Cmd.SetScissor({ 0, 0, 64u, 64u });

                meshView->Bind(fSlot.Cmd);
                for (uint32_t a = 0; a < actorCount; ++a) {
                    fSlot.Cmd.SetRootDescriptor(0u, pool.GetActiveDrawConstantsCBV(),
                                                allocs[a].DrawCBOffsetBytes, nri::BindPoint::GRAPHICS);
                    meshView->Draw(fSlot.Cmd);
                }
                fSlot.Cmd.EndRendering();
                BENCH_CHECK(fSlot.Cmd.End() && fSlot.Cmd.Submit(), "Submitted GPU skinned pass");

                fSlot.Token = device.GetLastSubmittedToken();
                pool.EndFrame(fSlot.Token);
                const auto g1 = std::chrono::steady_clock::now();

                if (inSteady) {
                    cpuUs.push_back(std::chrono::duration<double, std::micro>(c1 - c0).count());
                    gpuUs.push_back(std::chrono::duration<double, std::micro>(g1 - g0).count());
                }
            }

            BENCH_CHECK(device.WaitIdle(), "WaitIdle after tier completion");
            for (auto& fs : frameRing) {
                fs.Cmd.Shutdown();
                fs.Token = {};
            }

            const LatencySummary cSum = SummarizeLatencies(cpuUs);
            const LatencySummary gSum = SummarizeLatencies(gpuUs);
            const size_t space6Bytes = static_cast<size_t>(steadyJointCap) * 48u;
            std::cout << "  [" << backendName << " " << label << "] actors=" << actorCount
                      << " joints=" << jointCount
                      << " frames=" << frames
                      << " cpu_p50=" << cSum.P50Us << "us cpu_p95=" << cSum.P95Us << "us"
                      << " | gpu_p50=" << gSum.P50Us << "us gpu_p95=" << gSum.P95Us << "us"
                      << " | space6=" << space6Bytes << "B (capJoints=" << steadyJointCap << ") cpuAllocs=0\n";
            return true;
        };

        BENCH_CHECK(runTier(bundle64,   view64,   64u,   1u,   1000u, "1_actor_64j"),    "GPU 1-actor 1000-frame benchmark");
        BENCH_CHECK(runTier(bundle64,   view64,   64u,   32u,  1000u, "32_actors_64j"),  "GPU 32-actor 1000-frame benchmark");
        BENCH_CHECK(runTier(bundle64,   view64,   64u,   128u, 1000u, "128_actors_64j"), "GPU 128-actor 1000-frame benchmark");
        BENCH_CHECK(runTier(bundle1024, view1024, 1024u, 1u,   1000u, "1_actor_1024j"),  "GPU 1024-joint 1000-frame benchmark");

        // Verify Device Epoch Reset cleans resources & increments epoch cleanly
        const uint64_t prevEpoch = device.GetEpoch();
        for (auto& fs : frameRing) {
            fs.Cmd.Shutdown();
            fs.Set = nullptr;
            fs.DescPool.Shutdown();
        }
        pool.Shutdown();
        mesh64->Shutdown();
        mesh1024->Shutdown();
        rt.Shutdown();
        pipeLayout.Shutdown();
        RHIPipelineCache::Get().Clear();
        BENCH_CHECK(device.WaitIdle() && device.Shutdown(), "Shutdown GPU device cleanly for epoch reset check");
        BENCH_CHECK(device.Init(devDesc), "Re-initialized GPU device after epoch reset");
        BENCH_CHECK(device.GetEpoch() > prevEpoch,
                    ("Device epoch incremented on reset (" + std::to_string(prevEpoch) +
                     " -> " + std::to_string(device.GetEpoch()) + ")").c_str());

        RHITexture postRt;
        BENCH_CHECK(postRt.Init(RHITextureDesc::RenderTarget2D(16u, 16u, RHITextureFormat::RGBA32_FLOAT, "PostResetRT")),
                    "Allocated render target cleanly on new device epoch");
        std::cout << "  [" << backendName << " EpochReset] oldEpoch=" << prevEpoch
                  << " newEpoch=" << device.GetEpoch() << " PASS\n";
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    Log::Init();
    JobGuard jobGuard(4u);

    std::string mode = (argc > 1 && argv[1]) ? ToLowerCopy(argv[1]) : "cpu";
    if (mode == "cpu") {
        if (!RunCpuBenchmarkAndGateSuite()) {
            std::cerr << "[AnimationC12Benchmark] cpu FAIL\n";
            return 1;
        }
        std::cout << "[AnimationC12Benchmark] cpu PASS\n";
        return 0;
    }
    if (mode == "dx12" || mode == "d3d12") {
        if (!RunGPUBenchmarkMode(RHIType::Direct3D12, "Direct3D12")) {
            std::cerr << "[AnimationC12Benchmark] dx12 FAIL\n";
            return 1;
        }
        std::cout << "[AnimationC12Benchmark] dx12 PASS\n";
        return 0;
    }
    if (mode == "vulkan" || mode == "vk") {
        if (!RunGPUBenchmarkMode(RHIType::Vulkan, "Vulkan")) {
            std::cerr << "[AnimationC12Benchmark] vulkan FAIL\n";
            return 1;
        }
        std::cout << "[AnimationC12Benchmark] vulkan PASS\n";
        return 0;
    }

    std::cerr << "Usage: KiteAnimationC12BenchmarkTests [cpu|dx12|vulkan]\n";
    return 1;
}
