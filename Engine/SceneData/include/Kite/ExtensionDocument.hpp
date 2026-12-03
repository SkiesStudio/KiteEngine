#pragma once
#include <Kite/Export.hpp>
#include <cstdint>
#include <ostream>
#include <string>
#include <vector>
namespace Kite {
struct ExtensionDocument {
    std::string TypeId;
    std::uint32_t Schema = 0;
    bool Required = false;
    bool EntityReferences = false;
    std::string Payload;
};
bool IsExtensionDocument(const std::string& section);
KITE_API bool ParseExtensionDocument(const std::string& section, const std::vector<std::string>& lines, ExtensionDocument& document);
KITE_API void WriteExtensionDocument(std::ostream& output, const ExtensionDocument& document);
}
