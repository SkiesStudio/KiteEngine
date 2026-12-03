#pragma once
#include <Kite/PhysicsDrawSettings.hpp>
#include <string>
#include <string_view>
#include <unordered_map>

namespace Kite {

    struct ViewportDebugDrawSettings {
        bool Enabled = false;
        bool ShowPhysicsDebug = false;
        PhysicsDrawSettings Physics{};
        bool ShowEntityBounds = false;
        bool ShowLightVolumes = false;
        bool ShowReflectionProbes = false;
        bool ShowExtensionDebug = true;
        bool DepthTestEnabled = true;
        std::unordered_map<std::string, bool> CustomChannels;

        static ViewportDebugDrawSettings Disabled() {
            ViewportDebugDrawSettings s{};
            s.Enabled = false;
            s.ShowPhysicsDebug = false;
            s.ShowEntityBounds = false;
            s.ShowLightVolumes = false;
            s.ShowReflectionProbes = false;
            s.ShowExtensionDebug = false;
            return s;
        }

        bool HasAnyOverlayEnabled() const {
            if (!Enabled) return false;
            if (ShowPhysicsDebug || ShowEntityBounds || ShowLightVolumes || ShowReflectionProbes) {
                return true;
            }
            for (const auto& [name, on] : CustomChannels) {
                (void)name;
                if (on) return true;
            }
            return false;
        }

        bool IsChannelEnabled(std::string_view channel) const {
            if (!ShowExtensionDebug) {
                return false;
            }
            if (channel.empty()) {
                return true;
            }
            if (const auto it = CustomChannels.find(std::string(channel)); it != CustomChannels.end()) {
                return it->second;
            }
            return true;
        }

        void SetChannelEnabled(std::string channel, bool enabled) {
            if (!channel.empty()) {
                CustomChannels[std::move(channel)] = enabled;
            }
        }
    };

} // namespace Kite
