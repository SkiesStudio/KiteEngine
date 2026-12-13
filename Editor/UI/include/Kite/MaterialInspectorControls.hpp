#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Kite {
    struct MaterialComponent;
    struct SceneRenderSettings;
    class MaterialInspectorControls {
    public:
        using GenerateHeightFromNormalFn = bool (*)(
            const std::filesystem::path& normalPath,
            const std::filesystem::path& optionalOrmPath,
            const std::filesystem::path& outHeightPath,
            std::string& outError);

        static void SetGenerateHeightFromNormalHook(GenerateHeightFromNormalFn fn);

        bool Draw(MaterialComponent& material, const SceneRenderSettings* activeViewSettings = nullptr);
        static std::vector<std::filesystem::path> FindTextures(const std::filesystem::path& root);
        bool TextureSlot(const char* id, std::string& path, bool& enabled,
                         const std::function<void(const std::string&)>& assign, bool showEnabled = true);

    private:
        struct CachedSlotPath {
            std::filesystem::path ResolvedPath;
            std::string Filename;
        };
        char m_Search[128]{};
        std::vector<std::filesystem::path> m_Textures;
        std::unordered_map<std::string, CachedSlotPath> m_SlotPathCache;
        std::string m_Error;
    };
}
