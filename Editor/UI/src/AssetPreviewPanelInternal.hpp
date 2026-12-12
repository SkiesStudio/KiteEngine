#pragma once

#include <Kite/AssetPreviewPanel.hpp>

#include <string>
#include <utility>
#include <vector>

namespace Kite::AssetPreviewInternal {

    struct PreviewTextureSpec {
        std::string Path;
        bool ColorSRGB = false;
    };

    bool UsesRefractionPreview(const MaterialComponent& material);
    std::pair<std::vector<PreviewTextureSpec>, std::string> CollectPreviewTextures(const MaterialComponent& mat);
    MaterialComponent StripPreviewTextureMaps(MaterialComponent mat);

} // namespace Kite::AssetPreviewInternal
