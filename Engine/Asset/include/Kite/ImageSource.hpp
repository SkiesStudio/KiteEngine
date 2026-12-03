#pragma once
#include <Kite/Export.hpp>
#include <Kite/DecodedImage.hpp>
namespace Kite {
    // CPU-only authored-reference resolution. The Renderer consumes ImageSourceData
    // without acquiring a dependency on Asset, a window or a GPU device.
    KITE_API ImageSourceData LoadImageSource(const std::filesystem::path& path, const ImageDecodeOptions& options = {});
}
