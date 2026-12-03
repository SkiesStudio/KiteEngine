#pragma once
#include <Kite/Export.hpp>
#include <Kite/Plugin.hpp>
#include <map>

namespace Kite::Plugin {

// The sidecar and the binary form one immutable artifact. Every consumer uses
// this parser; presence of a DLL or a subset of receipt fields is insufficient.
struct ArtifactIdentity {
    std::string PluginId;
    std::string ModuleName;
    ModuleKind Kind = ModuleKind::Runtime;
    ProductKind Product = ProductKind::Editor;
    std::string Configuration;
    std::string SdkFingerprint;
    std::string ToolchainFingerprint;
    std::string Fingerprint;
    std::string BinaryHash;
    std::filesystem::path SourceRoot;
};

KITE_API std::string HashArtifactFile(const std::filesystem::path& path, std::string& error);
KITE_API std::string PathUtf8(const std::filesystem::path& path);
KITE_API bool ReadArtifactReceipt(const std::filesystem::path& path, ArtifactIdentity& identity, std::string& error);
bool WriteArtifactReceipt(const ArtifactIdentity& identity, const std::filesystem::path& binary,
                          const std::filesystem::path& receipt, std::string& error);
KITE_API bool ValidateArtifact(const ArtifactIdentity& expected, const std::filesystem::path& binary,
                      const std::filesystem::path& receipt, std::string& error);

} // namespace Kite::Plugin
