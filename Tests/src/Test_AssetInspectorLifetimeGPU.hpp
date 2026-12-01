#pragma once

#include <string>

namespace Kite {
    class ImGuiLayer;

    // Standalone permanent hardware regression for AssetThumbnailManager &
    // AssetInspector::ClearTexturePreview descriptor/texture retirement on D3D12.
    bool VerifyAssetInspectorTextureLifetimeD3D12(const std::string& redTexturePath,
                                                  const std::string& greenTexturePath,
                                                  ImGuiLayer* existingUi = nullptr);
} // namespace Kite
