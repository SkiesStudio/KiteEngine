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
        bool ShowNavMesh = false;
        bool ShowWindFieldGrid = false;
        bool ShowExtensionDebug = true;
        bool DepthTestEnabled = true;
        std::unordered_map<std::string, bool> CustomChannels{
            {"NavMeshPolys", false},
            {"NavMeshTileBorders", false},
            {"NavMeshObstacles", false},
            {"NavOffMeshLinks", false},
            {"NavAgentPaths", false},
            {"WindFieldGrid", false},
            {"TerrainChunkBounds", false},
            {"TerrainLODColors", false},
            {"TerrainSlopeHeatmap", false},
            {"SplineFrames", false},
            {"WaterFlow", false},
            {"StreamingRings", false},
            {"TextureMipStreaming", false},
            {"FoliageCells", false},
            {"FoliageCollisionPool", false},
            {"GrassBendMap", false},
            {"DDGICascades", false},
            {"DDGIProbeStates", false}
        };

        static ViewportDebugDrawSettings Disabled() {
            ViewportDebugDrawSettings s{};
            s.Enabled = false;
            s.ShowPhysicsDebug = false;
            s.ShowEntityBounds = false;
            s.ShowLightVolumes = false;
            s.ShowReflectionProbes = false;
            s.ShowNavMesh = false;
            s.ShowWindFieldGrid = false;
            s.ShowExtensionDebug = false;
            return s;
        }

        bool HasAnyOverlayEnabled() const {
            if (!Enabled) return false;
            if (ShowPhysicsDebug || ShowEntityBounds || ShowLightVolumes || ShowReflectionProbes || ShowNavMesh || ShowWindFieldGrid) {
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

        bool IsNavChannelEnabled(std::string_view channel) const {
            if (channel.empty()) {
                return false;
            }
            if (const auto it = CustomChannels.find(std::string(channel)); it != CustomChannels.end()) {
                return it->second;
            }
            return false;
        }

        bool IsWindChannelEnabled() const {
            return ShowWindFieldGrid || IsNavChannelEnabled("WindFieldGrid");
        }

        void SetChannelEnabled(std::string channel, bool enabled) {
            if (!channel.empty()) {
                CustomChannels[std::move(channel)] = enabled;
            }
        }
    };

} // namespace Kite
