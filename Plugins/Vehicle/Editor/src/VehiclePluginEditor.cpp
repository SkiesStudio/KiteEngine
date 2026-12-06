#include <Kite/PluginSDK.hpp>
#include "KiteVehicle/VehicleComponents.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#if defined(_WIN32)
#define KITE_MODULE_IMPORT extern "C" __declspec(dllimport)
#else
#define KITE_MODULE_IMPORT extern "C"
#endif

KITE_MODULE_IMPORT KiteVehicle::ChassisConfig* kite_vehicle_chassis_config(void*) noexcept;
KITE_MODULE_IMPORT KiteVehicle::ChassisRuntimeState* kite_vehicle_chassis_runtime(void*) noexcept;
KITE_MODULE_IMPORT KiteVehicle::WheelConfig* kite_vehicle_wheel_config(void*) noexcept;
KITE_MODULE_IMPORT KiteVehicle::WheelRuntimeState* kite_vehicle_wheel_runtime(void*) noexcept;

namespace {

const Kite::SDK::EditorServices* s_Editor = nullptr;
const Kite::SDK::RuntimeServices* s_Runtime = nullptr;
const Kite::SDK::EditorPanelService* s_PanelService = nullptr;
std::uint64_t s_Owner = 0ull;
constexpr const char* kTelemetryPanelId = "kite.vehicle/TelemetryPanel";
constexpr const char* kVehicleTemplateId = "kite.vehicle/VehicleTemplate";

void DrawTelemetryPanel(void*, const Kite::SDK::EditorPanelContextPOD* ctx) {
    if (!s_PanelService || s_Owner == 0ull || !ctx) return;

    const std::uint64_t sceneId = ctx->ActiveSceneId;
    const std::uint64_t targetUUID = ctx->PrimaryTargetEntityUUID;

    if (s_PanelService->TextColored) {
        s_PanelService->TextColored(
            s_PanelService->User, s_Owner,
            ctx->IsPlayMode != 0u ? Kite::SDK::EditorPanelTone::Accent : Kite::SDK::EditorPanelTone::Muted,
            ctx->IsPlayMode != 0u ? "Session: Play Mode (Live Physics)" : "Session: Edit Mode");
    }

    void* comp = (s_Runtime && s_Runtime->GetComponent && sceneId != 0ull && targetUUID != 0ull)
        ? s_Runtime->GetComponent(s_Runtime->User, s_Owner, {sceneId, targetUUID}, KiteVehicle::kChassisTypeId)
        : nullptr;
    if (!comp) {
        if (s_PanelService->TextColored) {
            s_PanelService->TextColored(s_PanelService->User, s_Owner, Kite::SDK::EditorPanelTone::Muted,
                                      "No Vehicle Chassis component found in the active scene.");
        }
        return;
    }

    if (s_PanelService->FindEntitiesWithComponent && s_PanelService->SelectEntity) {
        std::array<std::uint64_t, 16> uuids{};
        std::uint32_t total = 0u;
        if (s_PanelService->FindEntitiesWithComponent(
                s_PanelService->User, s_Owner, sceneId, KiteVehicle::kChassisTypeId,
                uuids.data(), static_cast<std::uint32_t>(uuids.size()), &total) == Kite::SDK::EditorPanelStatus::Ok &&
            total > 1u) {
            const std::uint32_t count = std::min<std::uint32_t>(total, static_cast<std::uint32_t>(uuids.size()));
            std::int32_t currentIdx = 0;
            std::vector<std::string> labels(count);
            std::vector<const char*> ptrs(count);
            for (std::uint32_t i = 0u; i < count; ++i) {
                char buf[64]{};
                std::snprintf(buf, sizeof(buf), "Vehicle #%llu", static_cast<unsigned long long>(uuids[i]));
                labels[i] = buf;
                ptrs[i] = labels[i].c_str();
                if (uuids[i] == targetUUID) currentIdx = static_cast<std::int32_t>(i);
            }
            if (s_PanelService->Combo &&
                s_PanelService->Combo(s_PanelService->User, s_Owner, "Target Vehicle", &currentIdx, ptrs.data(), count) &&
                currentIdx >= 0 && static_cast<std::uint32_t>(currentIdx) < count) {
                s_PanelService->SelectEntity(s_PanelService->User, s_Owner, sceneId, uuids[static_cast<std::uint32_t>(currentIdx)]);
            }
        }
    }

    auto* runtime = kite_vehicle_chassis_runtime(comp);
    if (!runtime) {
        if (s_PanelService->TextColored) {
            s_PanelService->TextColored(s_PanelService->User, s_Owner, Kite::SDK::EditorPanelTone::Warning,
                                      "Chassis runtime telemetry state unavailable.");
        }
        return;
    }

    if (s_PanelService->SectionHeader &&
        s_PanelService->SectionHeader(s_PanelService->User, s_Owner, "Drive Telemetry", true)) {
        char speedBuf[64]{};
        char rpmBuf[64]{};
        char gearBuf[64]{};
        std::snprintf(speedBuf, sizeof(speedBuf), "Speed: %d km/h", static_cast<int>(runtime->CurrentSpeedKmh));
        std::snprintf(rpmBuf, sizeof(rpmBuf), "Engine RPM: %d", static_cast<int>(runtime->CurrentRPM));
        const char* gearStr = runtime->CurrentGear < 0 ? "R" : (runtime->CurrentGear == 0 ? "N" : nullptr);
        if (gearStr) {
            std::snprintf(gearBuf, sizeof(gearBuf), "Gear: %s", gearStr);
        } else {
            std::snprintf(gearBuf, sizeof(gearBuf), "Gear: %d", runtime->CurrentGear);
        }
        if (s_PanelService->Text) {
            s_PanelService->Text(s_PanelService->User, s_Owner, speedBuf);
            s_PanelService->Text(s_PanelService->User, s_Owner, rpmBuf);
            s_PanelService->Text(s_PanelService->User, s_Owner, gearBuf);
        }
        if (s_PanelService->TextColored) {
            s_PanelService->TextColored(
                s_PanelService->User, s_Owner,
                runtime->IsOnGround ? Kite::SDK::EditorPanelTone::Success : Kite::SDK::EditorPanelTone::Warning,
                runtime->IsOnGround ? "Ground Contact: Grounded" : "Ground Contact: Airborne");
        }
        if (s_PanelService->Spacing) s_PanelService->Spacing(s_PanelService->User, s_Owner);
        if (s_PanelService->Button && s_PanelService->Button(s_PanelService->User, s_Owner, "Reset Vehicle Dynamics")) {
            runtime->Reset();
        }
    }
}

void DrawChassisInspector(void*, Kite::SDK::EntityRef, void* value) {
    if (!s_Editor || !value) return;

    s_Editor->Text(s_Editor->User, "=== Vehicle Chassis Configuration ===");
    auto* config = kite_vehicle_chassis_config(value);
    auto* runtime = kite_vehicle_chassis_runtime(value);

    if (config) {
        s_Editor->DragFloat(s_Editor->User, "Half Width (m)", &config->HalfExtents[0], 0.05f);
        s_Editor->DragFloat(s_Editor->User, "Half Height (m)", &config->HalfExtents[1], 0.05f);
        s_Editor->DragFloat(s_Editor->User, "Half Length (m)", &config->HalfExtents[2], 0.05f);
        s_Editor->DragFloat(s_Editor->User, "Chassis Mass (kg)", &config->Mass, 10.0f);
        s_Editor->DragFloat(s_Editor->User, "CoM Offset Y (m)", &config->CenterOfMassOffset[1], 0.02f);
        s_Editor->DragFloat(s_Editor->User, "Max Torque (N.m)", &config->MaxEngineTorque, 10.0f);
        s_Editor->DragFloat(s_Editor->User, "Min Idle RPM", &config->MinRPM, 50.0f);
        s_Editor->DragFloat(s_Editor->User, "Max Redline RPM", &config->MaxRPM, 100.0f);
        s_Editor->DragFloat(s_Editor->User, "Max Steer Angle (deg)", &config->MaxSteerAngle, 1.0f);
        s_Editor->DragFloat(s_Editor->User, "Service Brake Torque", &config->MaxBrakeTorque, 50.0f);
        s_Editor->DragFloat(s_Editor->User, "Handbrake Torque", &config->MaxHandbrakeTorque, 50.0f);

        // Configuration diagnostics
        s_Editor->Text(s_Editor->User, "--- Diagnostics ---");
        if (config->Mass <= 0.0f || !std::isfinite(config->Mass)) {
            s_Editor->Text(s_Editor->User, "[ERROR] Chassis mass must be strictly positive!");
        } else if (config->MinRPM >= config->MaxRPM) {
            s_Editor->Text(s_Editor->User, "[ERROR] Max RPM must be strictly greater than Min RPM!");
        } else if (config->MaxSteerAngle < 0.0f || config->MaxSteerAngle > 90.0f) {
            s_Editor->Text(s_Editor->User, "[ERROR] Steer angle must be in range [0, 90] degrees!");
        } else if (config->HalfExtents[0] <= 0.0f || config->HalfExtents[1] <= 0.0f || config->HalfExtents[2] <= 0.0f) {
            s_Editor->Text(s_Editor->User, "[ERROR] All chassis half-extents must be strictly positive!");
        } else {
            s_Editor->Text(s_Editor->User, "[OK] Chassis configuration is valid.");
        }
    }

    if (runtime) {
        s_Editor->Text(s_Editor->User, "=== Live Telemetry ===");
        s_Editor->Text(s_Editor->User, ("Vehicle Speed: " + std::to_string(static_cast<int>(runtime->CurrentSpeedKmh)) + " km/h").c_str());
        s_Editor->Text(s_Editor->User, ("Engine RPM: " + std::to_string(static_cast<int>(runtime->CurrentRPM))).c_str());
        s_Editor->Text(s_Editor->User, ("Current Gear: " + (runtime->CurrentGear < 0 ? "R" : (runtime->CurrentGear == 0 ? "N" : std::to_string(runtime->CurrentGear)))).c_str());
        s_Editor->Text(s_Editor->User, runtime->IsOnGround ? "Ground Contact: Grounded" : "Ground Contact: Airborne");

        if (s_Editor->Button && s_Editor->Button(s_Editor->User, "Reset Vehicle Dynamics")) {
            runtime->Reset();
        }
    }

    if (s_PanelService && s_PanelService->SetPanelOpen && s_Owner != 0ull) {
        if (s_Editor->Button && s_Editor->Button(s_Editor->User, "Open Vehicle Telemetry")) {
            s_PanelService->SetPanelOpen(s_PanelService->User, s_Owner, kTelemetryPanelId, true);
        }
    }
}

void DrawWheelInspector(void*, Kite::SDK::EntityRef, void* value) {
    if (!s_Editor || !value) return;

    s_Editor->Text(s_Editor->User, "=== Vehicle Wheel Configuration ===");
    auto* config = kite_vehicle_wheel_config(value);
    auto* runtime = kite_vehicle_wheel_runtime(value);

    if (config) {
        static const char* s_WheelNames[4] = { "0 (Front Left)", "1 (Front Right)", "2 (Rear Left)", "3 (Rear Right)" };
        const char* wheelName = (config->WheelIndex < 4) ? s_WheelNames[config->WheelIndex] : "Unknown";
        s_Editor->Text(s_Editor->User, ("Assigned Role: " + std::string(wheelName)).c_str());

        s_Editor->DragFloat(s_Editor->User, "Tire Radius (m)", &config->Radius, 0.01f);
        s_Editor->DragFloat(s_Editor->User, "Tire Width (m)", &config->Width, 0.01f);
        s_Editor->DragFloat(s_Editor->User, "Suspension Min Length (m)", &config->SuspensionMinLength, 0.01f);
        s_Editor->DragFloat(s_Editor->User, "Suspension Max Length (m)", &config->SuspensionMaxLength, 0.01f);
        s_Editor->DragFloat(s_Editor->User, "Spring Frequency (Hz)", &config->SpringFrequency, 0.1f);
        s_Editor->DragFloat(s_Editor->User, "Spring Damping Ratio", &config->SpringDamping, 0.05f);
        s_Editor->DragFloat(s_Editor->User, "Service Brake Ratio", &config->BrakeRatio, 0.05f);
        s_Editor->DragFloat(s_Editor->User, "Handbrake Ratio", &config->HandbrakeRatio, 0.05f);

        // Configuration diagnostics
        s_Editor->Text(s_Editor->User, "--- Diagnostics ---");
        if (config->Radius <= 0.0f || !std::isfinite(config->Radius)) {
            s_Editor->Text(s_Editor->User, "[ERROR] Tire radius must be strictly positive!");
        } else if (config->SuspensionMinLength >= config->SuspensionMaxLength) {
            s_Editor->Text(s_Editor->User, "[ERROR] Suspension min length must be strictly less than max length!");
        } else if (config->WheelIndex > 3) {
            s_Editor->Text(s_Editor->User, "[ERROR] Wheel index must be 0, 1, 2, or 3!");
        } else if (config->BrakeRatio < 0.0f || config->BrakeRatio > 1.0f) {
            s_Editor->Text(s_Editor->User, "[ERROR] Brake ratio must be within [0.0, 1.0]!");
        } else {
            s_Editor->Text(s_Editor->User, "[OK] Wheel configuration is valid.");
        }
    }

    if (runtime) {
        s_Editor->Text(s_Editor->User, "=== Live Wheel Telemetry ===");
        s_Editor->Text(s_Editor->User, runtime->IsOnGround ? "Wheel Contact: Grounded" : "Wheel Contact: Airborne");
        s_Editor->Text(s_Editor->User, ("Suspension Length: " + std::to_string(runtime->CurrentSuspensionLength) + " m").c_str());
        s_Editor->Text(s_Editor->User, ("Steer Angle: " + std::to_string(runtime->SteerAngle * 57.2957795f) + " deg").c_str());
        s_Editor->Text(s_Editor->User, ("Angular Velocity: " + std::to_string(runtime->AngularVelocity) + " rad/s").c_str());
        s_Editor->Text(s_Editor->User, ("Longitudinal Slip: " + std::to_string(runtime->LongitudinalSlip)).c_str());
        s_Editor->Text(s_Editor->User, ("Lateral Slip: " + std::to_string(runtime->LateralSlip)).c_str());
    }
}

} // namespace

#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
#endif

KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    if (!host) return false;
    s_Owner = host->owner_id;
    s_Editor = static_cast<const Kite::SDK::EditorServices*>(
        host->get_service(host->user_data, Kite::SDK::EditorService, sizeof(Kite::SDK::EditorServices)));
    if (!s_Editor || s_Editor != KiteEditorHost_GetV1()) {
        return false;
    }

    if (!s_Editor->RegisterInspector(s_Editor->User, host->owner_id, KiteVehicle::kChassisTypeId, DrawChassisInspector, nullptr)) {
        return false;
    }
    if (!s_Editor->RegisterInspector(s_Editor->User, host->owner_id, KiteVehicle::kWheelTypeId, DrawWheelInspector, nullptr)) {
        return false;
    }

    s_Runtime = static_cast<const Kite::SDK::RuntimeServices*>(
        host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
    s_PanelService = static_cast<const Kite::SDK::EditorPanelService*>(
        host->get_service(host->user_data, Kite::SDK::EditorPanelServiceId, sizeof(Kite::SDK::EditorPanelService)));
    if (s_PanelService && s_PanelService->RegisterIconFile) {
        (void)s_PanelService->RegisterIconFile(s_PanelService->User, s_Owner,
                                               "kite.vehicle/vehicle", "Resources/Icons/vehicle.svg");
    }
    if (s_PanelService && s_PanelService->RegisterPanel) {
        Kite::SDK::EditorPanelDescPOD panel{};
        panel.StructSize = sizeof(panel);
        panel.Version = Kite::SDK::Version;
        panel.PanelId = kTelemetryPanelId;
        panel.Title = "Vehicle Telemetry";
        panel.ShortLabel = "Vehicle";
        panel.IconName = "kite.vehicle/vehicle";
        panel.Tooltip = "Live vehicle chassis telemetry & dynamics reset";
        panel.LinkedViewportToolId = nullptr;
        panel.TargetComponentTypeId = KiteVehicle::kChassisTypeId;
        panel.Kind = Kite::SDK::EditorPanelKind::UtilityPanel;
        panel.DefaultSlot = Kite::SDK::EditorPanelSlot::RightDock;
        panel.SortOrder = 200;
        panel.Draw = &DrawTelemetryPanel;
        (void)s_PanelService->RegisterPanel(s_PanelService->User, s_Owner, &panel);
    }
    if (s_PanelService && s_PanelService->RegisterEntityTemplate) {
        Kite::SDK::EditorEntityTemplateDescPOD tmpl{};
        tmpl.StructSize = sizeof(tmpl);
        tmpl.Version = Kite::SDK::Version;
        tmpl.TemplateId = kVehicleTemplateId;
        tmpl.DisplayName = "Vehicle";
        tmpl.Category = nullptr;
        tmpl.IconName = "kite.vehicle/vehicle";
        tmpl.ComponentTypeId = KiteVehicle::kChassisTypeId;
        tmpl.ActivatePanelId = nullptr;
        tmpl.SortOrder = 40;
        (void)s_PanelService->RegisterEntityTemplate(s_PanelService->User, s_Owner, &tmpl);
    }
    return true;
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    if (s_PanelService && s_PanelService->UnregisterEntityTemplate && s_Owner != 0ull) {
        s_PanelService->UnregisterEntityTemplate(s_PanelService->User, s_Owner, kVehicleTemplateId);
    }
    if (s_PanelService && s_PanelService->UnregisterPanel && s_Owner != 0ull) {
        s_PanelService->UnregisterPanel(s_PanelService->User, s_Owner, kTelemetryPanelId);
    }
    if (s_PanelService && s_PanelService->UnregisterIcon && s_Owner != 0ull) {
        s_PanelService->UnregisterIcon(s_PanelService->User, s_Owner, "kite.vehicle/vehicle");
    }
    s_PanelService = nullptr;
    s_Runtime = nullptr;
    s_Editor = nullptr;
    s_Owner = 0ull;
}
