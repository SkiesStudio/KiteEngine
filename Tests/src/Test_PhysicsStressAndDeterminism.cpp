#include <Kite/PhysicsHandles.hpp>
#if defined(JPH_NAMESPACE_BEGIN)
#error "PhysicsHandles.hpp must not transitively include Jolt headers"
#endif

#include <Kite/PhysicsScene.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsShapeCache.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Timestep.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <vector>

namespace {

    int g_Failures = 0;

#define STRESS_CHECK(cond, msg)                                                                                        \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::cerr << "[FAIL] Line " << __LINE__ << ": " << (msg) << " (" << #cond << ")" << std::endl;             \
            ++g_Failures;                                                                                              \
        }                                                                                                              \
    } while (false)

    template <typename T>
    bool BitEqual(const T& a, const T& b) {
        return std::memcmp(&a, &b, sizeof(T)) == 0;
    }

    struct BodySnapshot {
        glm::vec3 Pos{ 0.0f };
        glm::quat Rot{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec3 Vel{ 0.0f };
        glm::vec3 AngVel{ 0.0f };
    };

    std::vector<Kite::PhysicsBodyHandle> BuildDeterministicScene(Kite::PhysicsScene& physics) {
        using namespace Kite;
        BodyDesc floor{};
        floor.IsDynamic = false;
        floor.Position = glm::vec3(0.0f, -0.5f, 0.0f);
        floor.Shape.Kind = PhysicsShapeKind::Box;
        floor.Shape.HalfExtent = glm::vec3(25.0f, 0.5f, 25.0f);
        floor.Friction = 0.6f;
        floor.Restitution = 0.15f;
        physics.CreateBody(floor);

        std::vector<PhysicsBodyHandle> handles;
        handles.reserve(30);
        for (int i = 0; i < 30; ++i) {
            BodyDesc bd{};
            bd.IsDynamic = true;
            bd.Mass = 1.0f + 0.15f * static_cast<f32>(i % 5);
            const f32 x = -3.0f + 1.2f * static_cast<f32>(i % 6);
            const f32 y = 1.2f + 1.15f * static_cast<f32>(i / 6);
            const f32 z = -1.5f + 0.7f * static_cast<f32>((i * 3) % 5);
            bd.Position = glm::vec3(x, y, z);
            bd.Rotation = glm::normalize(glm::angleAxis(0.18f * static_cast<f32>(i), glm::normalize(glm::vec3(1.0f, 2.0f, 0.5f))));
            bd.Friction = 0.55f;
            bd.Restitution = 0.25f;
            bd.Shape.Kind = (i % 2 == 0) ? PhysicsShapeKind::Box : PhysicsShapeKind::Sphere;
            bd.Shape.HalfExtent = glm::vec3(0.45f);
            bd.Shape.Radius = 0.45f;
            PhysicsBodyHandle h = physics.CreateBody(bd);
            handles.push_back(h);
            physics.SetLinearVelocity(h, glm::vec3(0.25f * static_cast<f32>((i % 3) - 1), -0.5f, 0.15f));
            physics.SetAngularVelocity(h, glm::vec3(0.1f * static_cast<f32>(i % 4), 0.2f, -0.1f));
        }
        return handles;
    }

    std::vector<BodySnapshot> CaptureSnapshots(Kite::PhysicsScene& physics,
                                               const std::vector<Kite::PhysicsBodyHandle>& handles) {
        std::vector<BodySnapshot> out;
        out.reserve(handles.size());
        for (const auto& h : handles) {
            out.push_back(BodySnapshot{
                physics.GetBodyPosition(h),
                physics.GetBodyRotation(h),
                physics.GetLinearVelocity(h),
                physics.GetAngularVelocity(h)
            });
        }
        return out;
    }

    void TestDeterministic240TicksAndStateReplay() {
        using namespace Kite;
        std::cout << "[RUN] TestDeterministic240TicksAndStateReplay..." << std::endl;

        PhysicsSettings settings{};
        settings.Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
        settings.DeterministicSimulation = true;
        STRESS_CHECK(PhysicsScene::IsDeterministicBuildEnabled(), "JPH_CROSS_PLATFORM_DETERMINISTIC build must be enabled");

        std::vector<BodySnapshot> runATick240;
        std::vector<BodySnapshot> runBTick240;
        std::vector<BodySnapshot> restoredTick240;
        std::vector<u8> savedMidState;

        // Run A + SaveState at t=120 -> continue to t=240
        {
            PhysicsScene physA(settings);
            const auto handlesA = BuildDeterministicScene(physA);
            for (int tick = 0; tick < 240; ++tick) {
                if (tick == 120) {
                    STRESS_CHECK(physA.SaveState(savedMidState) && !savedMidState.empty(),
                                 "SaveState at tick 120 must produce non-empty snapshot");
                }
                physA.Step(Timestep(1.0f / 60.0f), 1);
            }
            runATick240 = CaptureSnapshots(physA, handlesA);

            // Rewind to t=120 on Run A and replay 120 ticks -> must match uninterrupted t=240 bit-for-bit
            STRESS_CHECK(physA.RestoreState(savedMidState), "RestoreState at tick 120 must succeed");
            for (int tick = 120; tick < 240; ++tick) {
                physA.Step(Timestep(1.0f / 60.0f), 1);
            }
            restoredTick240 = CaptureSnapshots(physA, handlesA);
        }

        // Fresh Run B for full 240 ticks -> must match Run A bit-for-bit
        {
            PhysicsScene physB(settings);
            const auto handlesB = BuildDeterministicScene(physB);
            for (int tick = 0; tick < 240; ++tick) {
                physB.Step(Timestep(1.0f / 60.0f), 1);
            }
            runBTick240 = CaptureSnapshots(physB, handlesB);
        }

        STRESS_CHECK(runATick240.size() == 30u && runBTick240.size() == 30u && restoredTick240.size() == 30u,
                     "Snapshot vector sizes must equal 30");
        for (size_t i = 0; i < runATick240.size(); ++i) {
            STRESS_CHECK(BitEqual(runATick240[i].Pos, runBTick240[i].Pos), "Run A vs Run B Pos must be bit-identical at t=240");
            STRESS_CHECK(BitEqual(runATick240[i].Rot, runBTick240[i].Rot), "Run A vs Run B Rot must be bit-identical at t=240");
            STRESS_CHECK(BitEqual(runATick240[i].Vel, runBTick240[i].Vel), "Run A vs Run B Vel must be bit-identical at t=240");
            STRESS_CHECK(BitEqual(runATick240[i].AngVel, runBTick240[i].AngVel), "Run A vs Run B AngVel must be bit-identical at t=240");
            STRESS_CHECK(BitEqual(runATick240[i].Pos, restoredTick240[i].Pos), "Restored Pos must be bit-identical at t=240");
            STRESS_CHECK(BitEqual(runATick240[i].Rot, restoredTick240[i].Rot), "Restored Rot must be bit-identical at t=240");
        }

        std::cout << "[PASS] TestDeterministic240TicksAndStateReplay" << std::endl;
    }

    void TestFuzzInputsAndUpdateErrorTelemetry() {
        using namespace Kite;
        std::cout << "[RUN] TestFuzzInputsAndUpdateErrorTelemetry..." << std::endl;

        const f32 kNaN = std::numeric_limits<f32>::quiet_NaN();
        const f32 kInf = std::numeric_limits<f32>::infinity();

        // 1. Hostile NaN/Inf/Negative inputs must never crash or corrupt physics state
        {
            PhysicsScene physics;

            BodyDesc validFloor{};
            validFloor.IsDynamic = false;
            validFloor.Position = glm::vec3(0.0f, -1.0f, 0.0f);
            validFloor.Shape.Kind = PhysicsShapeKind::Box;
            validFloor.Shape.HalfExtent = glm::vec3(10.0f, 1.0f, 10.0f);
            physics.CreateBody(validFloor);

            BodyDesc nanPos{};
            nanPos.Position = glm::vec3(kNaN, 1.0f, 0.0f);
            STRESS_CHECK(physics.CreateBody(nanPos).IsInvalid(), "CreateBody with NaN position must reject cleanly");

            BodyDesc infRot{};
            infRot.Rotation = glm::quat(kInf, 0.0f, 0.0f, 0.0f);
            STRESS_CHECK(physics.CreateBody(infRot).IsInvalid(), "CreateBody with Inf quaternion must reject cleanly");

            BodyDesc negBody{};
            negBody.Mass = -50.0f;
            negBody.Shape.HalfExtent = glm::vec3(-2.0f, 0.0f, -1.0f);
            negBody.Shape.Radius = -3.0f;
            PhysicsBodyHandle clampedH = physics.CreateBody(negBody);
            if (!clampedH.IsInvalid()) {
                const glm::vec3 pos = physics.GetBodyPosition(clampedH);
                STRESS_CHECK(std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z),
                             "Clamped negative-dimension body must stay finite");
            }

            // Degenerate zero-area triangle mesh & empty convex hull
            BodyDesc degenMesh{};
            degenMesh.IsDynamic = false;
            degenMesh.Shape.Kind = PhysicsShapeKind::Mesh;
            std::vector<glm::vec3> colVerts = { {0,0,0}, {1,0,0}, {2,0,0} };
            std::vector<u32> colIdx = { 0, 1, 2 };
            degenMesh.MeshVertices = colVerts;
            degenMesh.MeshIndices = colIdx;
            STRESS_CHECK(physics.CreateBody(degenMesh).IsInvalid(), "Degenerate collinear Mesh body must fail safely");

            BodyDesc emptyHull{};
            emptyHull.Shape.Kind = PhysicsShapeKind::ConvexHull;
            STRESS_CHECK(physics.CreateBody(emptyHull).IsInvalid(), "Empty ConvexHull body must fail safely");

            // Hostile dynamic body forces, velocities, invalid steps, and malformed queries
            BodyDesc probe{};
            probe.IsDynamic = true;
            probe.Mass = 2.0f;
            probe.Position = glm::vec3(0.0f, 2.0f, 0.0f);
            probe.Shape.Kind = PhysicsShapeKind::Sphere;
            probe.Shape.Radius = 0.5f;
            PhysicsBodyHandle probeH = physics.CreateBody(probe);
            STRESS_CHECK(!probeH.IsInvalid(), "Valid probe body creation must succeed");

            physics.SetLinearVelocity(probeH, glm::vec3(kNaN, kInf, 0.0f));
            physics.SetAngularVelocity(probeH, glm::vec3(0.0f, -kInf, kNaN));
            physics.AddForce(probeH, glm::vec3(kNaN, 0.0f, 0.0f));
            physics.AddTorque(probeH, glm::vec3(0.0f, kInf, 0.0f));
            physics.AddLinearImpulse(probeH, glm::vec3(kNaN, kNaN, kNaN));
            physics.AddImpulseAtPosition(probeH, glm::vec3(1.0f), glm::vec3(kInf, 0.0f, 0.0f));
            physics.AddAngularImpulse(probeH, glm::vec3(kNaN));
            physics.SetBodyGravityFactor(probeH, kNaN);

            physics.Step(Timestep(0.0f), 1);
            physics.Step(Timestep(-0.05f), 1);
            physics.Step(Timestep(kNaN), 1);
            physics.Step(Timestep(1.0f / 60.0f), 1);

            RayCastHit hit{};
            STRESS_CHECK(!physics.CastRay(glm::vec3(kNaN, 0.0f, 0.0f), glm::vec3(0, -1, 0), 10.0f, hit),
                         "NaN origin raycast must safely return false");
            STRESS_CHECK(!physics.CastRay(glm::vec3(0, 5, 0), glm::vec3(0.0f), 10.0f, hit),
                         "Zero-length ray direction must safely return false");
            STRESS_CHECK(!physics.CastRay(glm::vec3(0, 5, 0), glm::vec3(0, -1, 0), -5.0f, hit),
                         "Negative ray length must safely return false");

            const glm::vec3 p = physics.GetBodyPosition(probeH);
            const glm::quat r = physics.GetBodyRotation(probeH);
            STRESS_CHECK(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z),
                         "Probe position must remain finite after NaN fuzzing");
            STRESS_CHECK(std::isfinite(r.w) && std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.z),
                         "Probe rotation must remain finite after NaN fuzzing");
        }

        // 2. Undersized pools trigger JPH::EPhysicsUpdateError captured cleanly in PhysicsStepTelemetry
        {
            PhysicsSettings tiny{};
            tiny.MaxBodies = 256;
            tiny.MaxBodyPairs = 32;
            tiny.MaxContactConstraints = 32;
            tiny.TempAllocatorSizeMB = 4;

            PhysicsScene overloaded(tiny);
            for (int i = 0; i < 96; ++i) {
                BodyDesc s{};
                s.IsDynamic = true;
                s.Mass = 1.0f;
                s.Position = glm::vec3(0.01f * static_cast<f32>(i % 5), 0.5f + 0.01f * static_cast<f32>(i / 5), 0.0f);
                s.Shape.Kind = PhysicsShapeKind::Sphere;
                s.Shape.Radius = 1.0f;
                overloaded.CreateBody(s);
            }

            overloaded.Step(Timestep(1.0f / 60.0f), 1);
            const PhysicsStepTelemetry tel = overloaded.GetLastStepTelemetry();
            STRESS_CHECK(tel.TotalSteps == 1u, "Undersized pool step must increment TotalSteps");
            STRESS_CHECK(tel.LastUpdateErrorFlags != PhysicsStepTelemetry::ErrorNone,
                         "Overloaded 96 overlapping spheres in 32-pair pool must flag EPhysicsUpdateError");
            STRESS_CHECK(tel.BodyPairCacheFullCount > 0u || tel.ContactConstraintsFullCount > 0u,
                         "Pool exhaustion counter must record BodyPairCacheFull or ContactConstraintsFull");
        }

        std::cout << "[PASS] TestFuzzInputsAndUpdateErrorTelemetry" << std::endl;
    }

    void TestFiveThousandBodyStressSoakEnkiTS() {
        using namespace Kite;
        std::cout << "[RUN] TestFiveThousandBodyStressSoakEnkiTS..." << std::endl;

        PhysicsSettings settings{};
        settings.MaxBodies = 10240;
        settings.MaxBodyPairs = 65536;
        settings.MaxContactConstraints = 32768;
        settings.TempAllocatorSizeMB = 4; // Small pool to exercise TempAllocatorImplWithMallocFallback safely under load
        settings.AllowSleepingByDefault = true;
        settings.DeterministicSimulation = true;

        PhysicsScene physics(settings);

        BodyDesc floor{};
        floor.IsDynamic = false;
        floor.Position = glm::vec3(0.0f, -0.5f, 0.0f);
        floor.Shape.Kind = PhysicsShapeKind::Box;
        floor.Shape.HalfExtent = glm::vec3(150.0f, 0.5f, 150.0f);
        physics.CreateBody(floor);

        constexpr u32 kBodyCount = 5000u;
        std::vector<PhysicsBodyHandle> bodies;
        bodies.reserve(kBodyCount);

        BodyDesc boxTemplate{};
        boxTemplate.IsDynamic = true;
        boxTemplate.Mass = 1.0f;
        boxTemplate.AllowSleeping = true;
        boxTemplate.Shape.Kind = PhysicsShapeKind::Box;
        boxTemplate.Shape.HalfExtent = glm::vec3(0.35f);

        BodyDesc sphereTemplate{};
        sphereTemplate.IsDynamic = true;
        sphereTemplate.Mass = 1.0f;
        sphereTemplate.AllowSleeping = true;
        sphereTemplate.Shape.Kind = PhysicsShapeKind::Sphere;
        sphereTemplate.Shape.Radius = 0.35f;

        // 25 x 20 grid x 10 vertical layers = 5,000 dynamic bodies sharing 2 cached shapes
        for (u32 idx = 0; idx < kBodyCount; ++idx) {
            const u32 layer = idx / 500u;
            const u32 rem = idx % 500u;
            const u32 gx = rem % 25u;
            const u32 gz = rem / 25u;

            BodyDesc bd = (idx % 2u == 0u) ? boxTemplate : sphereTemplate;
            bd.Position = glm::vec3(
                (static_cast<f32>(gx) - 12.0f) * 1.4f,
                0.5f + static_cast<f32>(layer) * 1.05f,
                (static_cast<f32>(gz) - 9.5f) * 1.4f);
            PhysicsBodyHandle h = physics.CreateBody(bd);
            if (!h.IsInvalid()) {
                bodies.push_back(h);
            }
        }

        STRESS_CHECK(bodies.size() == kBodyCount, "All 5,000 dynamic bodies must be created");
        STRESS_CHECK(physics.GetNumBodies() == kBodyCount + 1u, "Total bodies must equal 5,001");

        const PhysicsShapeCacheStats cacheStats = physics.GetShapeCacheStats();
        STRESS_CHECK(cacheStats.EntryCount <= 4u, "Shared shapes across 5,000 bodies must deduplicate in PhysicsShapeCache");
        STRESS_CHECK(cacheStats.CacheHits >= kBodyCount - 4u, "ShapeCache hit count must exceed 4,995 across 5,000 shared shapes");

        // Settle & sleep soak
        for (int step = 0; step < 90; ++step) {
            physics.Step(Timestep(1.0f / 60.0f), 1);
        }
        const u32 settledActive = physics.GetNumActiveBodies();
        STRESS_CHECK(physics.GetLastStepTelemetry().TotalSteps == 90u, "Soak step counter must reach 90");

        // Wake wave via impulses & simulate another 30 steps
        for (size_t i = 0; i < 200 && i < bodies.size(); ++i) {
            physics.AddLinearImpulse(bodies[i], glm::vec3(0.0f, 6.5f, 0.0f));
        }
        for (int step = 0; step < 30; ++step) {
            physics.Step(Timestep(1.0f / 60.0f), 1);
        }
        STRESS_CHECK(physics.GetNumActiveBodies() > 0u, "Impulse wave must keep bodies active");
        STRESS_CHECK(settledActive <= kBodyCount, "Settled active count must stay bounded");

        // Spot check finite positions across all 5,000 bodies
        bool allFinite = true;
        for (const auto& h : bodies) {
            const glm::vec3 pos = physics.GetBodyPosition(h);
            if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) {
                allFinite = false;
                break;
            }
        }
        STRESS_CHECK(allFinite, "All 5,000 body positions must remain finite after stress soak");
        STRESS_CHECK(physics.GetJobHighWaterMark() > 0u, "JobSystemEnkiTS must record non-zero high-water mark");
        STRESS_CHECK(physics.GetJobSystem() && physics.GetJobSystem()->WaitForLiveTasks(),
                     "JobSystemEnkiTS must drain cleanly with zero live task leaks");

        std::cout << "[PASS] TestFiveThousandBodyStressSoakEnkiTS (CacheHits=" << cacheStats.CacheHits
                  << ", JobHWM=" << physics.GetJobHighWaterMark()
                  << ", LastStepMs=" << physics.GetLastStepTelemetry().LastStepTimeMs << ")" << std::endl;
    }

} // namespace

int main() {
    Kite::JobSystem::Init(4);
    Kite::PhysicsEngine::Init();

    TestDeterministic240TicksAndStateReplay();
    TestFuzzInputsAndUpdateErrorTelemetry();
    TestFiveThousandBodyStressSoakEnkiTS();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();

    if (g_Failures != 0) {
        std::cerr << "Test_PhysicsStressAndDeterminism FAILED with " << g_Failures << " error(s)." << std::endl;
        return 1;
    }
    std::cout << "ALL PhysicsStressAndDeterminismTests PASSED." << std::endl;
    return 0;
}
