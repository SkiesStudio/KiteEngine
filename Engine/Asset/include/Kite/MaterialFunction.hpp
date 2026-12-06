#pragma once
#include <Kite/Export.hpp>

#include <Kite/MaterialGraph.hpp>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    struct MaterialFunctionInputDef {
        std::string Name;
        MaterialValueType Type = MaterialValueType::Float;
        std::optional<MaterialValue> Default;
        bool operator==(const MaterialFunctionInputDef&) const = default;
    };

    struct MaterialFunctionOutputDef {
        std::string Name;
        MaterialValueType Type = MaterialValueType::Float;
        bool operator==(const MaterialFunctionOutputDef&) const = default;
    };

    struct MaterialFunctionDocument {
        uint64_t Identity = 0;
        std::string Name = "NewMaterialFunction";
        std::string Category = "Custom";
        std::vector<MaterialGraphParameter> Parameters;
        std::vector<MaterialFunctionInputDef> Inputs;
        std::vector<MaterialFunctionOutputDef> Outputs;
        std::vector<MaterialGraphNode> Nodes;
        std::vector<MaterialGraphConnection> Connections;

        bool operator==(const MaterialFunctionDocument&) const = default;
    };

    using MaterialFunctionLookupFn = std::function<bool(
        std::string_view functionPath,
        MaterialFunctionDocument& outDoc,
        MaterialGraphDiagnostic* outError)>;

    class MaterialFunctionCodec {
    public:
        KITE_API static MaterialFunctionDocument Create(std::string name, std::string category = "Custom");

        KITE_API static std::string Serialize(const MaterialFunctionDocument& doc);

        KITE_API static bool Parse(std::string_view source,
                                   MaterialFunctionDocument& outDoc,
                                   MaterialGraphDiagnostic* outError = nullptr);

        KITE_API static bool Load(const std::filesystem::path& filepath,
                                  MaterialFunctionDocument& outDoc,
                                  MaterialGraphDiagnostic* outError = nullptr);

        KITE_API static bool Save(const std::filesystem::path& filepath,
                                  const MaterialFunctionDocument& doc,
                                  std::string* outError = nullptr);
    };

    class MaterialFunctionRegistry {
    public:
        static constexpr const char* kBuiltinPrefix = "builtin://functions/";

        KITE_API static bool IsBuiltinPath(std::string_view path);
        KITE_API static const MaterialFunctionDocument* FindBuiltin(std::string_view path);
        KITE_API static std::vector<std::string> ListBuiltinPaths();
        KITE_API static bool DefaultLookup(std::string_view functionPath,
                                           MaterialFunctionDocument& outDoc,
                                           MaterialGraphDiagnostic* outError = nullptr);
    };

    class MaterialGraphFunctionInliner {
    public:
        static constexpr size_t MaxCallDepth = 8u;

        KITE_API static bool ExpandDocument(
            const MaterialGraphDocument& sourceDoc,
            MaterialGraphDocument& outExpanded,
            std::vector<std::string>& outReferencedFunctions,
            const MaterialFunctionLookupFn& lookupFn = {},
            MaterialGraphDiagnostic* outError = nullptr);
    };

} // namespace Kite
