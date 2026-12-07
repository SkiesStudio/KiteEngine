#pragma once
#include <Kite/Export.hpp>

#include <Kite/ParticleEmitter.hpp>
#include <Kite/VFXGraph.hpp>
#include <Kite/VFXSchemaTypes.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace Kite {

    using EmitterId = std::string;

    struct EmitterTransform {
        glm::vec3 Translation{0.0f, 0.0f, 0.0f};
        glm::quat Rotation{1.0f, 0.0f, 0.0f, 0.0f}; // [w, x, y, z]
        glm::vec3 Scale{1.0f, 1.0f, 1.0f};

        bool operator==(const EmitterTransform& other) const {
            return Translation == other.Translation &&
                   Rotation == other.Rotation &&
                   Scale == other.Scale;
        }
        bool operator!=(const EmitterTransform& other) const {
            return !(*this == other);
        }
    };

    struct EmitterResources {
        std::string TexturePath;
        std::string NormalMapPath;
        std::string MaterialPath;
        std::string FlowMapPath;
        bool UseTexture = false;
        bool UseNormalMap = false;
        bool UseFlowMap = false;

        bool operator==(const EmitterResources& other) const {
            return TexturePath == other.TexturePath &&
                   NormalMapPath == other.NormalMapPath &&
                   MaterialPath == other.MaterialPath &&
                   FlowMapPath == other.FlowMapPath &&
                   UseTexture == other.UseTexture &&
                   UseNormalMap == other.UseNormalMap &&
                   UseFlowMap == other.UseFlowMap;
        }
        bool operator!=(const EmitterResources& other) const {
            return !(*this == other);
        }
    };

    struct EmitterDefinition {
        EmitterId Id;
        std::string Name;
        bool Enabled = true;
        bool TriggerOnly = false;
        EmitterTransform LocalTransform;
        ParticleEmitterConfig Config;
        EmitterResources Resources;

        // Schema v3 fields
        VFXExecutionRoute RequestedRoute = VFXExecutionRoute::Auto;
        VFXOutputKind OutputKind = VFXOutputKind::Billboard;
        int32_t SortLayer = 0;
        int32_t SortOrder = 0;
        std::string MeshRef;
        std::string ShapeMeshRef;
        std::string ChildEffectRef;
        uint64_t MaterialAssetUUID = 0;
        VFXEmitterGraph VisualGraph;

        bool operator==(const EmitterDefinition& other) const;
        bool operator!=(const EmitterDefinition& other) const {
            return !(*this == other);
        }
    };

    struct ParticleEffectDefinition {
        uint32_t SchemaVersion = 3;
        std::string Name = "New Effect";
        uint32_t Seed = 1;
        VFXAuthoringMode AuthoringMode = VFXAuthoringMode::ModuleStack;
        VFXBoundsPolicy BoundsPolicy = VFXBoundsPolicy::AuthoredConservative;
        glm::vec3 BoundsMin{-2.0f, -2.0f, -2.0f};
        glm::vec3 BoundsMax{2.0f, 2.0f, 2.0f};
        float WarmStartSeconds = 0.0f;
        bool Looping = true;
        float Duration = 5.0f;
        VFXSignificancePolicy SignificancePolicy = VFXSignificancePolicy::Cosmetic;
        VFXOffscreenPolicy OffscreenPolicy = VFXOffscreenPolicy::PauseAndHold;
        VFXQualityScaling QualityScaling;
        std::vector<VFXExposedParameter> ExposedParameters;
        std::vector<VFXParameterBinding> ParameterBindings;
        std::vector<EmitterDefinition> Emitters;
        std::vector<VFXEventLink> EventLinks;
        VFXEditorLayout EditorLayout;

        KITE_API bool operator==(const ParticleEffectDefinition& other) const;
        bool operator!=(const ParticleEffectDefinition& other) const {
            return !(*this == other);
        }

        KITE_API const EmitterDefinition* FindEmitter(const EmitterId& id) const;
        KITE_API EmitterDefinition* FindEmitter(const EmitterId& id);
        bool HasEmitter(const EmitterId& id) const { return FindEmitter(id) != nullptr; }

        // Deterministic semantic hash excluding EditorLayout (nodes/comments/editor-only refs).
        KITE_API uint64_t ComputeSemanticHash() const;
    };

    KITE_API bool ParticleEmitterConfigsEqual(const ParticleEmitterConfig& a, const ParticleEmitterConfig& b);

    // Validation & Factory Helpers
    KITE_API bool ValidateParticleEffectDefinition(const ParticleEffectDefinition& definition, std::vector<std::string>& outErrors);
    KITE_API bool ValidateSubEmitterGraph(const ParticleEffectDefinition& definition, std::vector<std::string>& outErrors);
    KITE_API ParticleEffectDefinition CreateDefaultParticleEffect(const std::string& name = "Default Effect");
    EmitterId GenerateUniqueEmitterId(const std::string& prefix = "emitter");

} // namespace Kite
