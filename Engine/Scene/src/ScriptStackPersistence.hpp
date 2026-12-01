#pragma once
#include <Kite/Components.hpp>
#include <Kite/ScriptComponents.hpp>
#include <Kite/ScriptRegistry.hpp>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ostream>
#include <string>
#include <vector>

namespace Kite {

    struct ScriptStackParserState {
        enum class FieldMap {
            None = 0,
            Float,
            Int,
            Bool,
            Vec3,
            String,
            Entity
        };

        FieldMap ActiveMap = FieldMap::None;

        void Reset() { ActiveMap = FieldMap::None; }
    };

    namespace detail {

        inline std::string TrimScriptText(const std::string& str) {
            size_t first = str.find_first_not_of(" \t\r\n");
            if (first == std::string::npos) return "";
            size_t last = str.find_last_not_of(" \t\r\n");
            return str.substr(first, (last - first + 1));
        }

        inline std::string EscapeScriptString(const std::string& value) {
            std::string out;
            out.reserve(value.size() + 2);
            out.push_back('"');
            for (char c : value) {
                switch (c) {
                case '\\': out += "\\\\"; break;
                case '"':  out += "\\\""; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:   out.push_back(c); break;
                }
            }
            out.push_back('"');
            return out;
        }

        inline std::string UnescapeScriptString(const std::string& rawAfterColon) {
            std::string trimmed = TrimScriptText(rawAfterColon);
            if (trimmed.size() >= 2 && trimmed.front() == '"' && trimmed.back() == '"') {
                std::string result;
                result.reserve(trimmed.size() - 2);
                for (size_t i = 1; i + 1 < trimmed.size(); ++i) {
                    if (trimmed[i] == '\\' && i + 2 < trimmed.size()) {
                        char next = trimmed[i + 1];
                        if (next == '\\' || next == '"') {
                            result.push_back(next);
                            ++i;
                            continue;
                        }
                        if (next == 'n') { result.push_back('\n'); ++i; continue; }
                        if (next == 'r') { result.push_back('\r'); ++i; continue; }
                        if (next == 't') { result.push_back('\t'); ++i; continue; }
                    }
                    result.push_back(trimmed[i]);
                }
                return result;
            }
            if (!rawAfterColon.empty() && rawAfterColon.front() == ' ') {
                return rawAfterColon.substr(1);
            }
            return rawAfterColon;
        }

        template<typename MapType, typename Fn>
        inline void ForEachSortedEntry(const MapType& map, Fn&& fn) {
            std::vector<typename MapType::const_iterator> entries;
            entries.reserve(map.size());
            for (auto it = map.begin(); it != map.end(); ++it) {
                entries.push_back(it);
            }
            std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
                return a->first < b->first;
            });
            for (const auto& it : entries) {
                fn(it->first, it->second);
            }
        }

    } // namespace detail

    inline void WriteScriptStackComponent(std::ostream& out, const ScriptStackComponent& stack) {
        out << "    ScriptStackComponent:\n";
        for (const auto& slot : stack.Slots) {
            out << "      - Slot: " << static_cast<u64>(slot.SlotID) << "\n";
            out << "        ScriptName: " << slot.ScriptName << "\n";
            out << "        Enabled: " << (slot.Enabled ? "true" : "false") << "\n";
            out << "        ExecutionOrder: " << slot.ExecutionOrder << "\n";

            if (!slot.FloatFields.empty()) {
                out << "        FloatFields:\n";
                detail::ForEachSortedEntry(slot.FloatFields, [&](const std::string& k, float v) {
                    out << "          " << k << ": " << v << "\n";
                });
            }
            if (!slot.IntFields.empty()) {
                out << "        IntFields:\n";
                detail::ForEachSortedEntry(slot.IntFields, [&](const std::string& k, int v) {
                    out << "          " << k << ": " << v << "\n";
                });
            }
            if (!slot.BoolFields.empty()) {
                out << "        BoolFields:\n";
                detail::ForEachSortedEntry(slot.BoolFields, [&](const std::string& k, bool v) {
                    out << "          " << k << ": " << (v ? "true" : "false") << "\n";
                });
            }
            if (!slot.Vec3Fields.empty()) {
                out << "        Vec3Fields:\n";
                detail::ForEachSortedEntry(slot.Vec3Fields, [&](const std::string& k, const glm::vec3& v) {
                    out << "          " << k << ": [ " << v.x << " , " << v.y << " , " << v.z << " ]\n";
                });
            }
            if (!slot.StringFields.empty()) {
                out << "        StringFields:\n";
                detail::ForEachSortedEntry(slot.StringFields, [&](const std::string& k, const std::string& v) {
                    out << "          " << k << ": " << detail::EscapeScriptString(v) << "\n";
                });
            }
            if (!slot.EntityFields.empty()) {
                out << "        EntityFields:\n";
                detail::ForEachSortedEntry(slot.EntityFields, [&](const std::string& k, UUID v) {
                    out << "          " << k << ": " << static_cast<u64>(v) << "\n";
                });
            }
        }
    }

    inline void ReadScriptStackComponentLine(const std::string& rawLine,
                                             const std::string& trimmed,
                                             std::vector<ScriptSlot>& slots,
                                             ScriptStackParserState& state) {
        if (trimmed.rfind("- Slot:", 0) == 0) {
            ScriptSlot slot;
            const std::string idStr = detail::TrimScriptText(trimmed.substr(7));
            if (!idStr.empty()) {
                try {
                    const u64 parsedId = std::stoull(idStr);
                    if (parsedId != 0) slot.SlotID = UUID(parsedId);
                } catch (...) {}
            }
            slots.push_back(std::move(slot));
            state.Reset();
            return;
        }

        if (slots.empty()) {
            // Defensive slot creation if a hand-authored fixture omits "- Slot:" before "ScriptName:"
            if (trimmed.rfind("ScriptName:", 0) == 0) {
                slots.emplace_back();
                state.Reset();
            } else {
                return;
            }
        }

        ScriptSlot& slot = slots.back();
        const size_t indent = rawLine.find_first_not_of(" \t");

        if (indent <= 8) {
            if (trimmed.rfind("ScriptName:", 0) == 0) {
                slot.ScriptName = detail::TrimScriptText(trimmed.substr(11));
                state.ActiveMap = ScriptStackParserState::FieldMap::None;
                return;
            }
            if (trimmed.rfind("Enabled:", 0) == 0) {
                slot.Enabled = (detail::TrimScriptText(trimmed.substr(8)) == "true");
                state.ActiveMap = ScriptStackParserState::FieldMap::None;
                return;
            }
            if (trimmed.rfind("ExecutionOrder:", 0) == 0) {
                try { slot.ExecutionOrder = std::stoi(detail::TrimScriptText(trimmed.substr(15))); } catch (...) {}
                state.ActiveMap = ScriptStackParserState::FieldMap::None;
                return;
            }
            if (trimmed == "FloatFields:")  { state.ActiveMap = ScriptStackParserState::FieldMap::Float;  return; }
            if (trimmed == "IntFields:")    { state.ActiveMap = ScriptStackParserState::FieldMap::Int;    return; }
            if (trimmed == "BoolFields:")   { state.ActiveMap = ScriptStackParserState::FieldMap::Bool;   return; }
            if (trimmed == "Vec3Fields:")   { state.ActiveMap = ScriptStackParserState::FieldMap::Vec3;   return; }
            if (trimmed == "StringFields:") { state.ActiveMap = ScriptStackParserState::FieldMap::String; return; }
            if (trimmed == "EntityFields:") { state.ActiveMap = ScriptStackParserState::FieldMap::Entity; return; }
        }

        const size_t rawColon = rawLine.find(':');
        if (rawColon == std::string::npos) return;
        const std::string key = detail::TrimScriptText(rawLine.substr(0, rawColon));
        if (key.empty()) return;
        const std::string rawAfterColon = rawLine.substr(rawColon + 1);
        const std::string valTrimmed = detail::TrimScriptText(rawAfterColon);

        switch (state.ActiveMap) {
        case ScriptStackParserState::FieldMap::Float:
            try { slot.FloatFields[key] = std::stof(valTrimmed); } catch (...) {}
            break;
        case ScriptStackParserState::FieldMap::Int:
            try { slot.IntFields[key] = std::stoi(valTrimmed); } catch (...) {}
            break;
        case ScriptStackParserState::FieldMap::Bool:
            slot.BoolFields[key] = (valTrimmed == "true");
            break;
        case ScriptStackParserState::FieldMap::Vec3: {
            float x = 0.0f, y = 0.0f, z = 0.0f;
            if (std::sscanf(valTrimmed.c_str(), "[ %f , %f , %f ]", &x, &y, &z) == 3 ||
                std::sscanf(valTrimmed.c_str(), "[%f,%f,%f]", &x, &y, &z) == 3) {
                slot.Vec3Fields[key] = glm::vec3(x, y, z);
            }
            break;
        }
        case ScriptStackParserState::FieldMap::String:
            slot.StringFields[key] = detail::UnescapeScriptString(rawAfterColon);
            break;
        case ScriptStackParserState::FieldMap::Entity:
            try { slot.EntityFields[key] = UUID(std::stoull(valTrimmed)); } catch (...) {}
            break;
        case ScriptStackParserState::FieldMap::None:
        default:
            break;
        }
    }

} // namespace Kite
