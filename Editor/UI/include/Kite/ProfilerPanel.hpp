#pragma once
#include <Kite/Types.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <string>

namespace Kite {

    enum class ProfilerPanelTab : uint8_t {
        CPUFlamegraph = 0,
        GPUPasses = 1,
        MemoryVRAM = 2,
        PhysicsDiagnostics = 3,
        WorldPartition = 4
    };

    struct ProfilerTelemetryData {
        f32 DeltaTime = 0.0f;
        f32 FPS = 0.0f;
        glm::vec3 CameraPosition{ 0.0f };
        glm::vec3 CameraRotation{ 0.0f };

        struct WorldProfile {
            uint64_t Id = 0, Groups = 0, Live = 0, Resident = 0, Cells = 0, Pinned = 0;
            uint64_t Bytes = 0, Reading = 0, Peak = 0, Failures = 0, Discarded = 0;
            double PumpMs = 0, BuildMs = 0;
        } World;

        // Physics telemetry (zero Jolt headers; all 17 M27 fields + TempAllocator + BroadPhase)
        bool HasPhysics = false;
        u32 TotalBodies = 0;
        u32 ActiveBodies = 0;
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

        u32 PhysicsActiveBroadPhaseQueries = 0;
        u64 PhysicsTempAllocatorCurrentBytes = 0;
        u64 PhysicsTempAllocatorPeakBytes = 0;
        u64 PhysicsTempAllocatorCapacityBytes = 0;
        u64 PhysicsTempAllocatorMallocFallbackCount = 0;

        // Physics debug visualization toggles (shared until Wave 5 toolbar also mirrors them)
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
    };

    class ProfilerPanel {
    public:
        ProfilerPanel() = default;

        void OnImGuiRender(ProfilerTelemetryData& telemetry, bool* p_open = nullptr);
        void SetActiveTab(ProfilerPanelTab tab) { m_RequestedTab = static_cast<int>(tab); }

    private:
        uint64_t m_SelectedFrameIndex = 0;
        bool m_GroupGPUPasses = true;
        char m_ScopeFilter[128] = {};
        int m_RequestedTab = -1;
        std::string m_LastExportMessage;
        bool m_LastExportOk = true;
    };

} // namespace Kite
