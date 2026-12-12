#include <Kite/WorldPartitionDocument.hpp>

#include <Kite/SceneComponentCodec.hpp>
#include <Kite/SceneData.hpp>

#include <algorithm>
#include <bitset>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <unordered_set>

namespace Kite {
namespace {
    bool Fail(std::string* error, std::string message) {
        if (error) *error = std::move(message);
        return false;
    }

    template<typename T>
    bool Number(std::string_view text, T& value) {
        if (text.empty()) return false;
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, value);
        return parsed.ec == std::errc{} && parsed.ptr == end;
    }

    bool ReadString(std::string_view text, std::string& value) {
        value = CodecYaml::UnescapeQuotedString(text);
        return !text.empty() && (text.front() != '"' || CodecYaml::EscapeQuotedString(value) == text);
    }

    bool ReadSetting(WorldPartitionDocument& doc, std::string_view key, const std::string& value) {
        auto& config = doc.Streaming;
        if (key == "Version") return value == std::to_string(WorldPartitionDocument::Version);
        if (key == "WorldUUID") return Number(value, doc.WorldUUID);
        if (key == "Enabled") return CodecYaml::ParseBool(value, config.Enabled);
        if (key == "CellSizeMeters") return Number(value, config.CellSizeMeters);
        if (key == "StreamInRadiusMeters") return Number(value, config.StreamInRadiusMeters);
        if (key == "StreamOutRadiusMeters") return Number(value, config.StreamOutRadiusMeters);
        if (key == "MaxConcurrentLoads") return Number(value, config.MaxConcurrentLoads);
        if (key == "MaxActivationsPerTick") return Number(value, config.MaxActivationsPerTick);
        if (key == "RamBudgetBytes") return Number(value, config.RamBudgetBytes);
        if (key == "CellDirectory") return ReadString(value, config.CellDirectory);
        return false;
    }

    bool ReadLayerField(WorldPartitionLayerDefinition& layer, std::string_view key, const std::string& value) {
        if (key == "Name") return ReadString(value, layer.Name);
        if (key == "Enabled") return CodecYaml::ParseBool(value, layer.Enabled);
        if (key == "Priority") return Number(value, layer.Priority);
        if (key == "RadiusScale") return Number(value, layer.RadiusScale);
        if (key == "MinimumQuality") return Number(value, layer.MinimumQuality);
        if (key == "SavePolicy") {
            if (value == "Persistent") layer.SavePolicy = WorldSavePolicy::Persistent;
            else if (value == "ResetOnUnload") layer.SavePolicy = WorldSavePolicy::ResetOnUnload;
            else return false;
            return true;
        }
        return false;
    }

    bool ReadHeader(std::string_view text, WorldPartitionDocument& doc, bool& found, std::string* error) {
        bool inHeader = false;
        bool inLayers = false;
        std::unordered_set<std::string> fields, layerFields;
        while (!text.empty()) {
            const auto next = text.find('\n');
            const auto line = text.substr(0, next);
            text.remove_prefix(next == std::string_view::npos ? text.size() : next + 1);
            const auto trimmed = CodecYaml::Trim(line);
            if (trimmed.empty() || trimmed.starts_with('#')) continue;
            const auto indent = line.find_first_not_of(' ');
            if (indent == 0) {
                if (trimmed.starts_with("Entities:")) {
                    if (!found) return true;
                    if (!fields.contains("Version")) return Fail(error, "Missing WorldPartition version");
                    return doc.Validate(error);
                }
                inHeader = CodecYaml::Trim(line.substr(0, line.find(':'))) == "WorldPartition";
                if (!inHeader) continue;
                if (found || trimmed != "WorldPartition:") return Fail(error, "Invalid or duplicate WorldPartition header");
                found = true;
                continue;
            }
            if (!inHeader) continue;

            std::string key, value;
            if (!CodecYaml::TrySplitKeyValue(line, key, value)) return Fail(error, "Malformed WorldPartition field");
            if (indent == 2) {
                if (!fields.insert(key).second) return Fail(error, "Duplicate WorldPartition field " + key);
                inLayers = key == "Layers";
                if (inLayers ? !value.empty() : !ReadSetting(doc, key, value))
                    return Fail(error, "Invalid WorldPartition field " + key);
            } else if (inLayers && indent == 4 && key == "- Id") {
                uint8_t id = 0;
                if (doc.Layers.size() >= 256 - doc.BuiltinNames.size() || !Number(value, id))
                    return Fail(error, "Invalid WorldPartition layer ID");
                layerFields.clear();
                doc.Layers.emplace_back().Id = id;
            } else if (inLayers && indent == 6 && !doc.Layers.empty()) {
                if (!layerFields.insert(key).second || !ReadLayerField(doc.Layers.back(), key, value))
                    return Fail(error, "Invalid or duplicate WorldPartition layer field " + key);
            } else {
                return Fail(error, "Unexpected WorldPartition field " + key);
            }
        }
        // Legacy runtime fragments can start directly with an entity.
        return !found || Fail(error, "Expected Entities after WorldPartition");
    }
}

    bool WorldPartitionDocument::HasLayer(uint32_t id) const {
        return id < BuiltinNames.size() || std::any_of(Layers.begin(), Layers.end(),
            [id](const auto& layer) { return layer.Id == id; });
    }

    bool WorldPartitionDocument::Validate(std::string* error) const {
        if (error) error->clear();
        if (!WorldUUID) return Fail(error, "WorldPartition requires a nonzero WorldUUID");
        // Reject settings the M43 streamer would silently clamp.
        if (!std::isfinite(Streaming.CellSizeMeters) || Streaming.CellSizeMeters < 16.0)
            return Fail(error, "WorldPartition cell size must be at least 16 m");
        if (!std::isfinite(Streaming.StreamInRadiusMeters) ||
            Streaming.StreamInRadiusMeters < 0.5 * Streaming.CellSizeMeters ||
            !std::isfinite(Streaming.StreamOutRadiusMeters) ||
            Streaming.StreamOutRadiusMeters <= Streaming.StreamInRadiusMeters ||
            !std::isfinite(Streaming.StreamOutRadiusMeters * Streaming.StreamOutRadiusMeters))
            return Fail(error, "Invalid WorldPartition stream-in or stream-out radius");
        if (!Streaming.MaxConcurrentLoads || !Streaming.MaxActivationsPerTick || !Streaming.RamBudgetBytes)
            return Fail(error, "WorldPartition load, activation and memory budgets must be positive");

        const auto& dir = Streaming.CellDirectory;
        const auto segments = "/" + dir + "/";
        if (dir.find_first_of(":\\\r\n") != std::string::npos || dir.find('\0') != std::string::npos ||
            segments.find("//") != std::string::npos || segments.find("/../") != std::string::npos ||
            segments.find("/./") != std::string::npos)
            return Fail(error, "WorldPartition CellDirectory must be a relative VFS directory");

        std::bitset<256> used;
        std::unordered_set<std::string_view> names(BuiltinNames.begin(), BuiltinNames.end());
        for (const auto& layer : Layers) {
            if (layer.Id < BuiltinNames.size() || used.test(layer.Id))
                return Fail(error, "Duplicate or reserved WorldPartition layer ID " + std::to_string(layer.Id));
            used.set(layer.Id);
            if (layer.Name.empty() || layer.Name.find_first_of("\r\n\t") != std::string::npos ||
                layer.Name.find('\0') != std::string::npos || CodecYaml::Trim(layer.Name) != layer.Name ||
                !names.insert(layer.Name).second)
                return Fail(error, "Invalid or duplicate WorldPartition layer name");
            const auto scaledRadius = layer.RadiusScale * Streaming.StreamOutRadiusMeters;
            if (scaledRadius <= 0.0 || !std::isfinite(scaledRadius * scaledRadius))
                return Fail(error, "Invalid WorldPartition layer RadiusScale");
            if (layer.SavePolicy != WorldSavePolicy::Persistent && layer.SavePolicy != WorldSavePolicy::ResetOnUnload)
                return Fail(error, "Invalid WorldPartition layer SavePolicy");
        }
        return true;
    }

    const WorldPartitionDocument* WorldPartitionDocument::Get(const SceneData& scene) {
        return scene.GetRegistry().ctx().find<WorldPartitionDocument>();
    }

    bool WorldPartitionDocument::Apply(SceneData& scene, std::string* error) const {
        if (!scene.CanMutate()) return Fail(error, "Cannot change WorldPartition during scene iteration");
        if (!Validate(error)) return false;
        scene.GetRegistry().ctx().insert_or_assign(WorldPartitionDocument(*this));
        return true;
    }

    bool WorldPartitionDocument::BeginLoad(SceneData& scene, std::string_view text, std::string* error) {
        if (error) error->clear();
        if (!scene.CanMutate()) return Fail(error, "Cannot load WorldPartition during scene iteration");
        WorldPartitionDocument doc;
        bool found = false;
        if (!ReadHeader(text, doc, found, error)) return false;
        scene.Clear();
        if (found) scene.GetRegistry().ctx().insert_or_assign(std::move(doc));
        return true;
    }

    void WorldPartitionDocument::WriteHeader(const SceneData& scene, std::ostream& out) {
        const auto* doc = Get(scene);
        if (!doc) return;
        const auto& config = doc->Streaming;
        // SceneSerializer uses fixed precision for entity properties. Keep world
        // distances lossless and never change the caller's formatting state.
        std::ostringstream header;
        header.imbue(std::locale::classic());
        header << std::boolalpha << std::setprecision(std::numeric_limits<double>::max_digits10)
               << "WorldPartition:\n"
               << "  Version: " << Version << '\n'
               << "  WorldUUID: " << doc->WorldUUID << '\n'
               << "  Enabled: " << config.Enabled << '\n'
               << "  CellSizeMeters: " << config.CellSizeMeters << '\n'
               << "  StreamInRadiusMeters: " << config.StreamInRadiusMeters << '\n'
               << "  StreamOutRadiusMeters: " << config.StreamOutRadiusMeters << '\n'
               << "  MaxConcurrentLoads: " << config.MaxConcurrentLoads << '\n'
               << "  MaxActivationsPerTick: " << config.MaxActivationsPerTick << '\n'
               << "  RamBudgetBytes: " << config.RamBudgetBytes << '\n'
               << "  CellDirectory: " << CodecYaml::EscapeQuotedString(config.CellDirectory) << '\n';
        if (!doc->Layers.empty()) header << "  Layers:\n";
        for (const auto& layer : doc->Layers) {
            header << "    - Id: " << unsigned(layer.Id) << '\n'
                   << "      Name: " << CodecYaml::EscapeQuotedString(layer.Name) << '\n'
                   << "      Enabled: " << layer.Enabled << '\n'
                   << "      Priority: " << layer.Priority << '\n'
                   << "      RadiusScale: " << layer.RadiusScale << '\n'
                   << "      MinimumQuality: " << unsigned(layer.MinimumQuality) << '\n'
                   << "      SavePolicy: " << (layer.SavePolicy == WorldSavePolicy::Persistent ? "Persistent" : "ResetOnUnload") << '\n';
        }
        out << header.str();
    }
}
