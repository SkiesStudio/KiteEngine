#pragma once
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <ostream>
#include <string>

namespace Kite {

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
        if (entity.HasComponent<PlayerControllerComponent>()) {
            const auto& pcc = entity.GetComponent<PlayerControllerComponent>();
            out << "    PlayerControllerComponent:\n";
            out << "      PossessedPawnUUID: " << static_cast<u64>(pcc.PossessedPawnUUID) << "\n";
            out << "      AutoPossessOnStart: " << (pcc.AutoPossessOnStart ? "true" : "false") << "\n";
            out << "      PlayerIndex: " << static_cast<u32>(pcc.PlayerIndex) << "\n";
            out << "      LookSensitivity: " << pcc.LookSensitivity << "\n";
            out << "      MinPitchDeg: " << pcc.MinPitchDeg << "\n";
            out << "      MaxPitchDeg: " << pcc.MaxPitchDeg << "\n";
            out << "      ConsumeInput: " << (pcc.ConsumeInput ? "true" : "false") << "\n";
        }
        if (entity.HasComponent<PrefabInstanceComponent>()) {
            const auto& pic = entity.GetComponent<PrefabInstanceComponent>();
            out << "    PrefabInstanceComponent:\n";
            out << "      SourceAssetPath: " << pic.SourceAssetPath << "\n";
            out << "      SourceUUID: " << static_cast<u64>(pic.SourceUUID) << "\n";
            out << "      InstanceNodeUUID: " << static_cast<u64>(pic.InstanceNodeUUID) << "\n";
            out << "      IsRoot: " << (pic.IsRoot ? "true" : "false") << "\n";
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

    inline void ReadPlayerControllerField(const std::string& trimmed, PlayerControllerComponent& pcc) {
        try {
            if (trimmed.rfind("PossessedPawnUUID:", 0) == 0) {
                pcc.PossessedPawnUUID = UUID(std::stoull(TrimActorStateLine(trimmed.substr(18))));
            } else if (trimmed.rfind("AutoPossessOnStart:", 0) == 0) {
                pcc.AutoPossessOnStart = ParseActorStateBool(TrimActorStateLine(trimmed.substr(19)));
            } else if (trimmed.rfind("PlayerIndex:", 0) == 0) {
                pcc.PlayerIndex = static_cast<u8>(std::stoi(TrimActorStateLine(trimmed.substr(12))));
            } else if (trimmed.rfind("LookSensitivity:", 0) == 0) {
                pcc.LookSensitivity = std::stof(TrimActorStateLine(trimmed.substr(16)));
            } else if (trimmed.rfind("MinPitchDeg:", 0) == 0) {
                pcc.MinPitchDeg = std::stof(TrimActorStateLine(trimmed.substr(12)));
            } else if (trimmed.rfind("MaxPitchDeg:", 0) == 0) {
                pcc.MaxPitchDeg = std::stof(TrimActorStateLine(trimmed.substr(12)));
            } else if (trimmed.rfind("ConsumeInput:", 0) == 0) {
                pcc.ConsumeInput = ParseActorStateBool(TrimActorStateLine(trimmed.substr(13)));
            }
        } catch (...) {}
    }

    inline void ReadPrefabInstanceField(const std::string& trimmed, PrefabInstanceComponent& pic) {
        try {
            if (trimmed.rfind("SourceAssetPath:", 0) == 0) {
                pic.SourceAssetPath = TrimActorStateLine(trimmed.substr(16));
            } else if (trimmed.rfind("SourceUUID:", 0) == 0) {
                pic.SourceUUID = UUID(std::stoull(TrimActorStateLine(trimmed.substr(11))));
            } else if (trimmed.rfind("InstanceNodeUUID:", 0) == 0) {
                pic.InstanceNodeUUID = UUID(std::stoull(TrimActorStateLine(trimmed.substr(17))));
            } else if (trimmed.rfind("IsRoot:", 0) == 0) {
                pic.IsRoot = ParseActorStateBool(TrimActorStateLine(trimmed.substr(7)));
            }
        } catch (...) {}
    }

}
