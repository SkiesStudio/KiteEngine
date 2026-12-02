#include <Kite/DebugPanel.hpp>
#include <Kite/EditorTheme.hpp>
#include <Kite/EditorIcons.hpp>
#include <imgui.h>

namespace Kite {

    void DebugPanel::OnImGuiRender(TelemetryData& telemetry, bool* p_open) {
        if (p_open && !*p_open) return;

        ImGui::SetNextWindowPos(ImVec2(16.0f, 16.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(340.0f, 480.0f), ImGuiCond_FirstUseEver);

        if (!ImGui::Begin("Performance & Debug", p_open)) {
            ImGui::End();
            return;
        }

        // 1. Performance Profiler
        ImGui::TextColored(EditorTheme::CompileCyan, KITE_ICON_GAUGE " Performance Metrics");
        ImGui::Separator();
        
        ImVec4 fpsColor = telemetry.FPS >= 55.0f ? EditorTheme::PlayGreen
                        : (telemetry.FPS >= 30.0f ? EditorTheme::PauseAmber
                                                  : EditorTheme::ErrorRed);
        ImGui::TextColored(fpsColor, "Frames Per Second: %.1f FPS", telemetry.FPS);
        ImGui::Text("Frame Time: %.2f ms", telemetry.DeltaTime * 1000.0f);

        ImGui::Spacing();
        ImGui::TextColored(EditorTheme::AccentBlueHover, KITE_ICON_CAMERA " Camera Transform");
        ImGui::Separator();
        ImGui::Text("Pos: (%.2f, %.2f, %.2f)", 
                    telemetry.CameraPosition.x, telemetry.CameraPosition.y, telemetry.CameraPosition.z);
        ImGui::Text("Rot: Pitch %.1f deg | Yaw %.1f deg", 
                    telemetry.CameraRotation.x, telemetry.CameraRotation.y);

        // 2. Jolt Physics Diagnostics & Visualization
        if (telemetry.HasPhysics) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(0.3f, 1.0f, 0.4f, 1.0f), "Physics Profiler & Visualization");
            ImGui::Separator();
            ImGui::Text("Bodies: %u Total (%u Active)", telemetry.TotalBodies, telemetry.ActiveBodies);
            ImGui::Text("Step Time: %.3f ms (Steps: %llu)",
                        telemetry.PhysicsStepTimeMs,
                        static_cast<unsigned long long>(telemetry.PhysicsTotalSteps));
            ImGui::Text("Build: %s | %s | DebugTools: %s",
                        telemetry.PhysicsDeterministic ? "Deterministic" : "Fast",
                        telemetry.PhysicsDoublePrecision ? "Float64" : "Float32",
                        telemetry.PhysicsDebugToolsEnabled ? "ON" : "OFF");
            ImGui::Text("ShapeCache: %u entries (%llu hits / %llu misses, %llu restores)",
                        telemetry.PhysicsShapeCacheEntries,
                        static_cast<unsigned long long>(telemetry.PhysicsShapeCacheHits),
                        static_cast<unsigned long long>(telemetry.PhysicsShapeCacheMisses),
                        static_cast<unsigned long long>(telemetry.PhysicsCookedShapeRestores));
            ImGui::Text("EnkiTS Job HWM: %llu | Active Query Draws: %u",
                        static_cast<unsigned long long>(telemetry.PhysicsJobHighWaterMark),
                        telemetry.PhysicsActiveDebugDraws);

            const u64 poolWarnings = telemetry.PhysicsManifoldCacheFullCount +
                                     telemetry.PhysicsBodyPairCacheFullCount +
                                     telemetry.PhysicsContactConstraintsFullCount;
            if (poolWarnings > 0) {
                ImGui::TextColored(EditorTheme::ErrorRed,
                                   "Pool Full Alerts: Manifold=%llu Pair=%llu Contact=%llu",
                                   static_cast<unsigned long long>(telemetry.PhysicsManifoldCacheFullCount),
                                   static_cast<unsigned long long>(telemetry.PhysicsBodyPairCacheFullCount),
                                   static_cast<unsigned long long>(telemetry.PhysicsContactConstraintsFullCount));
            } else {
                ImGui::TextDisabled("Pool Health: OK (0 overflows)");
            }

            ImGui::Spacing();
            ImGui::Checkbox("Show Physics Wireframe [F1]", &telemetry.ShowPhysicsWireframe);
            if (telemetry.ShowPhysicsWireframe) {
                ImGui::Indent(12.0f);
                ImGui::Checkbox("Draw Bounding Boxes", &telemetry.DrawBoundingBoxes);
                ImGui::Checkbox("Draw Center of Mass", &telemetry.DrawCenterOfMass);
                ImGui::Checkbox("Draw World Transforms", &telemetry.DrawWorldTransforms);
                ImGui::Checkbox("Draw Velocity Vectors", &telemetry.DrawVelocity);
                ImGui::Checkbox("Draw Constraints / Joints", &telemetry.DrawConstraints);
                ImGui::Checkbox("Draw Constraint Limits", &telemetry.DrawConstraintLimits);
                ImGui::Checkbox("Draw Sleep State Colors", &telemetry.DrawSleepState);
                if (ImGui::Checkbox("Draw Material Colors", &telemetry.DrawMaterialColors) && telemetry.DrawMaterialColors) {
                    telemetry.DrawSleepState = false;
                }
                if (telemetry.DrawSleepState) {
                    telemetry.DrawMaterialColors = false;
                }
                ImGui::Checkbox("Draw Contacts & Normals", &telemetry.DrawContacts);
                ImGui::Checkbox("Draw Query Debug Lines", &telemetry.DrawQueryDebug);
                ImGui::Checkbox("Selected Collider Only (Edit)", &telemetry.DrawCollidersSelectedOnly);
                ImGui::TextColored(ImVec4(0.8f, 0.8f, 0.8f, 1.0f), "Debug Lines: %u", telemetry.DebugLineCount);
                ImGui::Unindent(12.0f);
            }
        }

        // 3. Controls Quick Guide
        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Editor Controls Guide")) {
            ImGui::BulletText("Play/Stop Simulation: Toolbar [Play] / [Stop]");
            ImGui::BulletText("View Navigation: Hold RMB + WASD to fly (Shift: Speed up)");
            ImGui::BulletText("Transform Gizmo: W (Move), E (Rotate), R (Scale)");
            ImGui::BulletText("Physics Wireframe: F1 toggle");
        }

        ImGui::End();
    }

}
