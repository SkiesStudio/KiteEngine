#include "WorldStreamInternal.hpp"
#include <Kite/Scene.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <fstream>
#include <sstream>

namespace Kite {
namespace {
constexpr size_t MaxSave = 64ull << 20;

bool ReadSave(const std::filesystem::path& path, std::string& body) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in || in.tellg() < 66 || in.tellg() > std::streamoff(MaxSave)) return false;
    std::string bytes(size_t(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(bytes.data(), std::streamsize(bytes.size())) || bytes[64] != '\n') return false;
    body = bytes.substr(65);
    return SHA256Hasher::ComputeString(body).ToHex() == bytes.substr(0, 64);
}
}

uint64_t WorldStream::SaveGeneration() const { return m->SaveSerial; }

bool WorldStream::Impl::Capture(WorldCellKey key, const Slot& slot, std::string& error) {
    bool needed = false;
    for (auto& group : slot.Groups) needed |= group.Persistent && !group.Handles.empty();
    if (!needed) return true;
    WorldRecords snapshot;
    if (!snapshot.Parse(SceneSerializer(Owner).SerializeToString(), error)) return false;
    auto next = Journal;
    for (auto& group : slot.Groups) if (group.Persistent) {
        for (auto [id, handle] : group.Handles) {
            WorldRecord record;
            if (Owner->FindEntityHandleByUUID(UUID(id)) == handle) {
                if (!snapshot.Entities.contains(id)) { error = "Missing required entity codec"; return false; }
                record = snapshot.Entities.at(id);
            }
            next[id] = {key, std::move(record)};
        }
    }
    uint64_t bytes = 0;
    for (auto& [id, delta] : next) {
        bytes += 96 + delta.Record.Text.size();
        if (bytes >= MaxSave) { error = "World journal is full"; return false; }
    }
    Journal.swap(next);
    return true;
}

bool WorldStream::Impl::Overlay(WorldCellKey key, Slot& slot) {
    if (Journal.empty()) return true;
    auto& records = slot.Records;
    for (auto& [id, delta] : Journal) {
        if (delta.Cell == key && !delta.Record.Text.empty()) records.Entities[id] = delta.Record;
        else records.Entities.erase(id);
    }
    slot.Status.Count = records.Entities.size();
    std::string error;
    return records.Parse(records.Write(), error);
}

bool WorldStream::Transfer(uint64_t entity, WorldCellKey destination) {
    auto source = m->Owners.find(entity);
    if (source == m->Owners.end() || !Ready(source->second, false) || !Ready(destination)) return false;
    auto key = source->second;
    if (key == destination) return true;
    auto& src = m->Slots.at(key);
    auto& dst = m->Slots.at(destination);
    for (auto it = src.Groups.begin(); it != src.Groups.end(); ++it) {
        if (!it->Handles.contains(entity)) continue;
        if (!it->Persistent || !m->Owner->CanMutate()) return false;
        std::string error;
        if (!m->Capture(key, src, error)) return false;
        dst.Groups.reserve(dst.Groups.size() + 1);
        for (auto id : it->Ids) {
            m->Journal.at(id).Cell = destination;
            m->Owners.at(id) = destination;
        }
        const auto n = it->Ids.size();
        dst.Groups.push_back(std::move(*it));
        src.Groups.erase(it);
        --src.Published;
        ++dst.Published;
        src.Status.Count -= n;
        src.Status.Prepared -= n;
        dst.Status.Count += n;
        dst.Status.Prepared += n;
        return true;
    }
    return false;
}

bool WorldStream::Save(const std::filesystem::path& file, std::string& error, const std::function<bool()>& cancelled) {
    if (!IsOpen() || !m->Owner || !m->Owner->CanMutate() || file.empty()) {
        error = "Save requires a live scene at a mutation boundary";
        return false;
    }
    for (auto& [key, slot] : m->Slots) {
        if (slot.Status.State == WorldState::Activating) { error = "Activation is incomplete"; return false; }
        if (slot.Status.State == WorldState::Resident && !m->Capture(key, slot, error)) return false;
    }
    const auto& world = m->Plan.Manifest();
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "KWS1 " << world.Document.WorldUUID << ' ' << world.Revision << ' ' << m->SaveSerial + 1 << '\n';
    out << m->Plan.Layers().size() << '\n';
    for (auto& [id, layer] : m->Plan.Layers()) out << unsigned(id) << ' ' << layer.Enabled << '\n';
    out << m->Journal.size() << '\n';
    for (auto& [id, delta] : m->Journal) {
        const auto key = delta.Cell;
        out << id << ' ' << key.Tile.X << ' ' << key.Tile.Z << ' ' << unsigned(key.Layer)
            << ' ' << delta.Record.Text.size() << '\n' << delta.Record.Text;
    }
    const auto body = out.str();
    if (body.size() + 65 > MaxSave) { error = "Save exceeds budget"; return false; }
    std::error_code ec;
    if (std::filesystem::exists(file, ec)) {
        std::string previous, magic;
        uint64_t id, revision, generation;
        if (!ReadSave(file, previous) || !(std::istringstream(previous) >> magic >> id >> revision >> generation) ||
            magic != "KWS1" || id != world.Document.WorldUUID || revision != world.Revision || generation != m->SaveSerial) {
            error = "Save generation conflict";
            return false;
        }
    } else if (ec) { error = ec.message(); return false; }
    if (cancelled && cancelled()) { error = "Save cancelled"; return false; }
    if (!FileSystem::WriteTextFileAtomically(file, SHA256Hasher::ComputeString(body).ToHex() + "\n" + body, &error))
        return false;
    ++m->SaveSerial;
    return true;
}

bool WorldStream::Restore(const std::filesystem::path& file, std::string& error) {
    error = "Invalid world save";
    std::string body, magic;
    if (!IsOpen() || !m->Slots.empty() || !ReadSave(file, body)) return false;
    std::istringstream in(body);
    in.imbue(std::locale::classic());
    uint64_t world, revision, serial, count;
    if (!(in >> magic >> world >> revision >> serial) || magic != "KWS1" || !serial ||
        world != m->Plan.Manifest().Document.WorldUUID || revision != m->Plan.Manifest().Revision) {
        error = "Incompatible save schema, world or revision";
        return false;
    }
    if (!(in >> count) || count != m->Plan.Layers().size()) return false;
    std::map<uint8_t, bool> layers;
    for (uint64_t i = 0; i < count; ++i) {
        unsigned layer;
        bool enabled;
        if (!(in >> layer >> enabled) || layer > 255 || !layers.emplace(uint8_t(layer), enabled).second) return false;
    }
    if (!(in >> count) || count > 1000000) return false;
    std::map<uint64_t, Impl::Delta> journal;
    std::map<WorldCellKey, std::string> parts;
    for (uint64_t i = 0; i < count; ++i) {
        unsigned layer;
        WorldCellKey key;
        uint64_t id, size;
        if (!(in >> id >> key.Tile.X >> key.Tile.Z >> layer >> size) || !id || layer > 255 ||
            size > body.size() || in.get() != '\n' || journal.contains(id)) return false;
        key.Layer = uint8_t(layer);
        if (!m->Plan.Find(key)) return false;
        std::string text(size_t(size), '\0');
        if (size && (!in.read(text.data(), std::streamsize(size)) ||
            !text.starts_with("  - Entity: " + std::to_string(id) + "\n"))) return false;
        parts[key] += text;
        journal[id].Cell = key;
    }
    in >> std::ws;
    if (!in.eof()) return false;
    for (auto& [key, text] : parts) {
        WorldRecords records;
        if (!records.Parse("Entities:\n" + text, error)) return false;
        for (auto& [id, record] : records.Entities) {
            if (!journal.contains(id) || journal.at(id).Cell != key) return false;
            journal.at(id).Record = std::move(record);
        }
    }
    if (!m->Plan.SetLayers(layers)) return false;
    m->Journal.swap(journal);
    m->SaveSerial = serial;
    error.clear();
    return true;
}
}
