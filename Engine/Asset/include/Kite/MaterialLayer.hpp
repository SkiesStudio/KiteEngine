#pragma once
#include <Kite/Export.hpp>

#include <Kite/MaterialFunction.hpp>
#include <Kite/MaterialGraph.hpp>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct MaterialLayerDocument {
        uint64_t Identity = 0;
        uint32_t Version = 1;
        std::string Name = "NewMaterialLayer";
        std::string Category = "Surface";
        std::vector<MaterialGraphParameter> Parameters;
        std::vector<MaterialGraphNode> Nodes;
        std::vector<MaterialGraphConnection> Connections;
    };

    struct MaterialLayerBlendDocument {
        uint64_t Identity = 0;
        uint32_t Version = 1;
        std::string Name = "NewMaterialLayerBlend";
        std::string Category = "Blend";
        std::string BlendMode = "Linear"; // "Linear" or "HeightLerp"
        bool BlendNormalsRNM = true;
        std::vector<MaterialGraphParameter> Parameters;
        std::vector<MaterialGraphNode> Nodes;
        std::vector<MaterialGraphConnection> Connections;
    };

    struct MaterialLayerStackEntry {
        uint64_t LayerID = 0; // Stable per-entry identity independent of stack order
        std::string Label;
        bool Enabled = true;
        std::string LayerAssetPath;
        std::string BlendAssetPath;
        std::string MaskTexturePath;
        std::string MaskChannel = "R"; // "R", "G", "B", or "A"
        std::map<std::string, MaterialValue> LayerScalarOverrides;
        std::map<std::string, std::string> LayerTextureOverrides;
        std::map<std::string, bool> LayerStaticSwitchOverrides;
        std::map<std::string, MaterialValue> BlendScalarOverrides;
        std::map<std::string, std::string> BlendTextureOverrides;

        bool operator==(const MaterialLayerStackEntry&) const = default;
    };

    struct MaterialLayerStackBudget {
        uint32_t MaxLayers = 8u;
        uint32_t MaxTextureSlots = 8u;
        uint32_t MaxStaticSwitches = 6u;
    };

    struct MaterialLayerCompileOptions {
        uint64_t OutputIdentity = 1ull;
        std::string OutputName = "LayeredMaterial";
        std::string ShadingModel = "DefaultLit";
        std::string SurfaceType = "Opaque";
        std::string CullMode = "Back";
        bool DepthWrite = true;
        bool ScopeSingleLayerParameters = true;
        MaterialLayerStackBudget Budget{};
    };

    struct MaterialLayerLowerResult {
        MaterialGraphDocument Document;
        bool SingleLayerFastPath = false;
        std::string StackPermutationKey;
        std::vector<std::string> DependencyPaths;
        std::map<std::string, MaterialValue> EffectiveScalarOverrides;
        std::map<std::string, std::string> EffectiveTextureOverrides;
        std::map<std::string, bool> EffectiveStaticSwitchOverrides;
    };

    using MaterialLayerLookupFn = std::function<bool(
        std::string_view layerPath,
        MaterialLayerDocument& outDoc,
        MaterialGraphDiagnostic* outError)>;

    using MaterialLayerBlendLookupFn = std::function<bool(
        std::string_view blendPath,
        MaterialLayerBlendDocument& outDoc,
        MaterialGraphDiagnostic* outError)>;

    KITE_API std::string MakeScopedLayerParam(uint64_t layerID, std::string_view paramName);
    KITE_API std::string MakeScopedBlendParam(uint64_t layerID, std::string_view paramName);
    KITE_API bool ParseScopedLayerParam(std::string_view scopedName,
                                        bool& outIsBlend,
                                        uint64_t& outLayerID,
                                        std::string_view& outLocalParam);

    class MaterialLayerCodec {
    public:
        KITE_API static MaterialLayerDocument Create(std::string name, std::string category = "Surface");
        KITE_API static std::string Serialize(const MaterialLayerDocument& doc);
        KITE_API static bool Parse(std::string_view source,
                                   MaterialLayerDocument& outDoc,
                                   MaterialGraphDiagnostic* outError = nullptr);
        KITE_API static bool Load(const std::filesystem::path& filepath,
                                  MaterialLayerDocument& outDoc,
                                  MaterialGraphDiagnostic* outError = nullptr);
        KITE_API static bool Save(const std::filesystem::path& filepath,
                                  const MaterialLayerDocument& doc,
                                  std::string* outError = nullptr);
    };

    class MaterialLayerBlendCodec {
    public:
        KITE_API static MaterialLayerBlendDocument Create(std::string name,
                                                          std::string blendMode = "Linear",
                                                          bool blendNormalsRNM = true);
        KITE_API static std::string Serialize(const MaterialLayerBlendDocument& doc);
        KITE_API static bool Parse(std::string_view source,
                                   MaterialLayerBlendDocument& outDoc,
                                   MaterialGraphDiagnostic* outError = nullptr);
        KITE_API static bool Load(const std::filesystem::path& filepath,
                                  MaterialLayerBlendDocument& outDoc,
                                  MaterialGraphDiagnostic* outError = nullptr);
        KITE_API static bool Save(const std::filesystem::path& filepath,
                                  const MaterialLayerBlendDocument& doc,
                                  std::string* outError = nullptr);
    };

    class MaterialLayerRegistry {
    public:
        static constexpr std::string_view kBuiltinLayerPrefix = "builtin://layers/";
        static constexpr std::string_view kBuiltinBlendPrefix = "builtin://blends/";

        KITE_API static bool IsBuiltinLayerPath(std::string_view path);
        KITE_API static bool IsBuiltinBlendPath(std::string_view path);
        KITE_API static const MaterialLayerDocument* FindBuiltinLayer(std::string_view path);
        KITE_API static const MaterialLayerBlendDocument* FindBuiltinBlend(std::string_view path);
        KITE_API static std::vector<std::string> ListBuiltinLayerPaths();
        KITE_API static std::vector<std::string> ListBuiltinBlendPaths();

        KITE_API static bool DefaultLayerLookup(std::string_view layerPath,
                                                MaterialLayerDocument& outDoc,
                                                MaterialGraphDiagnostic* outError = nullptr);
        KITE_API static bool DefaultBlendLookup(std::string_view blendPath,
                                                MaterialLayerBlendDocument& outDoc,
                                                MaterialGraphDiagnostic* outError = nullptr);
    };

    class MaterialLayerStackCompiler {
    public:
        KITE_API static bool LowerStack(
            const std::vector<MaterialLayerStackEntry>& stack,
            const MaterialLayerCompileOptions& options,
            MaterialLayerLowerResult& outResult,
            MaterialGraphDiagnostic* outError = nullptr,
            const MaterialLayerLookupFn& layerLookup = {},
            const MaterialLayerBlendLookupFn& blendLookup = {},
            const MaterialFunctionLookupFn& functionLookup = {},
            const MaterialNodeRegistry& nodeRegistry = MaterialNodeRegistry::Builtins());
    };

} // namespace Kite
