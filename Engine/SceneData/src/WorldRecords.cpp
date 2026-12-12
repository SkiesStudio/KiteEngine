#include <Kite/WorldRecords.hpp>
#include <Kite/SceneComponentCodec.hpp>
#include <charconv>
#include <set>

namespace Kite {
bool WorldRecords::Parse(std::string_view text, std::string& error) {
    WorldRecords next;
    auto fail = [&](const char* reason) { error = reason; return false; };
    auto number = [](std::string_view in, uint64_t& out) {
        auto value = CodecYaml::Trim(in);
        auto end = value.data() + value.size();
        auto result = std::from_chars(value.data(), end, out);
        return result.ec == std::errc{} && result.ptr == end;
    };
    if (text.size() > (256ull << 20) || text.find('\0') != text.npos) return fail("Invalid world text");
    WorldRecord* record = nullptr;
    bool entities = false, hierarchy = false, haveParent = false;
    while (!text.empty()) {
        const auto eol = text.find('\n');
        auto line = text.substr(0, eol);
        text.remove_prefix(eol == text.npos ? text.size() : eol + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (!entities) {
            next.Header.append(line).push_back('\n');
            entities = line == "Entities:";
            continue;
        }
        if (line.starts_with("  - Entity:")) {
            uint64_t id = 0;
            if (!number(line.substr(11), id) || !id || next.Entities.contains(id))
                return fail("Invalid or duplicate world UUID");
            record = &next.Entities[id];
            hierarchy = haveParent = false;
        } else if (line.starts_with("    ") && !line.starts_with("     ")) {
            hierarchy = line == "    HierarchyComponent:";
        } else if (hierarchy && (line.starts_with("      Parent:") || line.starts_with("      ParentUUID:"))) {
            if (haveParent || !number(line.substr(line.find(':') + 1), record->Parent)) return fail("Invalid parent UUID");
            haveParent = true;
        } else if (!line.empty() && !line.starts_with("    ") && !line.starts_with('#')) {
            return fail("Malformed world record");
        }
        if (record) record->Text.append(line).push_back('\n');
        else if (!line.empty() && !line.starts_with('#')) return fail("Missing world entity");
    }
    if (!entities) return fail("Missing Entities section");
    std::set<uint64_t> resolved;
    for (const auto& [id, r] : next.Entities) {
        std::set<uint64_t> chain;
        for (auto cursor = id; cursor && !resolved.contains(cursor); cursor = next.Entities.at(cursor).Parent) {
            if (!next.Entities.contains(cursor)) return fail("Missing world parent");
            if (!chain.insert(cursor).second || chain.size() > 1024) return fail("Invalid world hierarchy");
        }
        resolved.insert(chain.begin(), chain.end());
    }
    *this = std::move(next);
    return true;
}

std::string WorldRecords::Write() const {
    std::string out = Header;
    for (auto& [id, r] : Entities) out += r.Text;
    return out;
}
}
