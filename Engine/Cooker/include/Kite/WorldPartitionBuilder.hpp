#pragma once
#include <Kite/WorldManifest.hpp>
#include <functional>
#include <map>

namespace Kite {
    struct WorldBuild {
        WorldManifest Manifest;
        std::string Root;
        std::map<std::string, std::vector<uint8_t>> Files;
    };

    struct WorldPartitionBuilder {
        static bool Build(std::string_view text, WorldBuild& result, std::string& error,
                          const std::function<bool(std::string_view)>& pluginAvailable = {});
    };
}
