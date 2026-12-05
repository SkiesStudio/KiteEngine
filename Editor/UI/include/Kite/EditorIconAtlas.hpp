#pragma once

#include <Kite/GuiTextureLease.hpp>
#include <imgui.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Kite {

    class ImGuiLayer;
    namespace RHI { class RHITexture; }

    /**
     * @brief Canonical identifiers for all 61 curated 24x24 core editor SVG icons
     *        stored in Editor/Resources/Icons/svg/.
     */
    enum class EditorIconId : uint16_t {
        // Viewport Tools (7)
        Select = 0,
        Move,
        Rotate,
        Scale,
        Transform,
        Space,
        Layout,

        // Scene Components & Visibility (14)
        SkyLight,
        PointLight,
        SpotLight,
        Controller,
        Script,
        Camera,
        Mesh,
        BoxCollider,
        SphereCollider,
        Trigger,
        Joint,
        Entity,
        Visible,
        Hidden,

        // Transport (4)
        Play,
        Pause,
        Stop,
        StepForward,

        // Additional Viewport & Tools (6)
        RectTool,
        Snap,
        Grid,
        Globe,
        ResetView,
        Sparkles,

        // Additional Scene Components & Assets (11)
        DirectionalLight,
        AreaLight,
        Audio,
        VFX,
        Decal,
        Material,
        Animation,
        UICanvas,
        Prefab,
        ReflectionProbe,
        RigidBody,

        // Asset Preview Primitives (5)
        MeshSphere,
        MeshCube,
        MeshPlane,
        LightKey,
        LightFill,

        // Chrome, Content Browser & Console (14)
        Save,
        Plus,
        Compile,
        Search,
        Folder,
        FolderOpen,
        Settings,
        Plugins,
        Info,
        Warning,
        Error,
        Undo,
        Lock,
        Unlock,

        Count
    };

    /**
     * @brief Pure-CPU packed RGBA8 white-mask atlas rasterized from SVG via nanosvg.
     *        Usable directly in headless/unit tests without an active GPU context.
     */
    struct EditorIconCpuAtlas {
        static constexpr std::array<uint32_t, 4> kLogicalBuckets = { 14u, 16u, 18u, 24u };

        uint32_t Width = 0;
        uint32_t Height = 0;
        float DpiScale = 1.0f;
        std::vector<uint8_t> Pixels; // RGBA8 white-mask (RGB=255, A=nanosvg alpha)

        struct GlyphEntry {
            ImVec2 UV0{ 0.0f, 0.0f };
            ImVec2 UV1{ 0.0f, 0.0f };
            uint32_t PixelSize = 0;
            bool Valid = false;
        };

        // Indexed as Buckets[bucketIndex][static_cast<size_t>(EditorIconId)]
        std::array<std::vector<GlyphEntry>, kLogicalBuckets.size()> Buckets;
    };

    const char* GetEditorIconFilename(EditorIconId id);
    ImVec4 GetEditorIconSemanticColor(EditorIconId id);
    EditorIconId ResolveComponentEditorIcon(std::string_view componentName);
    EditorIconId ResolveEditorIconByName(std::string_view iconName);

    /**
     * @brief Runtime DPI-aware SVG icon atlas manager backed by nanosvg and ImGuiLayer GuiTextureLease.
     */
    class EditorIconAtlas {
    public:
        static EditorIconAtlas& Get();

        static std::filesystem::path ResolveSvgDirectory();
        static bool BuildCpuAtlas(float dpiScale,
                                  const std::filesystem::path& svgDirectory,
                                  EditorIconCpuAtlas& outAtlas);
        static bool RasterizeSingleSvgCpu(std::string_view svgContent,
                                          uint32_t pixelSize,
                                          std::vector<uint8_t>& outRgbaPixels);

        bool Initialize(ImGuiLayer* layer, float dpiScale = 1.0f);
        bool RebuildForDpi(float dpiScale);
        void Shutdown();

        bool RegisterDynamicIconSvg(std::string_view iconName, std::string_view svgContent);
        void UnregisterDynamicIcon(std::string_view iconName);
        void ClearDynamicIcons();
        bool HasDynamicIcon(std::string_view iconName) const;

        bool IsReady() const;
        float GetDpiScale() const { return m_CpuAtlas.DpiScale; }

        bool Draw(ImDrawList* dl,
                  ImVec2 pos,
                  float logicalSize,
                  EditorIconId id,
                  ImU32 tint = 0xFFFFFFFFu) const;

        bool DrawCentered(ImDrawList* dl,
                          ImVec2 center,
                          float logicalSize,
                          EditorIconId id,
                          ImU32 tint = 0xFFFFFFFFu) const;

        bool DrawByName(ImDrawList* dl,
                        ImVec2 pos,
                        float logicalSize,
                        std::string_view iconName,
                        ImU32 tint = 0xFFFFFFFFu) const;

        bool DrawCenteredByName(ImDrawList* dl,
                                ImVec2 center,
                                float logicalSize,
                                std::string_view iconName,
                                ImU32 tint = 0xFFFFFFFFu) const;

    private:
        struct DynamicGlyph {
            std::string SvgContent;
            std::vector<uint8_t> Pixels;
            uint32_t PixelSize = 48u;
            uint64_t Revision = 0;
            std::shared_ptr<RHI::RHITexture> Texture;
            GuiTextureLease Lease;
        };

        EditorIconAtlas() = default;
        bool UploadCurrentAtlas();
        bool UploadDynamicGlyph(const std::string& iconName, DynamicGlyph& glyph);

        ImGuiLayer* m_Layer = nullptr;
        EditorIconCpuAtlas m_CpuAtlas;
        std::shared_ptr<RHI::RHITexture> m_Texture;
        GuiTextureLease m_TextureLease;
        std::unordered_map<std::string, DynamicGlyph> m_DynamicIcons;
        uint64_t m_AtlasRevision = 0;
    };

} // namespace Kite
