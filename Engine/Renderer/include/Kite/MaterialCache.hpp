#pragma once
#include <Kite/Export.hpp>
#include <Kite/Types.hpp>
#include <Kite/UUID.hpp>
#include <Kite/Material.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <filesystem>
#include <memory>
#include <string>
#include <functional>

namespace Kite {

    class MaterialCache {
    public:
        using UUIDPathResolver = std::function<std::filesystem::path(UUID)>;
        KITE_API static void SetUUIDPathResolver(UUIDPathResolver resolver);

        using PathUUIDResolver = std::function<UUID(const std::filesystem::path&)>;
        KITE_API static void SetPathUUIDResolver(PathUUIDResolver resolver);

        // Material Cache
        KITE_API static std::shared_ptr<Material> GetMaterial(const std::filesystem::path& path);
        KITE_API static std::shared_ptr<Material> GetMaterial(UUID uuid);
        // Read already loaded authoring values without loading, texture creation or cache mutation.
        KITE_API static std::shared_ptr<const Material> FindLoadedMaterial(const std::filesystem::path& path);
        KITE_API static void ReloadMaterial(UUID uuid);
        KITE_API static void ReloadMaterial(const std::filesystem::path& path);
        KITE_API static void ClearMaterialCache();

        // Multi-Backend RHI Material Cache
        KITE_API static std::shared_ptr<RHI::RHIMaterial> GetRHIMaterial(const std::filesystem::path& path);
        KITE_API static std::shared_ptr<RHI::RHIMaterial> GetRHIMaterial(UUID uuid);
        KITE_API static void ClearRHIMaterialCache();

        // Master Flush
        KITE_API static void ClearAll();
    };

}

