#pragma once
#include <Kite/ScriptableEntity.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <Kite/Scene.hpp>
#include <Kite/Log.hpp>
#include <algorithm>
#include <string>

class HudTelemetryScript : public Kite::ScriptableEntity {
public:
    std::string Status = "ONLINE";
    float Shield = 0.65f;
    float Thrust = 0.42f;
    int32_t ShieldPct = 65;
    int32_t ThrustPct = 42;
    int32_t BoostCount = 0;

    static void RegisterFields(Kite::ScriptFieldRegistry& reg) {
        reg.AddField("Hud.Status", &HudTelemetryScript::Status);
        reg.AddField("Hud.Shield", &HudTelemetryScript::Shield);
        reg.AddField("Hud.Thrust", &HudTelemetryScript::Thrust);
        reg.AddField("Hud.ShieldPct", &HudTelemetryScript::ShieldPct);
        reg.AddField("Hud.ThrustPct", &HudTelemetryScript::ThrustPct);
        reg.AddField("Hud.BoostCount", &HudTelemetryScript::BoostCount);
    }

    void OnCreate() override {
        auto* scene = GetEntity().GetScene();
        if (!scene) return;
        auto& ctx = scene->GetUIDataContext();
        ctx.RegisterAction("Hud.TriggerBoost", [this]() {
            ++BoostCount;
            Status = "BOOST_ACTIVE";
            Shield = 0.92f;
            Thrust = 0.88f;
            ShieldPct = 92;
            ThrustPct = 88;
            KITE_INFO("M18_HUD_ACTION_TRIGGERED action=Hud.TriggerBoost boost={0} status={1}", BoostCount, Status);
        });
        ctx.RegisterAction("Hud.ResetBoost", [this]() {
            Status = "STANDBY_RESET";
            Shield = 0.50f;
            Thrust = 0.35f;
            ShieldPct = 50;
            ThrustPct = 35;
            KITE_INFO("M18_HUD_ACTION_TRIGGERED action=Hud.ResetBoost boost={0} status={1}", BoostCount, Status);
        });
    }

    void OnUpdate(Kite::Timestep ts) override {
        m_Elapsed += ts.GetSeconds();
        if (Status == "ONLINE") {
            const float delta = 0.12f * std::min(1.0f, m_Elapsed);
            Shield = std::clamp(0.65f + delta, 0.0f, 1.0f);
            Thrust = std::clamp(0.42f + delta * 1.5f, 0.0f, 1.0f);
            ShieldPct = static_cast<int32_t>(Shield * 100.0f);
            ThrustPct = static_cast<int32_t>(Thrust * 100.0f);
        }
    }

private:
    float m_Elapsed = 0.0f;
};

KITE_REGISTER_SCRIPT(HudTelemetryScript)
