#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

class EditorLayer;

namespace Kite {
    class Layer;
    namespace RHI { class RHITexture; }
    bool WriteEditorPngRGBA8(
        const std::filesystem::path& path,
        uint32_t width,
        uint32_t height,
        const std::vector<uint8_t>& rgba8);
    bool CaptureEditorTextureRGBA8(
        RHI::RHITexture* texture,
        uint32_t& outW,
        uint32_t& outH,
        std::vector<uint8_t>& outRgba8,
        std::string& outStats);
    std::shared_ptr<Layer> CreateEditorVisualCaptureLayer(
        std::shared_ptr<EditorLayer> editor,
        const std::filesystem::path& planPath,
        bool& completed);
}
