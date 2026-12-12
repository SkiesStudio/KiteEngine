#include <Kite/WorldPartitionBuilder.hpp>
#include <Kite/WorldCellContainer.hpp>
#include <Kite/WorldRecords.hpp>
#include <Kite/SceneData.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/Entity.hpp>
#include <Kite/ExtensionDocument.hpp>
#include <Kite/BuiltinMesh.hpp>
#include "WorldProxyBuilder.hpp"
#include <charconv>
#include <iomanip>
#include <algorithm>
#include <set>
#include <sstream>

namespace Kite {
namespace {
struct Member {
    glm::dvec3 Position{};
    uint32_t Layer = 0;
    bool Always = false;
    std::set<std::string> Dependencies;
};
struct Batch {
    WorldRecords Records;
    WorldCellSpec Spec;
    std::set<std::string> Paths;
};

bool Number(std::string_view text, uint64_t& id) {
    auto end = text.data() + text.size();
    auto r = std::from_chars(text.data(), end, id);
    return r.ec == std::errc{} && r.ptr == end;
}

bool RootSection(std::string_view name) {
    return name == "CameraComponent" || name == "WorldStreamingSourceComponent" ||
        name == "DirectionalLightComponent" || name == "SkyboxComponent" ||
        name == "PlayerControllerComponent" || name == "NavMeshVolumeComponent" ||
        name == "CharacterControllerComponent" || name == "ScriptStackComponent" ||
        name == "UICanvasComponent" || name == "SkeletalMeshComponent";
}
}

bool WorldPartitionBuilder::Build(std::string_view input, WorldBuild& result, std::string& error,
                                  const std::function<bool(std::string_view)>& pluginAvailable, DerivedCacheStore* cache) {
    auto fail = [&](std::string why) { error = std::move(why); return false; };
    WorldRecords source;
    if (!source.Parse(input, error)) return false;
    SceneData data;
    data.SetPassiveOnlyDocument(true);
    if (!SceneDataDocument::Deserialize(source.Write(), data)) return fail("Invalid authored world");
    auto* doc = WorldPartitionDocument::Get(data);
    if (!doc || !doc->Streaming.Enabled || !doc->Validate()) return fail("World partition disabled");
    WorldBuild next;
    next.Manifest.Document = *doc;
    auto digest = SHA256Hasher::ComputeString("KWM2\n" + source.Write());
    for (int i = 0; i < 8; ++i) next.Manifest.Revision = next.Manifest.Revision * 256 + digest.Bytes[i];
    if (!next.Manifest.Revision) next.Manifest.Revision = 1;
    std::map<uint64_t, Member> members;
    std::map<uint64_t, uint64_t> parent;
    for (auto& [id, record] : source.Entities) parent[id] = id;
    auto find = [&](uint64_t id) {
        while (id != parent.at(id)) {
            parent.at(id) = parent.at(parent.at(id));
            id = parent.at(id);
        }
        return id;
    };
    auto join = [&](uint64_t a, uint64_t b) {
        const auto left = find(a), right = find(b);
        parent.at(std::max(left, right)) = std::min(left, right);
    };
    for (auto& [id, record] : source.Entities) {
        if (record.Parent) join(id, record.Parent);
        auto entity = data.GetEntityByUUID(UUID(id));
        if (!entity || !entity.HasComponent<TransformComponent>()) return fail("Missing world transform");
        auto& member = members[id];
        member.Position = entity.GetComponent<TransformComponent>().GetWorldTranslationD();
        if (!std::isfinite(glm::length(member.Position))) return fail("Invalid world position");
        const auto* sections = data.GetPassiveSections(entity);
        if (!sections) continue;
        for (auto& section : *sections) {
            auto& name = section.SectionName;
            member.Always |= RootSection(name);
            if (name.starts_with("KitePlugin_")) {
                ExtensionDocument ext;
                if (!ParseExtensionDocument(name, section.Lines, ext)) return fail("Invalid plugin on " + std::to_string(id));
                if (ext.Required && (!pluginAvailable || !pluginAvailable(ext.TypeId)))
                    return fail("Missing required plugin " + ext.TypeId);
                if (ext.EntityReferences && ext.Required) return fail("Opaque required references on " + ext.TypeId);
                member.Always |= ext.Required;
            }
            bool nodeMap = false;
            for (auto& line : section.Lines) {
                std::string key, value;
                if (!CodecYaml::TrySplitKeyValue(line, key, value)) continue;
                if (name == "PrefabInstanceComponent" && line.find_first_not_of(' ') == 6)
                    nodeMap = key == "NodeEntityUUIDMap";
                if (nodeMap && key == "Entity") {
                    uint64_t target;
                    if (!Number(value, target) || !target) return fail("Invalid prefab member");
                    if (parent.contains(target)) join(id, target);
                    else member.Always = true; // Delta instances expand from their source prefab.
                } else if (key == "WorldPartitionLayer") {
                    uint64_t layer;
                    if (!Number(value, layer) || layer > 255 || !doc->HasLayer(uint32_t(layer)))
                        return fail("Unknown world layer on " + std::to_string(id));
                    if (layer && member.Layer && layer != member.Layer) return fail("Conflicting entity layers");
                    if (layer) member.Layer = uint32_t(layer);
                } else if (key == "ConnectedEntityUUID" || key == "PossessedPawnUUID" ||
                           key == "HardTargetUUID" || key == "RootEntityUUID") {
                    uint64_t other;
                    if (!Number(value, other) || (other && !parent.contains(other)))
                        return fail("Missing " + key + " on " + std::to_string(id));
                    if (other) {
                        join(id, other);
                        // Multi-root hard links require registration as a single unit.
                        member.Always = true;
                    }
                } else if (key == "IsDeltaInstance" && (value == "true" || value == "1")) {
                    member.Always = true;
                } else if ((key.ends_with("Path") || key == "Asset") && !value.empty()) {
                    auto path = value;
                    if (value.starts_with('"') && !(std::istringstream(value) >> std::quoted(path)))
                        return fail("Invalid quoted dependency path");
                    if (!path.empty() && !ParseBuiltinMesh(path)) member.Dependencies.insert(path);
                }
            }
        }
    }
    std::map<uint64_t, std::vector<uint64_t>> connected;
    for (auto& [id, member] : members) connected[find(id)].push_back(id);
    WorldRecords root;
    root.Header = source.Header;
    std::map<WorldCellKey, Batch> batches;
    double size = doc->Streaming.CellSizeMeters;
    for (auto& [first, ids] : connected) {
        uint64_t anchor = 0;
        uint32_t layer = 0;
        bool always = false;
        glm::dvec3 lo = members.at(first).Position, hi = lo;
        for (auto id : ids) {
            const auto& m = members.at(id);
            if (m.Layer && layer && m.Layer != layer) return fail("Conflicting group layers on " + std::to_string(first));
            if (m.Layer) layer = m.Layer;
            if (!anchor && !source.Entities.at(id).Parent) anchor = id;
            always |= m.Always || layer == 1;
            lo = glm::min(lo, m.Position);
            hi = glm::max(hi, m.Position);
        }
        if (!anchor) return fail("No root for group");
        for (auto axis : {0, 2})
            if (std::floor(lo[axis] / size) < INT32_MIN || std::floor(hi[axis] / size) > INT32_MAX)
                return fail("World tile out of range");
        const auto span = glm::floor(hi / size) - glm::floor(lo / size) + 1.0;
        if (always || ids.size() > 128 || span.x * span.z > 4096) {
            for (auto id : ids) root.Entities.emplace(id, source.Entities.at(id));
            continue;
        }
        auto point = members.at(anchor).Position;
        WorldCellKey key{{int32_t(std::floor(point.x / size)), int32_t(std::floor(point.z / size))}, uint8_t(layer)};
        auto& batch = batches[key];
        auto& c = batch.Spec;
        c.Key = key;
        c.Min = c.Roots.empty() ? lo : glm::min(c.Min, lo);
        c.Max = c.Roots.empty() ? hi : glm::max(c.Max, hi);
        c.Roots.push_back(anchor);
        batch.Records.Header = source.Header;
        for (auto id : ids) {
            batch.Records.Entities.emplace(id, source.Entities.at(id));
            auto& paths = members.at(id).Dependencies;
            batch.Paths.insert(paths.begin(), paths.end());
        }
    }
    next.Root = root.Write();
    for (auto& [key, batch] : batches) {
        auto& c = batch.Spec;
        LiveWorldCell cell;
        cell.World = doc->WorldUUID;
        cell.Layer = key.Layer;
        for (int i = 0; i < 3; ++i) { cell.Min[i] = c.Min[i]; cell.Max[i] = c.Max[i]; }
        cell.Payload.TileX = key.Tile.X;
        cell.Payload.TileZ = key.Tile.Z;
        cell.Payload.CellSizeMeters = size;
        cell.Payload.SceneDeltaText = batch.Records.Write();
        cell.Source = SHA256Hasher::ComputeString(cell.Payload.SceneDeltaText);
        for (int i = 0; i < 8; ++i) c.ContentRevision = c.ContentRevision * 256 + cell.Source.Bytes[i];
        if (!c.ContentRevision) c.ContentRevision = 1;
        cell.Revision = c.ContentRevision;
        std::sort(c.Roots.begin(), c.Roots.end());
        cell.Roots = c.Roots;
        for (auto& path : batch.Paths) c.Dependencies.push_back({path, 0, true});
        if (!BuildWorldProxy(data, batch.Records, c, cell, next, cache, error)) return false;
        for (auto& dep : c.Dependencies) cell.Dependencies.push_back(dep.Path);
        c.Path = WorldManifestCodec::CellPath(doc->WorldUUID, key);
        auto& bytes = next.Files[c.Path];
        if (!WorldCellContainer::Encode(cell, bytes, error)) return false;
        c.Hash = SHA256Hasher::Compute(bytes);
        c.Bytes = bytes.size();
        c.ExpandedBytes = c.Bytes + 2 * cell.Payload.SceneDeltaText.size() + batch.Records.Entities.size() * 2048;
        next.Manifest.Cells.push_back(std::move(c));
    }
    auto manifest = WorldManifestCodec::Encode(next.Manifest);
    WorldManifest decoded;
    if (!WorldManifestCodec::Decode(manifest, *doc, decoded, error)) return false;
    next.Files[WorldManifestCodec::Path(doc->WorldUUID)].assign(manifest.begin(), manifest.end());
    result = std::move(next);
    return true;
}
}
