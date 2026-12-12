#pragma once
#include <Kite/Export.hpp>

#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialInstance.hpp>
#include <glm/glm.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct LegacyMaterialConversionInput {
        glm::vec4 AlbedoColor{ 1.0f, 1.0f, 1.0f, 1.0f };
        float Roughness = 0.5f;
        float Metallic = 0.0f;
        glm::vec3 EmissionColor{ 0.0f, 0.0f, 0.0f };
        float EmissionIntensity = 0.0f;
        std::string AlbedoMapPath;
        std::string NormalMapPath;
        bool UseAlbedoMap = false;
        bool UseNormalMap = false;
        float ClearcoatStrength = 0.0f;
        float ClearcoatRoughness = 0.04f;
        bool SubsurfaceEnabled = false;
        glm::vec3 SubsurfaceColor{ 1.0f, 0.8f, 0.7f };
        float SubsurfaceRadius = 0.0f;
        bool RefractionEnabled = false;
        float RefractionStrength = 0.0f;
        float RefractionIOR = 1.5f;
        float Opacity = 1.0f;
        std::string SurfaceType = "Opaque";
        std::string CullMode = "Back";
        bool DepthWrite = true;
    };

    class BuiltinMasterMaterials {
    public:
        static constexpr const char* kBuiltinPrefix = "builtin://materials/";
        static constexpr const char* kStandardPBR = "builtin://materials/M_StandardPBR";
        static constexpr const char* kClearcoat = "builtin://materials/M_Clearcoat";
        static constexpr const char* kSubsurface = "builtin://materials/M_Subsurface";
        static constexpr const char* kGlassRefraction = "builtin://materials/M_GlassRefraction";
        static constexpr const char* kFoliage = "builtin://materials/M_Foliage";
        static constexpr const char* kDecal = "builtin://materials/M_Decal";
        // Internal terrain master graph bound when Terrain layers use authored textures without a custom MaterialPath.
        // Intentionally outside kBuiltinPrefix / ListBuiltinPaths() so user master-material catalogs stay unchanged.
        static constexpr const char* kTerrainSplat = "builtin://terrain/M_TerrainSplat";

        KITE_API static bool IsBuiltinPath(std::string_view path);
        KITE_API static const MaterialGraphDocument* FindBuiltin(std::string_view path);
        KITE_API static std::vector<std::string> ListBuiltinPaths();

        KITE_API static bool MigrateLegacyMaterialToInstance(
            const std::string& instanceName,
            const LegacyMaterialConversionInput& legacy,
            MaterialInstanceDocument& outInstance);

        KITE_API static bool VerifyLegacyMaterialMigrationParity(
            const LegacyMaterialConversionInput& legacy,
            const MaterialInstanceDocument& migratedInstance,
            std::string* outDiagnostic = nullptr);
    };

} // namespace Kite
