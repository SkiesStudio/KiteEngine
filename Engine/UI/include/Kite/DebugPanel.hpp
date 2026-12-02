#pragma once
#include <Kite/Types.hpp>
#include <glm/glm.hpp>

namespace Kite {

    struct TelemetryData {
        f32 DeltaTime = 0.0f;
        f32 FPS = 0.0f;
        glm::vec3 CameraPosition{ 0.0f };
        glm::vec3 CameraRotation{ 0.0f };

        // Physics telemetry
        bool HasPhysics = false;
        glm::vec3 BoxPosition{ 0.0f };
        glm::vec3 BoxVelocity{ 0.0f };
        bool IsBoxActive = false;

        glm::vec3 SpherePosition{ 0.0f };
        glm::vec3 SphereVelocity{ 0.0f };
        bool IsSphereActive = false;

        u32 TotalBodies = 0;
        u32 ActiveBodies = 0;

        // Physics Profiler telemetry (Zero Jolt headers)
        f32 PhysicsStepTimeMs = 0.0f;
        u64 PhysicsTotalSteps = 0;
        u64 PhysicsManifoldCacheFullCount = 0;
        u64 PhysicsBodyPairCacheFullCount = 0;
        u64 PhysicsContactConstraintsFullCount = 0;
        u64 PhysicsCookedShapeRestores = 0;
        u32 PhysicsShapeCacheEntries = 0;
        u64 PhysicsShapeCacheHits = 0;
        u64 PhysicsShapeCacheMisses = 0;
        u64 PhysicsJobHighWaterMark = 0;
        u32 PhysicsActiveDebugDraws = 0;
        bool PhysicsDeterministic = true;
        bool PhysicsDoublePrecision = false;
        bool PhysicsDebugToolsEnabled = true;

        // Physics debug visualization settings
        bool ShowPhysicsWireframe = false;
        bool DrawBoundingBoxes = false;
        bool DrawVelocity = false;
        bool DrawCenterOfMass = false;
        bool DrawWorldTransforms = false;
        bool DrawConstraints = true;
        bool DrawConstraintLimits = false;
        bool DrawSleepState = false;
        bool DrawMaterialColors = false;
        bool DrawContacts = false;
        bool DrawQueryDebug = true;
        bool DrawCollidersSelectedOnly = false;
        u32 DebugLineCount = 0;

        bool IsChaseCamera = false;
    };

    class DebugPanel {
    public:
        DebugPanel() = default;

        void OnImGuiRender(TelemetryData& telemetry, bool* p_open = nullptr);
    };

}
