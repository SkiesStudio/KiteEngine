#pragma once
#include <Axle/UI/UIDocument.hpp>
#include <Axle/UI/UIDocumentDef.hpp>
#include <filesystem>
#include <string>
#include <string_view>

namespace Axle {

    class UIParser {
    public:
        static bool ParseDefinition(std::string_view source,
                                    UIDocumentDef& outDocument,
                                    UIValidationDiagnostic* outError = nullptr);
        static bool ParseFileDefinition(const std::filesystem::path& filepath,
                                        UIDocumentDef& outDocument,
                                        UIValidationDiagnostic* outError = nullptr);

        static std::string SerializeDefinition(const UIDocumentDef& document);
        static bool SaveDefinition(const std::filesystem::path& filepath,
                                   const UIDocumentDef& document,
                                   UIValidationDiagnostic* outError = nullptr,
                                   uint64_t requestedUUID = 0);

        static bool ParseSource(std::string_view source, UIDocument& outDocument, std::string* outError = nullptr);
        static bool ParseFile(const std::string& filepath, UIDocument& outDocument, std::string* outError = nullptr);

        static std::string SerializeDocument(const UIDocument& document);
        static bool SaveFile(const std::string& filepath, const UIDocument& document, std::string* outError = nullptr);
    };

} // namespace Axle
