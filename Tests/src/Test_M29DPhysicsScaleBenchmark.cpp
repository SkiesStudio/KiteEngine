#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PhysicsComponents.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScalePreset.hpp>
#include <Kite/PhysicsScene.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/Scene.hpp>

#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string_view>
#include <vector>

namespace {

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    bool TestFourLayerBroadPhaseFilteringAndQueries() {
        std::cout << "[Test] FourLayerBroadPhaseFilteringAndQueries...\n";
        bool ok = true;

        Kite::PhysicsSettings settings;
        settings.Gravity = glm::vec3(0.0f);
        Kite::PhysicsScene physicsScene(settings);

        // 1. Two overlapping DEBRIS bodies must NOT collide with each other.
        Kite::BoxBodyProps d1;
        d1.Position = glm::vec3(0.0f, 5.0f, 0.0f);
        d1.HalfExtent = glm::vec3(1.0f);
        d1.IsDynamic = true;
        d1.IsDebris = true;
        d1.UserData = 101u;
        const Kite::BodyID debris1 = physicsScene.CreateBox(d1);

        Kite::BoxBodyProps d2;
        d2.Position = glm::vec3(0.2f, 5.0f, 0.0f);
        d2.HalfExtent = glm::vec3(1.0f);
        d2.IsDynamic = true;
        d2.IsDebris = true;
        d2.UserData = 102u;
        const Kite::BodyID debris2 = physicsScene.CreateBox(d2);

        // 2. STATIC_SENSOR overlapping static and debris bodies must NOT fire; only MOVING triggers it.
        Kite::BoxBodyProps staticBox;
        staticBox.Position = glm::vec3(20.0f, 0.0f, 0.0f);
        staticBox.HalfExtent = glm::vec3(1.0f);
        staticBox.IsDynamic = false;
        staticBox.UserData = 201u;
        const Kite::BodyID nonMoving = physicsScene.CreateBox(staticBox);

        Kite::BoxBodyProps staticSensor;
        staticSensor.Position = glm::vec3(20.0f, 0.0f, 0.0f);
        staticSensor.HalfExtent = glm::vec3(2.0f);
        staticSensor.IsDynamic = false;
        staticSensor.IsSensor = true;
        staticSensor.UserData = 202u;
        const Kite::BodyID sensor = physicsScene.CreateBox(staticSensor);

        Kite::BoxBodyProps movingBox;
        movingBox.Position = glm::vec3(20.5f, 0.0f, 0.0f);
        movingBox.HalfExtent = glm::vec3(0.5f);
        movingBox.IsDynamic = true;
        movingBox.UserData = 203u;
        const Kite::BodyID moving = physicsScene.CreateBox(movingBox);

        Kite::BoxBodyProps debrisInSensor;
        debrisInSensor.Position = glm::vec3(20.0f, 0.0f, 0.0f);
        debrisInSensor.HalfExtent = glm::vec3(0.5f);
        debrisInSensor.IsDynamic = true;
        debrisInSensor.IsDebris = true;
        debrisInSensor.UserData = 204u;
        const Kite::BodyID debrisSens = physicsScene.CreateBox(debrisInSensor);

        ok &= Check(Kite::Layers::IsDebris(physicsScene.GetContactCollector().ValidateContact(Kite::PhysicsContactValidateQuery{}) == JPH::ValidateResult::AcceptAllContactsForThisBodyPair
                                              ? Kite::Layers::Make(true, false, true, 0) : 0),
                    "Layers::Make encodes DEBRIS broadphase category");
        ok &= Check(!debris1.IsInvalid() && !debris2.IsInvalid() && !nonMoving.IsInvalid() &&
                    !sensor.IsInvalid() && !moving.IsInvalid() && !debrisSens.IsInvalid(),
                    "All test bodies created");

        physicsScene.Step(Kite::Timestep(1.0f / 60.0f));
        std::vector<Kite::PhysicsContactEvent> events;
        physicsScene.DrainContactEvents(events);

        bool sawDebrisVsDebris = false;
        bool sawSensorVsNonMoving = false;
        bool sawSensorVsDebris = false;
        bool sawSensorVsMoving = false;
        for (const auto& ev : events) {
            const Kite::u64 a = ev.UserDataA;
            const Kite::u64 b = ev.UserDataB;
            auto hasPair = [&](Kite::u64 x, Kite::u64 y) {
                return (a == x && b == y) || (a == y && b == x);
            };
            if (hasPair(101u, 102u)) sawDebrisVsDebris = true;
            if (hasPair(202u, 201u)) sawSensorVsNonMoving = true;
            if (hasPair(202u, 204u)) sawSensorVsDebris = true;
            if (hasPair(202u, 203u)) sawSensorVsMoving = true;
        }

        ok &= Check(!sawDebrisVsDebris, "DEBRIS vs DEBRIS skipped in 4-layer BroadPhase");
        ok &= Check(!sawSensorVsNonMoving, "STATIC_SENSOR vs NON_MOVING skipped");
        ok &= Check(!sawSensorVsDebris, "STATIC_SENSOR vs DEBRIS skipped");
        ok &= Check(sawSensorVsMoving, "STATIC_SENSOR still detects MOVING dynamic body");

        // 3. QueryBroadPhaseLayerFilter skips STATIC_SENSOR when TriggerMode == Ignore.
        Kite::BoxBodyProps isolatedSensor;
        isolatedSensor.Position = glm::vec3(50.0f, 0.0f, 0.0f);
        isolatedSensor.HalfExtent = glm::vec3(1.0f);
        isolatedSensor.IsDynamic = false;
        isolatedSensor.IsSensor = true;
        isolatedSensor.UserData = 301u;
        const Kite::BodyID isolatedSensorID = physicsScene.CreateBox(isolatedSensor);
        physicsScene.OptimizeBroadPhase();

        Kite::PhysicsQueryFilter ignoreFilter;
        ignoreFilter.TriggerMode = Kite::QueryTriggerMode::Ignore;
        Kite::RayCastHit hitIgnore;
        const bool hitWithIgnore = physicsScene.CastRay(
            glm::vec3(50.0f, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 20.0f, hitIgnore, ignoreFilter);
        ok &= Check(!hitWithIgnore, "CastRay with QueryTriggerMode::Ignore skips STATIC_SENSOR");

        Kite::PhysicsQueryFilter includeFilter;
        includeFilter.TriggerMode = Kite::QueryTriggerMode::Include;
        Kite::RayCastHit hitInclude;
        const bool hitWithInclude = physicsScene.CastRay(
            glm::vec3(50.0f, 5.0f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 20.0f, hitInclude, includeFilter);
        ok &= Check(hitWithInclude && hitInclude.IsTrigger && hitInclude.HitBodyID == isolatedSensorID,
                    "CastRay with QueryTriggerMode::Include hits STATIC_SENSOR");

        return ok;
    }

    bool TestScalePresetsAndProjectSerialization() {
        std::cout << "[Test] ScalePresetsAndProjectSerialization...\n";
        bool ok = true;

        const auto stdBudget = Kite::GetPhysicsScaleBudget(Kite::PhysicsWorldScalePreset::Standard);
        const auto largeBudget = Kite::GetPhysicsScaleBudget(Kite::PhysicsWorldScalePreset::Large);
        const auto openBudget = Kite::GetPhysicsScaleBudget(Kite::PhysicsWorldScalePreset::OpenWorld);
        ok &= Check(stdBudget.MaxBodies == 10240u && stdBudget.TempAllocatorSizeMB == 32u, "Standard preset matches legacy defaults");
        ok &= Check(largeBudget.MaxBodies == 32768u && largeBudget.MaxBodyPairs == 131072u && largeBudget.TempAllocatorSizeMB == 64u, "Large preset budget matches spec");
        ok &= Check(openBudget.MaxBodies == 65536u && openBudget.MaxBodyPairs == 262144u && openBudget.TempAllocatorSizeMB == 96u, "OpenWorld preset budget matches spec");

        Kite::ProjectConfig cfg;
        cfg.Name = "M29DPresetTest";
        cfg.HasAuthoredPhysicsSettings = true;
        cfg.PhysicsSettings.ApplyScalePreset(Kite::PhysicsWorldScalePreset::OpenWorld);
        auto project = std::make_shared<Kite::Project>();
        project->GetConfig() = cfg;
        const std::filesystem::path tmpFile = std::filesystem::temp_directory_path() / "kite_m29d_preset_test.kiteproj";
        Kite::ProjectSerializer serializer(project);
        ok &= Check(serializer.Serialize(tmpFile), "ProjectSerializer writes OpenWorld preset");

        auto loaded = std::make_shared<Kite::Project>();
        Kite::ProjectSerializer deserializer(loaded);
        ok &= Check(deserializer.Deserialize(tmpFile), "ProjectSerializer reads OpenWorld preset");
        const auto& lps = loaded->GetConfig().PhysicsSettings;
        ok &= Check(lps.ScalePreset == Kite::PhysicsWorldScalePreset::OpenWorld &&
                    lps.MaxBodies == 65536u &&
                    lps.MaxBodyPairs == 262144u &&
                    lps.MaxContactConstraints == 65536u &&
                    lps.TempAllocatorSizeMB == 96u,
                    "Deserialized ProjectPhysicsSettings preserves OpenWorld ScalePreset and budgets");
        std::error_code ec;
        std::filesystem::remove(tmpFile, ec);
        return ok;
    }

    bool RunScaleWorkload(Kite::u32 activeCount,
                          Kite::u32 staticChunkCount,
                          Kite::u32 staticSensorCount,
                          Kite::u32 debrisCount,
                          Kite::u32 stepCount,
                          Kite::PhysicsWorldScalePreset preset,
                          bool enforceStressBudget) {
        Kite::PhysicsSettings settings;
        settings.ApplyScalePreset(preset);
        settings.Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
        Kite::PhysicsScene physicsScene(settings);

        Kite::BoxBodyProps floorProps;
        floorProps.Position = glm::vec3(0.0f, -2.0f, 0.0f);
        floorProps.HalfExtent = glm::vec3(1000.0f, 1.0f, 1000.0f);
        floorProps.IsDynamic = false;
        physicsScene.CreateBox(floorProps);

        for (Kite::u32 i = 0; i < staticChunkCount; ++i) {
            Kite::BoxBodyProps sp;
            const float gx = static_cast<float>(i % 100) * 12.0f - 600.0f;
            const float gz = static_cast<float>(i / 100) * 12.0f - 600.0f;
            sp.Position = glm::vec3(gx, 0.0f, gz);
            sp.HalfExtent = glm::vec3(5.0f, 0.5f, 5.0f);
            sp.IsDynamic = false;
            physicsScene.CreateBox(sp);
        }

        for (Kite::u32 i = 0; i < staticSensorCount; ++i) {
            Kite::BoxBodyProps sp;
            sp.Position = glm::vec3(static_cast<float>(i % 50) * 8.0f - 200.0f, 1.0f, static_cast<float>(i / 50) * 8.0f);
            sp.HalfExtent = glm::vec3(2.0f);
            sp.IsDynamic = false;
            sp.IsSensor = true;
            physicsScene.CreateBox(sp);
        }

        for (Kite::u32 i = 0; i < activeCount; ++i) {
            Kite::SphereBodyProps sp;
            sp.Position = glm::vec3(
                static_cast<float>(i % 50) * 3.0f - 75.0f,
                2.5f + static_cast<float>(i / 500) * 2.0f,
                static_cast<float>((i / 50) % 10) * 3.0f - 15.0f);
            sp.Radius = 0.4f;
            sp.IsDynamic = true;
            sp.Mass = 1.0f;
            physicsScene.CreateSphere(sp);
        }

        for (Kite::u32 i = 0; i < debrisCount; ++i) {
            Kite::BoxBodyProps sp;
            sp.Position = glm::vec3(static_cast<float>(i % 25) * 2.5f - 30.0f, 3.0f, 40.0f + static_cast<float>(i / 25) * 2.5f);
            sp.HalfExtent = glm::vec3(0.25f);
            sp.IsDynamic = true;
            sp.IsDebris = true;
            sp.Mass = 0.25f;
            physicsScene.CreateBox(sp);
        }

        physicsScene.OptimizeBroadPhase();

        std::vector<double> stepTimesMs;
        stepTimesMs.reserve(stepCount);
        std::vector<Kite::PhysicsContactEvent> events;
        for (Kite::u32 s = 0; s < stepCount; ++s) {
            const auto t0 = std::chrono::steady_clock::now();
            physicsScene.Step(Kite::Timestep(1.0f / 60.0f));
            const auto t1 = std::chrono::steady_clock::now();
            physicsScene.DrainContactEvents(events);
            stepTimesMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        }

        std::sort(stepTimesMs.begin(), stepTimesMs.end());
        double sumMs = 0.0;
        for (double v : stepTimesMs) sumMs += v;
        const double avgMs = stepTimesMs.empty() ? 0.0 : (sumMs / static_cast<double>(stepTimesMs.size()));
        const size_t p95Idx = stepTimesMs.empty() ? 0u : std::min(stepTimesMs.size() - 1u, (stepTimesMs.size() * 95u) / 100u);
        const double p95Ms = stepTimesMs.empty() ? 0.0 : stepTimesMs[p95Idx];
        const auto tel = physicsScene.GetLastStepTelemetry();
        const auto tempStats = physicsScene.GetTempAllocatorStats();

        std::cout << "  ScaleWorkload(active=" << activeCount
                  << ", static=" << staticChunkCount
                  << ", sensors=" << staticSensorCount
                  << ", debris=" << debrisCount
                  << ", steps=" << stepCount << ")"
                  << " -> avgMs=" << avgMs
                  << ", p95Ms=" << p95Ms
                  << ", totalBodies=" << tel.LastTotalBodies
                  << ", tempPeakMB=" << (static_cast<double>(tempStats.PeakBytes) / (1024.0 * 1024.0))
                  << ", errFlags=" << tel.LastUpdateErrorFlags << "\n";

        bool ok = true;
        ok &= Check(tel.ManifoldCacheFullCount == 0u &&
                    tel.BodyPairCacheFullCount == 0u &&
                    tel.ContactConstraintsFullCount == 0u &&
                    tel.LastUpdateErrorFlags == 0u,
                    "Zero Jolt update buffer overflow errors");
#ifndef _DEBUG
        if (enforceStressBudget) {
            ok &= Check(p95Ms <= 8.0, "Release OpenWorld stress p95 physics step <= 8.0 ms");
        }
#else
        (void)enforceStressBudget;
#endif
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    Kite::JobSystem::Init(0);
    bool stressMode = false;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--stress") {
            stressMode = true;
        }
    }

    bool ok = true;
    ok &= TestFourLayerBroadPhaseFilteringAndQueries();
    ok &= TestScalePresetsAndProjectSerialization();
    if (stressMode) {
        std::cout << "[Benchmark] OpenWorld --stress (2,000 active + 10,000 static chunks, 120 steps)...\n";
        ok &= RunScaleWorkload(2000u, 10000u, 200u, 200u, 120u, Kite::PhysicsWorldScalePreset::OpenWorld, true);
    } else {
        std::cout << "[Benchmark] Lean CTest sanity (200 active + 500 static + 100 sensors + 100 debris, 30 steps)...\n";
        ok &= RunScaleWorkload(200u, 500u, 100u, 100u, 30u, Kite::PhysicsWorldScalePreset::Standard, false);
    }

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();
    Kite::MemoryTelemetryRegistry::Get().Shutdown();
    Kite::Log::Shutdown();

    if (!ok) {
        std::cerr << "KiteM29DPhysicsScaleBenchmarkTests: FAIL\n";
        return 1;
    }
    std::cout << "KiteM29DPhysicsScaleBenchmarkTests: PASS\n";
    return 0;
}
