#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Scene.hpp>
#include <Kite/ScenePhysicsBridge.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/ScriptableEntity.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

namespace {

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f) {
        return std::abs(a.x - b.x) <= eps &&
               std::abs(a.y - b.y) <= eps &&
               std::abs(a.z - b.z) <= eps;
    }

    struct ContactSnapshot {
        Kite::u64 UserDataA = 0;
        Kite::u64 UserDataB = 0;
        Kite::u8 Type = 0;
        bool IsTrigger = false;
        glm::vec3 Point{ 0.0f };
        glm::vec3 Normal{ 0.0f };
        float NormalImpulse = 0.0f;
    };

    std::vector<std::vector<ContactSnapshot>> RunContactDeterminismSimulation(Kite::u32 workerThreads) {
        Kite::JobSystem::Shutdown();
        Kite::JobSystem::Init(workerThreads);

        Kite::PhysicsSettings settings;
        settings.DeterministicSimulation = true;
        settings.Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
        Kite::PhysicsScene physicsScene(settings);

        Kite::BoxBodyProps floorProps;
        floorProps.Position = glm::vec3(0.0f, -1.0f, 0.0f);
        floorProps.HalfExtent = glm::vec3(30.0f, 1.0f, 30.0f);
        floorProps.IsDynamic = false;
        floorProps.UserData = 1000u;
        physicsScene.CreateBox(floorProps);

        Kite::BoxBodyProps sensorProps;
        sensorProps.Position = glm::vec3(0.0f, 1.5f, 0.0f);
        sensorProps.HalfExtent = glm::vec3(20.0f, 0.5f, 20.0f);
        sensorProps.IsDynamic = false;
        sensorProps.IsSensor = true;
        sensorProps.UserData = 2000u;
        physicsScene.CreateBox(sensorProps);

        std::vector<Kite::BodyID> dynamicBodies;
        dynamicBodies.reserve(24);
        for (int i = 0; i < 24; ++i) {
            Kite::SphereBodyProps sp;
            sp.Position = glm::vec3(static_cast<float>((i % 6) - 3) * 1.1f, 3.0f + static_cast<float>(i / 6) * 0.9f, 0.0f);
            sp.Radius = 0.45f;
            sp.IsDynamic = true;
            sp.Mass = 1.0f;
            sp.Restitution = 0.2f;
            sp.UserData = static_cast<Kite::u64>(100 + i);
            dynamicBodies.push_back(physicsScene.CreateSphere(sp));
        }

        std::vector<std::vector<ContactSnapshot>> frames;
        frames.reserve(60);
        std::vector<Kite::PhysicsContactEvent> events;
        for (int step = 0; step < 60; ++step) {
            physicsScene.Step(Kite::Timestep(1.0f / 60.0f));
            physicsScene.DrainContactEvents(events);
            std::vector<ContactSnapshot> snap;
            snap.reserve(events.size());
            for (const auto& ev : events) {
                snap.push_back(ContactSnapshot{
                    ev.UserDataA,
                    ev.UserDataB,
                    static_cast<Kite::u8>(ev.Type),
                    ev.IsTrigger,
                    ev.ContactPoint,
                    ev.ContactNormal,
                    ev.NormalImpulse
                });
            }
            frames.push_back(std::move(snap));
        }
        return frames;
    }

    bool TestSingleVsMultiWorkerContactDeterminism() {
        std::cout << "[Test] SingleVsMultiWorkerContactDeterminism...\n";
        bool ok = true;
        const Kite::u32 hw = std::max<Kite::u32>(2u, std::min<Kite::u32>(8u, std::thread::hardware_concurrency()));
        const auto single = RunContactDeterminismSimulation(1u);
        const auto multi = RunContactDeterminismSimulation(hw);

        ok &= Check(single.size() == 60u && multi.size() == 60u, "60 simulation steps recorded");
        bool sawAnyContacts = false;
        bool exactMatch = true;
        for (size_t f = 0; f < single.size() && f < multi.size(); ++f) {
            if (!single[f].empty()) sawAnyContacts = true;
            if (single[f].size() != multi[f].size()) {
                exactMatch = false;
                break;
            }
            for (size_t i = 0; i < single[f].size(); ++i) {
                const auto& a = single[f][i];
                const auto& b = multi[f][i];
                if (a.UserDataA != b.UserDataA ||
                    a.UserDataB != b.UserDataB ||
                    a.Type != b.Type ||
                    a.IsTrigger != b.IsTrigger ||
                    !NearVec3(a.Point, b.Point, 1e-4f) ||
                    !NearVec3(a.Normal, b.Normal, 1e-4f) ||
                    std::abs(a.NormalImpulse - b.NormalImpulse) > 1e-2f) {
                    exactMatch = false;
                    break;
                }
            }
            if (!exactMatch) break;
        }
        ok &= Check(sawAnyContacts, "Simulation produced contact and trigger events");
        ok &= Check(exactMatch, "1-worker and N-worker runs produce identical sorted contact event stream");
        return ok;
    }

    bool TestMultiPhysicsSceneCollectorIsolation() {
        std::cout << "[Test] MultiPhysicsSceneCollectorIsolation...\n";
        bool ok = true;

        Kite::PhysicsSettings settings;
        settings.Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
        Kite::PhysicsScene sceneA(settings);
        Kite::PhysicsScene sceneB(settings);

        Kite::BoxBodyProps floorA;
        floorA.Position = glm::vec3(0.0f, 0.0f, 0.0f);
        floorA.HalfExtent = glm::vec3(10.0f, 1.0f, 10.0f);
        floorA.IsDynamic = false;
        floorA.UserData = 1111u;
        sceneA.CreateBox(floorA);

        Kite::BoxBodyProps boxA;
        boxA.Position = glm::vec3(0.0f, 1.4f, 0.0f);
        boxA.HalfExtent = glm::vec3(0.5f);
        boxA.IsDynamic = true;
        boxA.UserData = 1112u;
        sceneA.CreateBox(boxA);

        Kite::BoxBodyProps floorB;
        floorB.Position = glm::vec3(0.0f, 0.0f, 0.0f);
        floorB.HalfExtent = glm::vec3(10.0f, 1.0f, 10.0f);
        floorB.IsDynamic = false;
        floorB.UserData = 2221u;
        sceneB.CreateBox(floorB);

        Kite::BoxBodyProps boxB;
        boxB.Position = glm::vec3(0.0f, 1.4f, 0.0f);
        boxB.HalfExtent = glm::vec3(0.5f);
        boxB.IsDynamic = true;
        boxB.UserData = 2222u;
        sceneB.CreateBox(boxB);

        std::vector<Kite::PhysicsContactEvent> evA, evB;
        bool sawA = false;
        bool sawB = false;
        bool crossContaminated = false;
        for (int i = 0; i < 30; ++i) {
            sceneA.Step(Kite::Timestep(1.0f / 60.0f));
            sceneB.Step(Kite::Timestep(1.0f / 60.0f));
            sceneA.DrainContactEvents(evA);
            sceneB.DrainContactEvents(evB);
            for (const auto& ev : evA) {
                sawA = true;
                if (ev.UserDataA == 2221u || ev.UserDataA == 2222u ||
                    ev.UserDataB == 2221u || ev.UserDataB == 2222u) {
                    crossContaminated = true;
                }
            }
            for (const auto& ev : evB) {
                sawB = true;
                if (ev.UserDataA == 1111u || ev.UserDataA == 1112u ||
                    ev.UserDataB == 1111u || ev.UserDataB == 1112u) {
                    crossContaminated = true;
                }
            }
        }
        ok &= Check(sawA && sawB, "Both concurrent PhysicsScene instances produced contacts");
        ok &= Check(!crossContaminated, "Zero contact cross-contamination between separate PhysicsScene collectors");
        return ok;
    }

    bool TestDeferredBroadPhaseBatching() {
        std::cout << "[Test] DeferredBroadPhaseBatching...\n";
        bool ok = true;

        Kite::Scene scene;
        Kite::PhysicsScene physicsScene;

        for (int i = 0; i < 500; ++i) {
            auto e = scene.CreateEntity("BatchBody_" + std::to_string(i));
            e.AddComponent<Kite::TransformComponent>(
                glm::vec3(static_cast<float>(i % 25) * 2.5f, 1.0f, static_cast<float>(i / 25) * 2.5f));
            auto& rb = e.AddComponent<Kite::RigidBody3D>();
            rb.MotionType = (i % 4 == 0) ? Kite::BodyMotionType::Static : Kite::BodyMotionType::Dynamic;
            rb.AllowSleeping = true;
            auto& col = e.AddComponent<Kite::CollisionShape3D>();
            col.ShapeType = Kite::CollisionShapeType::Box;
            col.HalfExtent = glm::vec3(0.4f);
            Kite::ScenePhysicsBridge::CreateBodyForEntity(scene, static_cast<entt::entity>(e), &physicsScene);
        }

        const Kite::u64 optBeforeStep = physicsScene.GetBroadPhaseOptimizeCount();
        ok &= Check(optBeforeStep == 0u, "Creating 500 bodies via ScenePhysicsBridge performs 0 immediate OptimizeBroadPhase calls");

        physicsScene.Step(Kite::Timestep(1.0f / 60.0f));
        const Kite::u64 optAfterFirstStep = physicsScene.GetBroadPhaseOptimizeCount();
        ok &= Check(optAfterFirstStep == 1u, "First Step flushes broadphase optimization exactly once");

        physicsScene.Step(Kite::Timestep(1.0f / 60.0f));
        const Kite::u64 optAfterSecondStep = physicsScene.GetBroadPhaseOptimizeCount();
        ok &= Check(optAfterSecondStep == 1u, "Clean subsequent Step triggers 0 broadphase optimizations");

        return ok;
    }

    class StayCountingScript final : public Kite::ScriptableEntity {
    public:
        int CollisionStayCount = 0;
        void OnCollisionStay(const Kite::CollisionInfo&) override {
            ++CollisionStayCount;
        }
    };

#if defined(_MSC_VER) && defined(_DEBUG)
    std::atomic<uint64_t> g_CrtAllocCount{ 0 };
    std::atomic<bool> g_TrackCrtAllocs{ false };

    int __cdecl CountCrtAllocHook(int allocType, void*, size_t, int, long, const unsigned char*, int) {
        if (g_TrackCrtAllocs.load(std::memory_order_relaxed) &&
            (allocType == _HOOK_ALLOC || allocType == _HOOK_REALLOC)) {
            g_CrtAllocCount.fetch_add(1u, std::memory_order_relaxed);
        }
        return 1;
    }
#endif

    bool TestDispatchContactEventsZeroSteadyAlloc() {
        std::cout << "[Test] DispatchContactEventsZeroSteadyAlloc...\n";
        bool ok = true;

        Kite::Scene scene;
        Kite::PhysicsSettings settings;
        settings.Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
        Kite::PhysicsScene physicsScene(settings);

        auto floor = scene.CreateEntity("Floor");
        floor.AddComponent<Kite::TransformComponent>(glm::vec3(0.0f, -1.0f, 0.0f));
        floor.AddComponent<Kite::RigidBody3D>().MotionType = Kite::BodyMotionType::Static;
        {
            auto& col = floor.AddComponent<Kite::CollisionShape3D>();
            col.ShapeType = Kite::CollisionShapeType::Box;
            col.HalfExtent = glm::vec3(10.0f, 1.0f, 10.0f);
        }

        auto box = scene.CreateEntity("RestingBox");
        box.AddComponent<Kite::TransformComponent>(glm::vec3(0.0f, 0.48f, 0.0f));
        {
            auto& rb = box.AddComponent<Kite::RigidBody3D>();
            rb.MotionType = Kite::BodyMotionType::Dynamic;
            rb.AllowSleeping = false;
            auto& col = box.AddComponent<Kite::CollisionShape3D>();
            col.ShapeType = Kite::CollisionShapeType::Box;
            col.HalfExtent = glm::vec3(0.5f);
            auto& stack = box.AddComponent<Kite::ScriptStackComponent>();
            Kite::ScriptSlot slot;
            slot.SlotID = Kite::UUID(9001u);
            slot.Enabled = true;
            slot.Bind<StayCountingScript>("StayCountingScript");
            stack.Slots.push_back(std::move(slot));
        }

        scene.PropagateEntityState();
        scene.UpdateWorldTransforms();
        scene.OnRuntimeStart(&physicsScene);

        // Warmup until OnCollisionStay is firing steadily and scratch buffers have capacity
        for (int i = 0; i < 6; ++i) {
            physicsScene.Step(Kite::Timestep(1.0f / 60.0f));
            Kite::ScenePhysicsBridge::DispatchContactEvents(scene, &physicsScene);
        }

#if defined(_MSC_VER) && defined(_DEBUG)
        _CRT_ALLOC_HOOK prevHook = _CrtSetAllocHook(&CountCrtAllocHook);
        uint64_t steadyAllocs = 0;
        for (int i = 0; i < 10; ++i) {
            physicsScene.Step(Kite::Timestep(1.0f / 60.0f));
            g_CrtAllocCount.store(0u, std::memory_order_relaxed);
            g_TrackCrtAllocs.store(true, std::memory_order_release);
            Kite::ScenePhysicsBridge::DispatchContactEvents(scene, &physicsScene);
            g_TrackCrtAllocs.store(false, std::memory_order_release);
            steadyAllocs += g_CrtAllocCount.load(std::memory_order_relaxed);
        }
        _CrtSetAllocHook(prevHook);
        std::cout << "  DispatchContactEvents steady-state Debug CRT allocs over 10 steps: " << steadyAllocs << "\n";
        ok &= Check(steadyAllocs == 0u, "Zero steady-state heap allocations inside ScenePhysicsBridge::DispatchContactEvents");
#else
        for (int i = 0; i < 10; ++i) {
            physicsScene.Step(Kite::Timestep(1.0f / 60.0f));
            Kite::ScenePhysicsBridge::DispatchContactEvents(scene, &physicsScene);
        }
#endif

        const auto& stack = box.GetComponent<Kite::ScriptStackComponent>();
        const auto* script = dynamic_cast<const StayCountingScript*>(stack.Slots[0].GetInstance());
        ok &= Check(script != nullptr && script->CollisionStayCount >= 10,
                    "DispatchContactEvents delivered OnCollisionStay to ScriptStackComponent");

        scene.OnRuntimeStop(&physicsScene);
        return ok;
    }

    bool TestApplyWindForcesBatchWakeAndForce() {
        std::cout << "[Test] ApplyWindForcesBatchWakeAndForce...\n";
        bool ok = true;

        Kite::PhysicsSettings settings;
        settings.Gravity = glm::vec3(0.0f);
        Kite::PhysicsScene physicsScene(settings);

        Kite::BoxBodyProps pActive;
        pActive.Position = glm::vec3(0.0f, 0.0f, 0.0f);
        pActive.HalfExtent = glm::vec3(0.5f);
        pActive.IsDynamic = true;
        pActive.Mass = 1.0f;
        const Kite::BodyID activeBody = physicsScene.CreateBox(pActive);

        Kite::BoxBodyProps pSleepBelow;
        pSleepBelow.Position = glm::vec3(4.0f, 0.0f, 0.0f);
        pSleepBelow.HalfExtent = glm::vec3(0.5f);
        pSleepBelow.IsDynamic = true;
        pSleepBelow.Mass = 1.0f;
        const Kite::BodyID sleepBelowBody = physicsScene.CreateBox(pSleepBelow);

        Kite::BoxBodyProps pSleepWake;
        pSleepWake.Position = glm::vec3(8.0f, 0.0f, 0.0f);
        pSleepWake.HalfExtent = glm::vec3(0.5f);
        pSleepWake.IsDynamic = true;
        pSleepWake.Mass = 1.0f;
        const Kite::BodyID sleepWakeBody = physicsScene.CreateBox(pSleepWake);

        physicsScene.DeactivateBody(sleepBelowBody);
        physicsScene.DeactivateBody(sleepWakeBody);
        physicsScene.OptimizeBroadPhase();

        const std::vector<Kite::WindBodyForceEntry> entries{
            Kite::WindBodyForceEntry{ Kite::PhysicsBodyHandle{ activeBody.GetIndexAndSequenceNumber() }, 2.0f },
            Kite::WindBodyForceEntry{ Kite::PhysicsBodyHandle{ sleepBelowBody.GetIndexAndSequenceNumber() }, 0.02f },
            Kite::WindBodyForceEntry{ Kite::PhysicsBodyHandle{ sleepWakeBody.GetIndexAndSequenceNumber() }, 2.0f }
        };

        auto sampleWind = [](const glm::vec3&) {
            return glm::vec3(10.0f, 0.0f, 0.0f);
        };

        const Kite::u32 applied = physicsScene.ApplyWindForcesBatch(entries, sampleWind, 0.5f, 1.0e5f);
        ok &= Check(applied == 2u, "ApplyWindForcesBatch applied forces to active + waking bodies and skipped sub-threshold sleeper");
        ok &= Check(physicsScene.IsActive(sleepWakeBody), "Sleeping body exceeding wake threshold was woken by ActivateBodies");
        ok &= Check(!physicsScene.IsActive(sleepBelowBody), "Sleeping body below wake threshold remained asleep");

        physicsScene.Step(Kite::Timestep(1.0f / 60.0f));
        const glm::vec3 vActive = physicsScene.GetLinearVelocity(activeBody);
        const glm::vec3 vWake = physicsScene.GetLinearVelocity(sleepWakeBody);
        const glm::vec3 vBelow = physicsScene.GetLinearVelocity(sleepBelowBody);

        ok &= Check(vActive.x > 0.1f, "Active body accelerated along wind");
        ok &= Check(vWake.x > 0.1f && std::abs(vWake.x - vActive.x) < 1e-4f,
                    "Newly woken body accelerated identically to active body");
        ok &= Check(glm::length(vBelow) < 1e-6f, "Sub-threshold sleeping body stayed stationary");
        return ok;
    }

} // namespace

int main() {
    Kite::JobSystem::Init(0);
    bool ok = true;

    ok &= TestSingleVsMultiWorkerContactDeterminism();
    ok &= TestMultiPhysicsSceneCollectorIsolation();
    ok &= TestDeferredBroadPhaseBatching();
    ok &= TestDispatchContactEventsZeroSteadyAlloc();
    ok &= TestApplyWindForcesBatchWakeAndForce();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();
    Kite::MemoryTelemetryRegistry::Get().Shutdown();
    Kite::Log::Shutdown();

    if (!ok) {
        std::cerr << "KiteM29DPhysicsHotPathAndConcurrencyTests: FAIL\n";
        return 1;
    }
    std::cout << "KiteM29DPhysicsHotPathAndConcurrencyTests: PASS\n";
    return 0;
}
