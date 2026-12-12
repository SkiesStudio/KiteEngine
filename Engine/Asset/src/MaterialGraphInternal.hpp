#pragma once
#include <Kite/MaterialGraph.hpp>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

namespace Kite::MaterialGraphInternal {
    inline size_t Width(MaterialValueType type) {
        switch (type) {
            case MaterialValueType::Float: return 1;
            case MaterialValueType::Float2: return 2;
            case MaterialValueType::Float3: return 3;
            case MaterialValueType::Float4: return 4;
            case MaterialValueType::MaterialAttributes: return 0;
        }
        return 0;
    }

    inline std::string HLSLTypeName(MaterialValueType type) {
        if (type == MaterialValueType::MaterialAttributes) {
            return "KiteMaterialAttributes";
        }
        const auto width = Width(type);
        if (!width) return {};
        return width == 1 ? "float" : "float" + std::to_string(width);
    }

    inline std::string FormatHLSLLiteral(const MaterialValue& value) {
        if (value.Type == MaterialValueType::MaterialAttributes) {
            return value.Components.empty() ? std::string("KiteDefaultMaterialAttributes()") : std::string{};
        }
        const auto typeName = HLSLTypeName(value.Type);
        if (typeName.empty() || value.Components.size() != Width(value.Type)) return {};
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::scientific << std::setprecision(std::numeric_limits<float>::max_digits10);
        out << typeName << '(';
        for (size_t i = 0; i < value.Components.size(); ++i) {
            if (i) out << ", ";
            out << (value.Components[i] == 0 ? 0.0f : value.Components[i]);
        }
        return out.str() + ')';
    }

    inline std::string FormatHLSLScalarBroadcast(MaterialValueType type, float scalar) {
        if (type == MaterialValueType::MaterialAttributes) {
            return "KiteDefaultMaterialAttributes()";
        }
        const auto width = Width(type);
        return FormatHLSLLiteral(MaterialValue{type, std::vector<float>(width, scalar)});
    }

    inline bool ValidValue(const MaterialValue& value) {
        if (value.Type == MaterialValueType::MaterialAttributes) {
            return value.Components.empty();
        }
        return Width(value.Type) != 0 && value.Components.size() == Width(value.Type) &&
            std::all_of(value.Components.begin(), value.Components.end(), [](float v){return std::isfinite(v);});
    }

    inline bool ValidPinType(MaterialValueType type) {
        return type == MaterialValueType::Float || type == MaterialValueType::Float2 ||
               type == MaterialValueType::Float3 || type == MaterialValueType::Float4 ||
               type == MaterialValueType::MaterialAttributes;
    }

    inline bool CanonicalAssetPath(const std::string& path) {
        if (path.empty() || path.find_first_of("\\:") != std::string::npos || path.front() == '/') return false;
        if (std::any_of(path.begin(), path.end(), [](unsigned char c){return c < 32;})) return false;
        std::string_view rest(path);
        while (true) {
            const auto slash = rest.find('/'); const auto part = rest.substr(0, slash);
            if (part.empty() || part == "." || part == "..") return false;
            if (slash == std::string_view::npos) return true;
            rest.remove_prefix(slash+1);
        }
    }
}

namespace Kite {
    struct MaterialHLSLNodeContext;
    struct MaterialHLSLNodeEmission;
    bool EmitTerrainVirtualSplatBlendHLSL(
        const MaterialHLSLNodeContext& context,
        MaterialHLSLNodeEmission& output,
        MaterialGraphDiagnostic& error);
}
