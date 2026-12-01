#pragma once

#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEffectSerializer.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    class VFXAssetCodec {
    public:
        static constexpr uint32_t CURRENT_SCHEMA_VERSION = 3;

        // Serializes a SchemaVersion 3 ParticleEffectDefinition to AssetDSL text (with canonical *Ref keys).
        static std::string Serialize(const ParticleEffectDefinition& effect);

        // Deserializes SchemaVersion 3 AssetDSL text into outEffect (transactional).
        static bool Deserialize(std::string_view dslText,
                                ParticleEffectDefinition& outEffect,
                                std::vector<VFXDiagnostic>* outDiagnostics = nullptr);

        // Atomic AF-01 identified save: preserves existing UUID unless forceNewUUID is true (Save As).
        static bool SaveToFile(const std::string& filePath,
                               const ParticleEffectDefinition& effect,
                               uint64_t* outIdentityUUID = nullptr,
                               std::vector<VFXDiagnostic>* outDiagnostics = nullptr,
                               bool forceNewUUID = false);

        // VFS-backed load (loose disk and mounted .kitepak archives).
        static bool LoadFromFile(const std::string& filePath,
                                 ParticleEffectDefinition& outEffect,
                                 uint64_t* outIdentityUUID = nullptr,
                                 std::vector<VFXDiagnostic>* outDiagnostics = nullptr,
                                 bool requireIdentity = false);

        // Enumerates deduplicated RequiredForRuntime vs EditorOnly dependencies (including transitive MaterialGraph textures).
        static std::vector<VFXAssetDependency> EnumerateVFXDependencies(const ParticleEffectDefinition& effect);
    };

} // namespace Kite
