#include <Kite/WorldManifest.hpp>
#include <set>
#include <iomanip>
#include <sstream>

namespace Kite {
std::string WorldManifestCodec::Path(uint64_t world) {
    return "worlds/" + std::to_string(world) + "/manifest.kiteworld";
}

std::string WorldManifestCodec::CellPath(uint64_t world, WorldCellKey key) {
    return "worlds/" + std::to_string(world) + "/world_cells/" + std::to_string(key.Layer) +
        "/cell_" + std::to_string(key.Tile.X) + "_" + std::to_string(key.Tile.Z) + ".kitecell";
}

std::string WorldManifestCodec::Encode(const WorldManifest& manifest) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17) << "KWM2 " << manifest.Document.WorldUUID << ' ' << manifest.Revision
        << ' ' << manifest.Document.Streaming.CellSizeMeters << ' ' << manifest.Cells.size() << '\n';
    for (auto& cell : manifest.Cells) {
        out << cell.Key.Tile.X << ' ' << cell.Key.Tile.Z << ' ' << unsigned(cell.Key.Layer) << ' '
            << cell.Bytes << ' ' << cell.ExpandedBytes << ' ' << cell.ContentRevision << ' ' << cell.Hash.ToHex() << ' ' << std::quoted(cell.Path);
        for (int i = 0; i < 3; ++i) out << ' ' << cell.Min[i] << ' ' << cell.Max[i];
        out << ' ' << cell.Roots.size();
        for (auto id : cell.Roots) out << ' ' << id;
        out << ' ' << cell.Dependencies.size();
        for (auto& d : cell.Dependencies) out << ' ' << std::quoted(d.Path) << ' ' << d.Bytes << ' ' << d.Required;
        out << '\n';
    }
    auto body = out.str();
    return SHA256Hasher::ComputeString(body).ToHex() + "\n" + body;
}

bool WorldManifestCodec::Decode(std::string_view data, const WorldPartitionDocument& doc,
                                WorldManifest& out, std::string& error) {
    error = "Invalid world manifest";
    if (data.size() < 66 || data.size() > (64ull << 20) || data[64] != '\n' ||
        SHA256Hasher::ComputeString(data.substr(65)).ToHex() != data.substr(0,64)) return false;
    WorldManifest next;
    next.Document = doc;
    std::istringstream in{std::string(data.substr(65))};
    in.imbue(std::locale::classic());
    std::string magic;
    uint64_t world, count;
    double size;
    if (!(in >> magic >> world >> next.Revision >> size >> count) || magic != "KWM2" ||
        world != doc.WorldUUID || size != doc.Streaming.CellSizeMeters || !next.Revision ||
        count > 1000000 || count > data.size() / 64 || !doc.Validate()) return false;
    std::set<uint64_t> owners;
    std::set<WorldCellKey> cells;
    for (uint64_t i = 0; i < count; ++i) {
        WorldCellSpec cell;
        unsigned layer;
        std::string hash;
        if (!(in >> cell.Key.Tile.X >> cell.Key.Tile.Z >> layer >> cell.Bytes >> cell.ExpandedBytes >> cell.ContentRevision >>
              hash >> std::quoted(cell.Path)) || layer > 255 || layer == 1 || !doc.HasLayer(layer) ||
              !cell.ContentRevision || !cell.Bytes || cell.Bytes > (96ull << 20) || !cell.ExpandedBytes ||
              !SHA256Digest::FromHex(hash, cell.Hash) || cell.Hash.IsZero()) return false;
        cell.Key.Layer = uint8_t(layer);
        if (cell.Path != CellPath(world, cell.Key) || !cells.insert(cell.Key).second) return false;
        for (int axis = 0; axis < 3; ++axis)
            if (!(in >> cell.Min[axis] >> cell.Max[axis]) || !std::isfinite(cell.Min[axis]) ||
                !std::isfinite(cell.Max[axis]) || cell.Min[axis] > cell.Max[axis]) return false;
        size_t roots, dependencies;
        if (!(in >> roots) || !roots || roots > 65536) return false;
        for (size_t n = 0; n < roots; ++n) {
            uint64_t id;
            if (!(in >> id) || !id || !owners.insert(id).second) return false;
            cell.Roots.push_back(id);
        }
        if (!(in >> dependencies) || dependencies > 4096) return false;
        for (size_t n = 0; n < dependencies; ++n) {
            WorldDependency dep;
            if (!(in >> std::quoted(dep.Path) >> dep.Bytes >> dep.Required) || dep.Path.empty() ||
                dep.Path.size() > 4096 || dep.Path.find("..") != dep.Path.npos ||
                dep.Path.front() == '/' || dep.Path.find_first_of(":\\\n\r") != dep.Path.npos) return false;
            cell.Dependencies.push_back(std::move(dep));
        }
        next.Cells.push_back(std::move(cell));
    }
    in >> std::ws;
    if (!in.eof()) return false;
    out = std::move(next);
    error.clear();
    return true;
}
}
