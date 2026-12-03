#pragma once
#include <Kite/Export.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace Kite::RHI {

    struct LoadedShaderSource {
        std::string Source;
        std::string VirtualPath;
        std::filesystem::path ResolvedPath;
        std::vector<std::string> IncludeDirs;
        std::vector<std::filesystem::path> TransitiveDependencies;
        bool FromPackage = false;
    };

    /**
     * @brief Virtual shader filesystem & include-dependency tracker across Editor/Cooker/Shipping.
     *
     * Loads raw un-expanded HLSL from Engine/Resources/Shaders (or an explicit root) during
     * Editor/Dev/Cooking and from "shaders/<name>" via Data.kitepak in strict package mode,
     * tracking transitive .hlsli dependencies for Editor live shader hot-reload.
     */
    class RHIShaderLibrary {
    public:
        using ReloadCallback = std::function<void(const std::vector<std::string>&)>;

        KITE_API static RHIShaderLibrary& Get();

        RHIShaderLibrary(const RHIShaderLibrary&) = delete;
        RHIShaderLibrary& operator=(const RHIShaderLibrary&) = delete;

        KITE_API void SetShaderRootDirectory(const std::filesystem::path& dir);
        KITE_API std::filesystem::path GetShaderRootDirectory() const;
        KITE_API std::filesystem::path ResolveShaderPath(std::string_view shaderName) const;
        KITE_API std::vector<std::string> GetIncludeDirectories() const;

        KITE_API bool LoadShader(std::string_view shaderName,
                                 LoadedShaderSource& outSource,
                                 std::string* outError = nullptr);

        KITE_API std::string LoadShaderSource(std::string_view shaderName,
                                              std::string* outResolvedPath = nullptr);

        KITE_API uint64_t RegisterReloadCallback(ReloadCallback callback);
        KITE_API void UnregisterReloadCallback(uint64_t handle);

        KITE_API std::vector<std::string> ReloadModifiedShaders();
        KITE_API void Clear();

    private:
        RHIShaderLibrary() = default;
        ~RHIShaderLibrary() = default;
    };

} // namespace Kite::RHI
