#pragma once

#include <Kite/Export.hpp>
#include <Kite/WorldPartition.hpp>

#include <array>
#include <iosfwd>
#include <string_view>
#include <vector>

namespace Kite {
    class SceneData;

    // These IDs are serialized. They are unrelated to the 32 visibility-mask layers.
    enum class BuiltinWorldLayer : uint8_t {
        DefaultStreaming = 0, AlwaysLoaded = 1, SmallProps = 2, Landmarks = 3
    };
    enum class WorldSavePolicy : uint8_t { ResetOnUnload, Persistent };

    struct WorldPartitionLayerDefinition {
        uint8_t Id = 0;
        std::string Name;
        bool Enabled = true;
        int32_t Priority = 0;
        double RadiusScale = 1.0;
        uint8_t MinimumQuality = 0;
        WorldSavePolicy SavePolicy = WorldSavePolicy::ResetOnUnload;

        bool operator==(const WorldPartitionLayerDefinition&) const = default;
    };

    // Optional authoring data, shared by the headless cooker and the runtime scene codec.
    // Legacy scenes have no document and acquire no identity on load or serialization.
    struct WorldPartitionDocument {
        static constexpr uint32_t Version = 1;
        static constexpr std::array<std::string_view, 4> BuiltinNames{
            "DefaultStreaming", "AlwaysLoaded", "SmallProps", "Landmarks"
        };

        uint64_t WorldUUID = 0;
        WorldPartitionConfig Streaming;
        std::vector<WorldPartitionLayerDefinition> Layers;

        KITE_API bool HasLayer(uint32_t id) const;
        KITE_API bool Validate(std::string* error = nullptr) const;
        KITE_API bool Apply(SceneData& scene, std::string* error = nullptr) const;
        KITE_API static const WorldPartitionDocument* Get(const SceneData& scene);

        // Validate the header before clearing the destination. Entity decoding follows
        // in the caller, which may use passive sections or full runtime codecs.
        KITE_API static bool BeginLoad(SceneData& scene, std::string_view text, std::string* error = nullptr);
        KITE_API static void WriteHeader(const SceneData& scene, std::ostream& out);
    };
}
