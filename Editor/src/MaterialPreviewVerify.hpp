#pragma once

#include <Kite/MaterialPreviewEnvironment.hpp>

#include <filesystem>
#include <memory>
#include <optional>

namespace Kite {
    class Layer;

    std::shared_ptr<Layer> CreateMaterialPreviewVerifyLayer(
        const std::filesystem::path& assetPath,
        const std::filesystem::path& outputPngPath,
        std::optional<bool> tessOverride,
        MaterialPreviewPreset preset,
        bool& completed, const std::string& expectedGeometry = {}, bool measuredGrass = false, float groundElevation = 0.f);
} // namespace Kite
