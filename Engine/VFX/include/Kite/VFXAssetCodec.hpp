#pragma once
#include <Kite/Export.hpp>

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
        KITE_API static std::string Serialize(const ParticleEffectDefinition& effect);

        // Deserializes SchemaVersion 3 AssetDSL text into outEffect (transactional).
        KITE_API static bool Deserialize(std::string_view dslText,
                                ParticleEffectDefinition& outEffect,
                                std::vector<VFXDiagnostic>* outDiagnostics = nullptr);

        // Atomic AF-01 identified save: preserves existing UUID unless forceNewUUID is true (Save As).
        KITE_API static bool SaveToFile(const std::string& filePath,
                               const ParticleEffectDefinition& effect,
                               uint64_t* outIdentityUUID = nullptr,
                               std::vector<VFXDiagnostic>* outDiagnostics = nullptr,
                               bool forceNewUUID = false);

        // VFS-backed load (loose disk and mounted .kitepak archives).
        KITE_API static bool LoadFromFile(const std::string& filePath,
                                 ParticleEffectDefinition& outEffect,
                                 uint64_t* outIdentityUUID = nullptr,
                                 std::vector<VFXDiagnostic>* outDiagnostics = nullptr,
                                 bool requireIdentity = false);

        // Enumerates deduplicated RequiredForRuntime vs EditorOnly dependencies (including transitive MaterialGraph textures).
        KITE_API static std::vector<VFXAssetDependency> EnumerateVFXDependencies(const ParticleEffectDefinition& effect);
    };

} // namespace Kite
