#pragma once
#include <Axle/DataComponents.hpp>
#include <Axle/Entity.hpp>
#include <ostream>
#include <string>

namespace Axle {

    inline std::string TrimActorStateLine(const std::string& str) {
        const size_t first = str.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return "";
        const size_t last = str.find_last_not_of(" \t\r\n");
        return str.substr(first, last - first + 1);
    }

    inline bool ParseActorStateBool(const std::string& val) {
        return val == "true" || val == "1";
    }

    inline void WriteEntityActorStateYaml(std::ostream& out, Entity entity) {
        if (entity.HasComponent<EntityStateComponent>()) {
            const auto& state = entity.GetComponent<EntityStateComponent>();
            out << "    EntityStateComponent:\n";
            out << "      EnabledSelf: " << (state.EnabledSelf ? "true" : "false") << "\n";
            out << "      VisibleSelf: " << (state.VisibleSelf ? "true" : "false") << "\n";
            out << "      HiddenInGame: " << (state.HiddenInGame ? "true" : "false") << "\n";
            out << "      EditorOnly: " << (state.EditorOnly ? "true" : "false") << "\n";
        }
        if (entity.HasComponent<LayerComponent>()) {
            const auto& lc = entity.GetComponent<LayerComponent>();
            out << "    LayerComponent:\n";
            out << "      Layer: " << static_cast<u32>(LayerComponent::ClampLayer(lc.Layer)) << "\n";
        }
        if (entity.HasComponent<GameplayTagComponent>()) {
            const auto& gtc = entity.GetComponent<GameplayTagComponent>();
            if (!gtc.Tags.empty()) {
                out << "    GameplayTagComponent:\n";
                out << "      Tags:\n";
                for (const auto& tag : gtc.Tags) {
                    out << "        - " << tag << "\n";
                }
            }
        }
    }

    inline void ReadEntityStateField(const std::string& trimmed, EntityStateComponent& state) {
        if (trimmed.rfind("EnabledSelf:", 0) == 0) {
            state.EnabledSelf = ParseActorStateBool(TrimActorStateLine(trimmed.substr(12)));
        } else if (trimmed.rfind("VisibleSelf:", 0) == 0) {
            state.VisibleSelf = ParseActorStateBool(TrimActorStateLine(trimmed.substr(12)));
        } else if (trimmed.rfind("HiddenInGame:", 0) == 0) {
            state.HiddenInGame = ParseActorStateBool(TrimActorStateLine(trimmed.substr(13)));
        } else if (trimmed.rfind("EditorOnly:", 0) == 0) {
            state.EditorOnly = ParseActorStateBool(TrimActorStateLine(trimmed.substr(11)));
        }
    }

    inline void ReadLayerField(const std::string& trimmed, LayerComponent& lc) {
        if (trimmed.rfind("Layer:", 0) == 0) {
            try {
                const int parsed = std::stoi(TrimActorStateLine(trimmed.substr(6)));
                lc.Layer = LayerComponent::ClampLayer(parsed < 0 ? 0u : static_cast<u32>(parsed));
            } catch (...) {}
        }
    }

    inline void ReadGameplayTagLine(const std::string& trimmed, GameplayTagComponent& gtc) {
        if (trimmed.rfind("- ", 0) == 0) {
            gtc.AddTag(TrimActorStateLine(trimmed.substr(2)));
        }
    }

}
