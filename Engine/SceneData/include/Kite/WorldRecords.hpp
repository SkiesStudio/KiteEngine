#pragma once
#include <Kite/WorldCell.hpp>
#include <map>

namespace Kite {
    // Keep the original component blocks, including unregistered plugin data.
    struct WorldRecord {
        uint64_t Parent = 0;
        std::string Text;
    };
    struct WorldRecords {
        std::string Header;
        std::map<uint64_t, WorldRecord> Entities;
        KITE_API bool Parse(std::string_view text, std::string& error);
        KITE_API std::string Write() const;
    };
}
