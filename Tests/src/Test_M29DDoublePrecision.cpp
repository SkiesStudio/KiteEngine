#include <Kite/CharacterController.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/Log.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PhysicsEngine.hpp>
#include <Kite/PhysicsScene.hpp>

#include <glm/glm.hpp>

#include <cmath>
#include <iostream>

namespace {

    bool Check(bool cond, const char* msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    bool TestDoubleOverloadsNearOrigin() {
        std::cout << "[Test] DoubleOverloadsNearOrigin (JPH_DOUBLE_PRECISION="
                  << (Kite::PhysicsScene::IsDoublePrecisionEnabled() ? "ON" : "OFF") << ")...\n";
        bool ok = true;

        Kite::PhysicsScene physicsScene;
        Kite::BodyDesc desc;
        desc.Shape.Kind = Kite::PhysicsShapeKind::Box;
        desc.Shape.HalfExtent = glm::vec3(1.0f);
        desc.IsDynamic = false;
        desc.PositionD = glm::dvec3(12.25, -4.5, 8.75);
        desc.UseDoublePosition = true;
        const Kite::PhysicsBodyHandle body = physicsScene.CreateBody(desc);
        ok &= Check(!body.IsInvalid(), "BodyDesc::UseDoublePosition creates body");

        const glm::dvec3 posRead = physicsScene.GetBodyPositionD(body);
        ok &= Check(glm::length(posRead - desc.PositionD) < 1e-4, "GetBodyPositionD matches initial PositionD");

        const glm::dvec3 movedPos(30.125, 2.5, -18.375);
        physicsScene.SetBodyPositionAndRotationD(body, movedPos);
        physicsScene.OptimizeBroadPhase();
        ok &= Check(glm::length(physicsScene.GetBodyPositionD(body) - movedPos) < 1e-4,
                    "SetBodyPositionAndRotationD updates position");

        Kite::RayCastHitD hitD;
        const bool hitOk = physicsScene.CastRayD(movedPos + glm::dvec3(0.0, 5.0, 0.0), glm::vec3(0.0f, -1.0f, 0.0f), 10.0, hitD);
        ok &= Check(hitOk && glm::length(hitD.Position - (movedPos + glm::dvec3(0.0, 1.0, 0.0))) < 1e-3,
                    "CastRayD hits top face accurately");

        Kite::CharacterControllerSettings ccSettings;
        ccSettings.EnableInnerBody = false;
        const glm::dvec3 ccInit(movedPos.x, movedPos.y + 1.1, movedPos.z);
        Kite::CharacterController cc(physicsScene, ccInit, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), ccSettings);
        ok &= Check(glm::length(cc.GetPositionD() - ccInit) < 1e-4, "CharacterController::GetPositionD matches dvec3 init");
        const glm::dvec3 ccMoved(movedPos.x + 0.25, movedPos.y + 1.1, movedPos.z - 0.25);
        cc.SetPositionD(ccMoved);
        ok &= Check(glm::length(cc.GetPositionD() - ccMoved) < 1e-4, "CharacterController::SetPositionD updates dvec3 position");

        return ok;
    }

    bool TestFarOriginDoublePrecisionQualification() {
        if (!Kite::PhysicsScene::IsDoublePrecisionEnabled()) {
            std::cout << "[Skip] FarOriginDoublePrecisionQualification: compiled in single-precision mode (tested in build-dp)\n";
            return true;
        }
        std::cout << "[Test] FarOriginDoublePrecisionQualification at +/-12,000 m...\n";
        bool ok = true;

        Kite::PhysicsSettings settings;
        settings.Gravity = glm::vec3(0.0f, -9.81f, 0.0f);
        Kite::PhysicsScene physicsScene(settings);

        const glm::dvec3 floorPos(12000.00025, 500.0, -12000.00075);
        Kite::BodyDesc floorDesc;
        floorDesc.Shape.Kind = Kite::PhysicsShapeKind::Box;
        floorDesc.Shape.HalfExtent = glm::vec3(20.0f, 1.0f, 20.0f);
        floorDesc.IsDynamic = false;
        floorDesc.PositionD = floorPos;
        floorDesc.UseDoublePosition = true;
        const Kite::PhysicsBodyHandle floorHandle = physicsScene.CreateBody(floorDesc);
        ok &= Check(!floorHandle.IsInvalid(), "Created floor at +/-12,000 m");

        // Box placed cleanly at rest slightly above floor top (y = 501.0 + 0.5 = 501.5)
        const glm::dvec3 boxInitPos(12000.00025, 501.52, -12000.00075);
        Kite::BodyDesc boxDesc;
        boxDesc.Shape.Kind = Kite::PhysicsShapeKind::Box;
        boxDesc.Shape.HalfExtent = glm::vec3(0.5f);
        boxDesc.IsDynamic = true;
        boxDesc.Mass = 10.0f;
        boxDesc.Friction = 0.8f;
        boxDesc.PositionD = boxInitPos;
        boxDesc.UseDoublePosition = true;
        const Kite::PhysicsBodyHandle boxHandle = physicsScene.CreateBody(boxDesc);
        ok &= Check(!boxHandle.IsInvalid(), "Created dynamic box at +/-12,000 m");

        physicsScene.OptimizeBroadPhase();

        glm::dvec3 step59Pos(0.0);
        for (int i = 0; i < 60; ++i) {
            physicsScene.Step(Kite::Timestep(1.0f / 60.0f));
            if (i == 58) {
                step59Pos = physicsScene.GetBodyPositionD(boxHandle);
            }
        }
        const glm::dvec3 step60Pos = physicsScene.GetBodyPositionD(boxHandle);
        const double lateralDrift = glm::length(glm::dvec2(step60Pos.x - boxInitPos.x, step60Pos.z - boxInitPos.z));
        const double restDelta = glm::length(step60Pos - step59Pos);
        std::cout << "  +/-12,000m box lateralDrift=" << lateralDrift
                  << " m, step59->60 jitter=" << restDelta
                  << " m, finalY=" << step60Pos.y << "\n";
        ok &= Check(lateralDrift < 1e-4, "Dynamic box at +/-12,000m has lateral drift < 1e-4 m");
        ok &= Check(restDelta < 1e-4, "Dynamic box resting jitter < 1e-4 m");

        // Raycast at +/-12,000 m offset (missing the box, hitting the exact floor top face)
        const glm::dvec3 rayOrigin(12005.123456, 510.0, -11994.876544);
        const glm::dvec3 expectedHit(12005.123456, 501.0, -11994.876544);
        Kite::RayCastHitD rayHit;
        const bool hitFloor = physicsScene.CastRayD(rayOrigin, glm::vec3(0.0f, -1.0f, 0.0f), 20.0, rayHit);
        const double rayErr = hitFloor ? glm::length(rayHit.Position - expectedHit) : 999.0;
        std::cout << "  +/-12,000m CastRayD error=" << rayErr << " m\n";
        ok &= Check(hitFloor && rayErr < 1e-4, "CastRayD at +/-12,000m achieves < 1e-4 m error");

        // CharacterController at (-12000, 100, +12000)
        Kite::BodyDesc ccFloorDesc;
        ccFloorDesc.Shape.Kind = Kite::PhysicsShapeKind::Box;
        ccFloorDesc.Shape.HalfExtent = glm::vec3(20.0f, 1.0f, 20.0f);
        ccFloorDesc.IsDynamic = false;
        ccFloorDesc.PositionD = glm::dvec3(-12000.0, 99.0, 12000.0);
        ccFloorDesc.UseDoublePosition = true;
        physicsScene.CreateBody(ccFloorDesc);
        physicsScene.OptimizeBroadPhase();

        Kite::CharacterControllerSettings ccSettings;
        ccSettings.EnableInnerBody = false;
        const glm::dvec3 ccStart(-12000.125, 100.05, 12000.375);
        Kite::CharacterController cc(physicsScene, ccStart, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), ccSettings);
        for (int i = 0; i < 20; ++i) {
            cc.Update(1.0f / 60.0f);
        }
        const glm::dvec3 ccFinal = cc.GetPositionD();
        const double ccErrXZ = glm::length(glm::dvec2(ccFinal.x - ccStart.x, ccFinal.z - ccStart.z));
        std::cout << "  +/-12,000m CharacterController XZ error=" << ccErrXZ << " m, onGround=" << cc.IsOnGround() << "\n";
        ok &= Check(cc.IsOnGround() && ccErrXZ < 1e-4, "CharacterController at +/-12,000m stands grounded with < 1e-4 m XZ error");

        return ok;
    }

} // namespace

int main() {
    Kite::JobSystem::Init(0);
    bool ok = true;

    ok &= TestDoubleOverloadsNearOrigin();
    ok &= TestFarOriginDoublePrecisionQualification();

    Kite::PhysicsEngine::Shutdown();
    Kite::JobSystem::Shutdown();
    Kite::MemoryTelemetryRegistry::Get().Shutdown();
    Kite::Log::Shutdown();

    if (!ok) {
        std::cerr << "KiteM29DDoublePrecisionTests: FAIL\n";
        return 1;
    }
    std::cout << "KiteM29DDoublePrecisionTests: PASS\n";
    return 0;
}
