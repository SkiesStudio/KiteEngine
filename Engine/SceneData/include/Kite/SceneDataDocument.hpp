#pragma once
#include <Kite/Export.hpp>
#include <string>
namespace Kite {
    class SceneData;
    // CPU structural codec; concrete system sections remain passive authored text.
    class SceneDataDocument {
    public:
        KITE_API static bool Deserialize(const std::string& text, SceneData& scene);
        KITE_API static std::string Serialize(const SceneData& scene);
    };
}
