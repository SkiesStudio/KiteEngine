#pragma once

#include <Axle/UUID.hpp>
#include <Axle/ParticleSystem.hpp>
#include <Axle/ParticleEmitter.hpp>
#include <Axle/ParticleEffectDefinition.hpp>
#include <Axle/VFXSchemaTypes.hpp>
#include <Axle/ParticleMeshSampler.hpp>
#include <Axle/CharacterVFX.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace Axle {

    // Clean data-first authored VFX component. All live simulation state & resource caches live in SceneVFXSystem.
    struct VFXComponent {
        VFXBindingMode BindingMode = VFXBindingMode::Inline;
        UUID EffectAsset = 0;
        std::string AssetPath;
        ParticleEffectDefinition InlineDefinition;
        VFXParameterOverrides ParameterOverrides;
        VFXMaterialOverrides MaterialOverrides;

        bool Active = true;
        bool AutoPlay = true;
        bool Visible = true;
        uint32_t SeedOverride = 0;
        float MaxRenderDistance = 0.0f;
        VFXOffscreenPolicy OffscreenPolicy = VFXOffscreenPolicy::PauseAndHold;
        int32_t Priority = 0;

        // Transient runtime state (never serialized; reset on copy / runtime stop)
        VFXInstanceHandle RuntimeHandle{};
        bool RuntimePlaying = false;
        std::string LastDiagnostic;
        bool MissingAssetError = false;

        VFXComponent() {
            InlineDefinition = CreateDefaultParticleEffect("ParticleEffect");
        }

        explicit VFXComponent(const ParticleEmitterConfig& singleConfig) {
            InlineDefinition.SchemaVersion = 3;
            InlineDefinition.Name = singleConfig.Name.empty() ? "ParticleEffect" : singleConfig.Name;
            EmitterDefinition emitter;
            emitter.Id = "emitter-0";
            emitter.Name = singleConfig.Name.empty() ? "Base Emitter" : singleConfig.Name;
            emitter.Config = singleConfig;
            InlineDefinition.Emitters.push_back(std::move(emitter));
        }

        void SetReference(UUID uuid, const std::string& path) {
            BindingMode = VFXBindingMode::Reference;
            EffectAsset = uuid;
            AssetPath = path;
            InlineDefinition = ParticleEffectDefinition{};
            ClearRuntimeState();
        }

        void SetInlineDefinition(const ParticleEffectDefinition& def) {
            BindingMode = VFXBindingMode::Inline;
            EffectAsset = 0;
            AssetPath.clear();
            InlineDefinition = def;
            ClearRuntimeState();
        }

        void MakeUnique(const ParticleEffectDefinition& def) {
            SetInlineDefinition(def);
        }

        void SetParameterOverride(const std::string& paramId, const VFXTypedValue& value) {
            for (auto& ov : ParameterOverrides) {
                if (ov.ParamId == paramId) {
                    ov.Value = value;
                    return;
                }
            }
            ParameterOverrides.push_back({paramId, value});
        }

        void ClearParameterOverride(const std::string& paramId) {
            ParameterOverrides.erase(
                std::remove_if(ParameterOverrides.begin(), ParameterOverrides.end(), [&](const VFXParameterOverride& ov) {
                    return ov.ParamId == paramId;
                }),
                ParameterOverrides.end());
        }

        void SetMaterialOverride(const std::string& emitterId, const std::string& materialPath, uint64_t materialUUID = 0) {
            for (auto& ov : MaterialOverrides) {
                if (ov.EmitterId == emitterId) {
                    ov.MaterialPath = materialPath;
                    ov.MaterialAssetUUID = materialUUID;
                    return;
                }
            }
            MaterialOverrides.push_back({emitterId, materialPath, materialUUID});
        }

        void ClearMaterialOverride(const std::string& emitterId) {
            MaterialOverrides.erase(
                std::remove_if(MaterialOverrides.begin(), MaterialOverrides.end(), [&](const VFXMaterialOverride& ov) {
                    return ov.EmitterId == emitterId;
                }),
                MaterialOverrides.end());
        }

        void ClearRuntimeState() {
            RuntimeHandle = {};
            RuntimePlaying = false;
            LastDiagnostic.clear();
            MissingAssetError = false;
        }
    };

    struct CharacterVFXComponent {
        bool Enabled = true;
        CharacterVFXConfig Config;

        // Transient runtime state managed by SceneVFXSystem
        VFXInstanceHandle FootstepHandle{};
        VFXInstanceHandle LandingHandle{};
        CharacterVFX Driver;

        CharacterVFXComponent() = default;
        explicit CharacterVFXComponent(const CharacterVFXConfig& config)
            : Config(config), Driver(config) {}

        void ClearRuntimeState() {
            FootstepHandle = {};
            LandingHandle = {};
            Driver.Init(Config);
        }
    };

} // namespace Axle
