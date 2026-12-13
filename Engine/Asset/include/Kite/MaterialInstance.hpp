#pragma once
#include <Kite/Export.hpp>

#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialLayer.hpp>
#include <Kite/UUID.hpp>

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct MaterialInstanceDocument {
        uint64_t Identity = 0;
        std::string Name = "NewMaterialInstance";
        UUID ParentMaterialUUID = 0;
        std::string ParentMaterialPath;
        std::map<std::string, MaterialValue> ScalarOverrides;
        std::map<std::string, std::string> TextureOverrides;
        std::map<std::string, bool> StaticSwitchOverrides;
        std::optional<std::string> SurfaceTypeOverride;
        std::optional<std::string> CullModeOverride;
        std::optional<bool> DepthWriteOverride;
        std::vector<MaterialLayerStackEntry> LayerStack;

        bool operator==(const MaterialInstanceDocument&) const = default;
    };

    struct MaterialInstanceLoadedAsset {
        enum class Kind : uint8_t { Missing = 0, Graph, Instance, Invalid };
        Kind AssetKind = Kind::Missing;
        std::string CanonicalPath;
        uint64_t IdentityUUID = 0;
        MaterialGraphDocument Graph;
        MaterialInstanceDocument Instance;
        std::string ErrorMessage;
    };

    using MaterialInstanceLookupFn = std::function<MaterialInstanceLoadedAsset(
        std::string_view assetPath,
        UUID assetUUID)>;

    struct ResolvedMaterialInstance {
        std::string InstancePath;
        std::string RootMasterPath;
        uint64_t RootMasterUUID = 0;
        std::vector<std::string> ParentChainPaths; // Leaf-to-root order
        MaterialGraphDocument EffectiveMasterGraph;
        std::map<std::string, MaterialValue> EffectiveScalarOverrides;
        std::map<std::string, std::string> EffectiveTextureOverrides;
        std::map<std::string, bool> EffectiveStaticSwitchOverrides;
        std::string PermutationKey; // Canonical sorted key (empty when matching master defaults)
        uint64_t TextureOverrideKey = 0;
        bool HasLayerStack = false;
        std::vector<MaterialLayerStackEntry> EffectiveLayerStack;
        std::string LayerStackKey;
        bool SingleLayerFastPath = false;
        std::vector<std::string> DependencyPaths;
        std::vector<MaterialGraphDiagnostic> Warnings;
    };

    class MaterialInstanceCodec {
    public:
        KITE_API static MaterialInstanceDocument Create(std::string name,
                                                        std::string parentPath = {},
                                                        UUID parentUUID = 0);

        KITE_API static std::string Serialize(const MaterialInstanceDocument& doc);

        KITE_API static bool Parse(std::string_view source,
                                   MaterialInstanceDocument& outDoc,
                                   MaterialGraphDiagnostic* outError = nullptr);

        KITE_API static bool Load(const std::filesystem::path& filepath,
                                  MaterialInstanceDocument& outDoc,
                                  MaterialGraphDiagnostic* outError = nullptr);

        KITE_API static bool Save(const std::filesystem::path& filepath,
                                  const MaterialInstanceDocument& doc,
                                  std::string* outError = nullptr);
    };

    class MaterialInstanceResolver {
    public:
        static constexpr size_t MaxInheritanceDepth = 16u;

        KITE_API static std::string ComputePermutationKey(
            const MaterialGraphDocument& baseMaster,
            const std::map<std::string, bool>& staticSwitchOverrides);

        KITE_API static uint64_t ComputeTextureOverrideKey(
            const std::map<std::string, std::string>& textureOverrides);

        KITE_API static std::string ComputeStaticVariantKey(
            const ResolvedMaterialInstance& resolved,
            std::string_view backendTag);

        KITE_API static bool Resolve(
            const MaterialInstanceDocument& leafInstance,
            std::string_view leafPath,
            const MaterialInstanceLookupFn& lookupFn,
            ResolvedMaterialInstance& outResolved,
            MaterialGraphDiagnostic* outError = nullptr);

        KITE_API static bool ResolveFromPath(
            const std::filesystem::path& instancePath,
            ResolvedMaterialInstance& outResolved,
            MaterialGraphDiagnostic* outError = nullptr);

        KITE_API static MaterialInstanceLoadedAsset DefaultFileLookup(
            std::string_view assetPath,
            UUID assetUUID);
    };

} // namespace Kite
