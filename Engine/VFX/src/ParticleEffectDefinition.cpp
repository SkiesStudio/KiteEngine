#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/VFXBlackboard.hpp>
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace Kite {

    namespace {
        inline void HashBytes(uint64_t& h, const void* data, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; ++i) {
                h ^= static_cast<uint64_t>(bytes[i]);
                h *= 1099511628211ULL;
            }
        }
        template <typename T>
        inline void HashValue(uint64_t& h, const T& value) {
            HashBytes(h, &value, sizeof(T));
        }
        inline void HashFloat(uint64_t& h, float v) {
            const float norm = (v == 0.0f) ? 0.0f : v;
            HashValue(h, std::bit_cast<uint32_t>(norm));
        }
        inline void HashVec2(uint64_t& h, const glm::vec2& v) {
            HashFloat(h, v.x); HashFloat(h, v.y);
        }
        inline void HashVec3(uint64_t& h, const glm::vec3& v) {
            HashFloat(h, v.x); HashFloat(h, v.y); HashFloat(h, v.z);
        }
        inline void HashVec4(uint64_t& h, const glm::vec4& v) {
            HashFloat(h, v.x); HashFloat(h, v.y); HashFloat(h, v.z); HashFloat(h, v.w);
        }
        inline void HashString(uint64_t& h, std::string_view s) {
            const uint64_t len = s.size();
            HashValue(h, len);
            if (len > 0) HashBytes(h, s.data(), len);
        }
    } // namespace

    static std::atomic<uint64_t> s_EmitterIdCounter{1};

    EmitterId GenerateUniqueEmitterId(const std::string& prefix) {
        uint64_t id = s_EmitterIdCounter.fetch_add(1);
        return prefix + "-" + std::to_string(id);
    }

    bool EmitterDefinition::operator==(const EmitterDefinition& other) const {
        if (Id != other.Id || Name != other.Name || Enabled != other.Enabled || TriggerOnly != other.TriggerOnly)
            return false;
        if (LocalTransform != other.LocalTransform)
            return false;
        if (Resources != other.Resources)
            return false;
        if (RequestedRoute != other.RequestedRoute || OutputKind != other.OutputKind ||
            SortLayer != other.SortLayer || SortOrder != other.SortOrder ||
            MeshRef != other.MeshRef || ShapeMeshRef != other.ShapeMeshRef ||
            ChildEffectRef != other.ChildEffectRef || MaterialAssetUUID != other.MaterialAssetUUID ||
            VisualGraph != other.VisualGraph)
            return false;
        return ParticleEmitterConfigsEqual(Config, other.Config);
    }

    bool ParticleEmitterConfigsEqual(const ParticleEmitterConfig& a, const ParticleEmitterConfig& b) {
        // Compare all persisted module fields, excluding runtime callbacks and mesh caches.
        ParticleEffectDefinition left, right;
        left.Emitters.emplace_back();
        right.Emitters.emplace_back();
        left.Emitters[0].Id = "cmp";
        right.Emitters[0].Id = "cmp";
        left.Emitters[0].Config = a;
        right.Emitters[0].Config = b;
        return ParticleEffectSerializer::Serialize(left) == ParticleEffectSerializer::Serialize(right);
    }

    bool ParticleEffectDefinition::operator==(const ParticleEffectDefinition& other) const {
        if (SchemaVersion != other.SchemaVersion || Name != other.Name || Seed != other.Seed ||
            AuthoringMode != other.AuthoringMode || BoundsPolicy != other.BoundsPolicy ||
            BoundsMin != other.BoundsMin || BoundsMax != other.BoundsMax ||
            WarmStartSeconds != other.WarmStartSeconds || Looping != other.Looping ||
            Duration != other.Duration || SignificancePolicy != other.SignificancePolicy ||
            OffscreenPolicy != other.OffscreenPolicy ||
            QualityScaling != other.QualityScaling || ExposedParameters != other.ExposedParameters ||
            ParameterBindings != other.ParameterBindings ||
            EventLinks != other.EventLinks || EditorLayout != other.EditorLayout) {
            return false;
        }
        if (Emitters.size() != other.Emitters.size())
            return false;
        for (size_t i = 0; i < Emitters.size(); ++i) {
            if (Emitters[i] != other.Emitters[i])
                return false;
        }
        return true;
    }

    const EmitterDefinition* ParticleEffectDefinition::FindEmitter(const EmitterId& id) const {
        for (const auto& emitter : Emitters) {
            if (emitter.Id == id) {
                return &emitter;
            }
        }
        return nullptr;
    }

    EmitterDefinition* ParticleEffectDefinition::FindEmitter(const EmitterId& id) {
        for (auto& emitter : Emitters) {
            if (emitter.Id == id) {
                return &emitter;
            }
        }
        return nullptr;
    }

    uint64_t ParticleEffectDefinition::ComputeSemanticHash() const {
        // Serialize semantic-only copy (with EditorLayout & graph layout coordinates cleared)
        // so every authored semantic field participates deterministically without layout noise.
        ParticleEffectDefinition semanticCopy = *this;
        semanticCopy.EditorLayout = VFXEditorLayout{};
        for (auto& emitter : semanticCopy.Emitters) {
            for (auto& node : emitter.VisualGraph.Nodes) {
                node.EditorPosition = glm::vec2(0.0f);
                node.Label.clear();
            }
        }
        const std::string canonicalText = ParticleEffectSerializer::Serialize(semanticCopy);
        uint64_t h = 14695981039346656037ULL;
        HashString(h, canonicalText);
        return h;
    }

    bool ValidateParticleEffectDefinition(const ParticleEffectDefinition& definition, std::vector<std::string>& outErrors) {
        outErrors.clear();

        if (definition.SchemaVersion != 3) {
            outErrors.push_back("Unsupported schema version: " + std::to_string(definition.SchemaVersion) + " (expected 3).");
        }

        auto finiteVec3 = [](const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        };
        if (!finiteVec3(definition.BoundsMin) || !finiteVec3(definition.BoundsMax) ||
            definition.BoundsMin.x > definition.BoundsMax.x ||
            definition.BoundsMin.y > definition.BoundsMax.y ||
            definition.BoundsMin.z > definition.BoundsMax.z) {
            outErrors.push_back("Effect has invalid or inverted conservative bounds.");
        }
        if (!std::isfinite(definition.WarmStartSeconds) ||
            definition.WarmStartSeconds < 0.0f || definition.WarmStartSeconds > 10.0f) {
            outErrors.push_back("WarmStartSeconds must be finite and within [0.0, 10.0].");
        }
        if (!std::isfinite(definition.Duration) || definition.Duration <= 0.0f) {
            outErrors.push_back("Effect Duration must be positive and finite.");
        }

        std::unordered_set<std::string> seenParams;
        for (size_t i = 0; i < definition.ExposedParameters.size(); ++i) {
            const auto& param = definition.ExposedParameters[i];
            if (param.ParamId.empty()) {
                outErrors.push_back("Exposed parameter at index " + std::to_string(i) + " has empty ParamId.");
            } else if (!seenParams.insert(param.ParamId).second) {
                outErrors.push_back("Duplicate exposed parameter ID: '" + param.ParamId + "'.");
            }
            if (param.Type != param.DefaultValue.Type &&
                param.Type != VFXValueType::Curve && param.Type != VFXValueType::Gradient) {
                outErrors.push_back("Exposed parameter '" + param.ParamId + "' default value type mismatch.");
            }
            if (param.Type == VFXValueType::Curve) {
                (void)param.CurveValue.Validate(outErrors, "Exposed parameter '" + param.ParamId + "' Curve");
            } else if (param.Type == VFXValueType::Gradient) {
                (void)param.GradientValue.Validate(outErrors, "Exposed parameter '" + param.ParamId + "' Gradient");
            }
            if (!std::isfinite(param.DefaultValue.VecVal.x) || !std::isfinite(param.DefaultValue.VecVal.y) ||
                !std::isfinite(param.DefaultValue.VecVal.z) || !std::isfinite(param.DefaultValue.VecVal.w)) {
                outErrors.push_back("Exposed parameter '" + param.ParamId + "' has non-finite default value.");
            }
            if (param.HasRange && (!std::isfinite(param.MinRange) || !std::isfinite(param.MaxRange) || param.MinRange > param.MaxRange)) {
                outErrors.push_back("Exposed parameter '" + param.ParamId + "' has invalid range.");
            }
        }

        for (float mult : {definition.QualityScaling.LowMultiplier, definition.QualityScaling.MediumMultiplier,
                           definition.QualityScaling.HighMultiplier, definition.QualityScaling.UltraMultiplier}) {
            if (!std::isfinite(mult) || mult < 0.0f) {
                outErrors.push_back("QualityScaling multipliers must be finite and non-negative.");
                break;
            }
        }

        if (definition.Emitters.size() > 256)
            outErrors.push_back("Effect exceeds the 256-emitter authoring limit.");
        uint64_t poolCapacity = 0;
        std::unordered_set<EmitterId> seenIds;
        for (size_t i = 0; i < definition.Emitters.size(); ++i) {
            const auto& emitter = definition.Emitters[i];
            if (emitter.Id.empty()) {
                outErrors.push_back("Emitter at index " + std::to_string(i) + " has an empty ID.");
            } else if (!seenIds.insert(emitter.Id).second) {
                outErrors.push_back("Duplicate emitter ID detected: '" + emitter.Id + "'. Emitter IDs must be strictly unique.");
            }

            const auto& t = emitter.LocalTransform;
            if (!finiteVec3(t.Translation)) {
                outErrors.push_back("Emitter '" + emitter.Id + "' has invalid translation (NaN or Inf).");
            }

            float rotNormSq = t.Rotation.w * t.Rotation.w + t.Rotation.x * t.Rotation.x +
                              t.Rotation.y * t.Rotation.y + t.Rotation.z * t.Rotation.z;
            if (std::isnan(rotNormSq) || std::isinf(rotNormSq) || rotNormSq < 1e-6f) {
                outErrors.push_back("Emitter '" + emitter.Id + "' has invalid zero or non-finite rotation quaternion.");
            }

            if (t.Scale.x <= 0.0f || t.Scale.y <= 0.0f || t.Scale.z <= 0.0f || !finiteVec3(t.Scale)) {
                outErrors.push_back("Emitter '" + emitter.Id + "' has non-positive or non-finite scale.");
            }

            poolCapacity += emitter.Config.MaxParticles;
            if (emitter.Config.MaxParticles == 0 || emitter.Config.MaxParticles > 1000000) {
                outErrors.push_back("Emitter '" + emitter.Id + "' has MaxParticles outside [1, 1000000].");
            }
            if (!std::isfinite(emitter.Config.Duration) || emitter.Config.Duration < 0.0f) {
                outErrors.push_back("Emitter '" + emitter.Id + "' has negative or non-finite Duration.");
            }
            if (!std::isfinite(emitter.Config.EmissionRate) || emitter.Config.EmissionRate < 0.0f) {
                outErrors.push_back("Emitter '" + emitter.Id + "' has negative or non-finite EmissionRate.");
            }
            if (!std::isfinite(emitter.Config.RateOverDistance) || emitter.Config.RateOverDistance < 0.0f) {
                outErrors.push_back("Emitter '" + emitter.Id + "' has negative or non-finite RateOverDistance.");
            }
            if (!std::isfinite(emitter.Config.TeleportThreshold) || emitter.Config.TeleportThreshold < 0.0f) {
                outErrors.push_back("Emitter '" + emitter.Id + "' has negative or non-finite TeleportThreshold.");
            }
            if (!std::isfinite(emitter.Config.StartDelay) || emitter.Config.StartDelay < 0.0f) {
                outErrors.push_back("Emitter '" + emitter.Id + "' has negative or non-finite StartDelay.");
            }
            if (!std::isfinite(emitter.Config.PrewarmTime) || emitter.Config.PrewarmTime < 0.0f || emitter.Config.PrewarmTime > 10.0f) {
                outErrors.push_back("Emitter '" + emitter.Id + "' has PrewarmTime outside [0, 10].");
            }
            if (!std::isfinite(emitter.Config.EmitterVelocityInheritance)) {
                outErrors.push_back("Emitter '" + emitter.Id + "' has non-finite EmitterVelocityInheritance.");
            }
            const auto& config = emitter.Config;
            auto require = [&](bool valid, const std::string& field) {
                if (!valid)
                    outErrors.push_back("Emitter '" + emitter.Id + "' has invalid " + field + ".");
            };
            auto finite = [](const auto& value) {
                for (int axis = 0; axis < value.length(); ++axis)
                    if (!std::isfinite(value[axis]))
                        return false;
                return true;
            };
            auto unit = [](float value) { return std::isfinite(value) && value >= 0 && value <= 1; };
            require(std::abs(rotNormSq - 1.0f) < 0.001f, "non-unit rotation quaternion");
            for (const auto* range : {&config.Lifetime, &config.InitialSpeed, &config.StartSize,
                                      &config.EndSize, &config.StartRotation, &config.AngularVelocity})
                require(std::isfinite(range->Min) && std::isfinite(range->Max) && range->Min <= range->Max,
                        "numeric range");
            require(config.Lifetime.Min > 0 && config.StartSize.Min >= 0 && config.EndSize.Min >= 0,
                    "lifetime or size range");
            require(static_cast<unsigned>(config.SimulationSpace) <= 1 &&
                        static_cast<unsigned>(config.BlendMode) <= 4 &&
                        static_cast<unsigned>(config.Orientation) <= 3 &&
                        static_cast<unsigned>(config.Shape.Type) <= 7,
                    "enum value");
            require(std::isfinite(config.Ribbon.Width) && config.Ribbon.Width >= 0.0f &&
                        std::isfinite(config.Ribbon.MinVertexDistance) && config.Ribbon.MinVertexDistance >= 0.0f &&
                        std::isfinite(config.Ribbon.MaxLifetime) && config.Ribbon.MaxLifetime > 0.0f &&
                        config.Ribbon.MaxNodesPerTrail >= 2u &&
                        std::isfinite(config.Ribbon.MaxMiterRatio) && config.Ribbon.MaxMiterRatio >= 1.0f &&
                        std::isfinite(config.Ribbon.UVTileLength) && config.Ribbon.UVTileLength > 0.0f &&
                        finite(config.Ribbon.AxialAxis) && finite(config.StartScale3D) &&
                        finite(config.StartRotation3DEuler) && finite(config.AngularVelocity3D),
                    "ribbon or 3d transform settings");
            require(finite(config.Beam.StartOffset) && finite(config.Beam.EndOffset) &&
                        config.Beam.SegmentCount >= 2u &&
                        std::isfinite(config.Beam.Width) && config.Beam.Width >= 0.0f &&
                        std::isfinite(config.Beam.NoiseAmplitude) && config.Beam.NoiseAmplitude >= 0.0f &&
                        std::isfinite(config.Beam.NoiseFrequency) && config.Beam.NoiseFrequency >= 0.0f &&
                        std::isfinite(config.Beam.NoiseScrollSpeed) &&
                        std::isfinite(config.Beam.UVTileLength) && config.Beam.UVTileLength > 0.0f &&
                        finite(config.Beam.AxialAxis),
                    "beam settings");
            require(finite(config.Decal.BoxExtents) && config.Decal.BoxExtents.x > 0.0f &&
                        config.Decal.BoxExtents.y > 0.0f && config.Decal.BoxExtents.z > 0.0f &&
                        unit(config.Decal.Opacity) &&
                        std::isfinite(config.Decal.FadeDistance) && config.Decal.FadeDistance >= 0.0f &&
                        std::isfinite(config.Decal.FadeRange) && config.Decal.FadeRange >= 0.0f &&
                        std::isfinite(config.Decal.AngleFadeStart) && std::isfinite(config.Decal.AngleFadeEnd) &&
                        finite(config.Decal.UVScale) && finite(config.Decal.UVOffset),
                    "decal settings");
            require(finite(config.StartColor) && config.StartColor.a >= 0 && config.StartColor.a <= 1, "start color");
            require(finite(config.ConstantAcceleration) && finite(config.Wind) &&
                        finite(config.Shape.Direction) && finite(config.Shape.BoxExtents),
                    "vector");
            for (float value :
                 {config.Drag, config.GravityModifier, config.Buoyancy, config.WrapLighting,
                  config.ScatteringFactor, config.NormalMapStrength, config.NearFadeStart, config.NearFadeEnd,
                  config.FarFadeStart, config.FarFadeEnd, config.SoftnessDistance, config.Shape.Radius,
                  config.Shape.LineLength, config.Shape.ConeAngle})
                require(std::isfinite(value), "non-finite parameter");
            require(config.Drag >= 0 && config.SoftnessDistance >= 0 && config.NormalMapStrength >= 0,
                    "negative dynamics/shading parameter");
            require(unit(config.WrapLighting) && unit(config.ScatteringFactor) && unit(config.WindInfluence),
                    "lighting/wind factor");
            require(!config.NearFadeEnabled || config.NearFadeEnd > config.NearFadeStart,
                    "near fade interval");
            require(!config.FarFadeEnabled || config.FarFadeEnd > config.FarFadeStart, "far fade interval");
            require(config.TextureRows > 0 && config.TextureCols > 0 && config.TextureRows <= 1024 &&
                        config.TextureCols <= 1024 && config.TotalFrames > 0 &&
                        config.TotalFrames <=
                            static_cast<uint64_t>(config.TextureRows) * config.TextureCols &&
                        std::isfinite(config.AnimationCycles),
                    "flipbook dimensions");
            for (const auto* curve :
                 {&config.SizeOverLifetime, &config.SpeedOverLifetime, &config.AlphaOverLifetime}) {
                require(finite(curve->P0) && finite(curve->P1) && finite(curve->P2) && finite(curve->P3) &&
                            static_cast<unsigned>(curve->Type) <= 6,
                        "curve controls");
                for (const auto& key : curve->Keyframes)
                    require(unit(key.Time) && std::isfinite(key.Value), "curve key");
            }
            require(finite(config.ColorOverLifetime.StartColor) && finite(config.ColorOverLifetime.EndColor),
                    "gradient endpoints");
            for (const auto& key : config.ColorOverLifetime.ColorKeys)
                require(unit(key.Time) && finite(key.Color), "gradient color key");
            for (const auto& key : config.ColorOverLifetime.AlphaKeys)
                require(unit(key.Time) && unit(key.Alpha), "gradient alpha key");
            for (const auto& burst : config.Bursts)
                require(std::isfinite(burst.Time) && burst.Time >= 0 && std::isfinite(burst.Interval) &&
                            burst.Interval >= 0 && burst.MinCount <= burst.MaxCount &&
                            unit(burst.Probability),
                        "burst");
            for (const auto& link : config.SubEmitters)
                require(static_cast<unsigned>(link.Trigger) <= 2 && unit(link.Probability) &&
                            std::isfinite(link.VelocityInheritance),
                        "sub-emitter event");
            const auto& noise = config.CurlNoise;
            require(std::isfinite(noise.Frequency) && std::isfinite(noise.Strength) &&
                        std::isfinite(noise.Lacunarity) && unit(noise.Persistence) &&
                        finite(noise.ScrollSpeed) && noise.Frequency >= 0 && noise.Strength >= 0 &&
                        noise.Lacunarity > 0 && noise.Octaves >= 1 && noise.Octaves <= 8,
                    "noise settings");
            const auto& collision = config.Collision;
            require(static_cast<unsigned>(collision.CollisionMode) <= 3 && unit(collision.Restitution) &&
                        unit(collision.Friction) && std::isfinite(collision.FloorHeight) &&
                        std::isfinite(collision.DepthThickness) && collision.DepthThickness >= 0 &&
                        std::isfinite(collision.ParticleRadius) && collision.ParticleRadius >= 0 &&
                        std::isfinite(collision.MinBounceSpeed) && collision.MinBounceSpeed >= 0,
                    "collision settings");
            for (const auto& plane : collision.Planes)
                require(finite(plane.Normal) && glm::dot(plane.Normal, plane.Normal) > 0.000001f &&
                            std::isfinite(plane.Distance) && std::isfinite(plane.Restitution) &&
                            std::isfinite(plane.Friction),
                        "collision plane");
            for (const auto& box : collision.Boxes)
                require(finite(box.Min) && finite(box.Max) && box.Min.x < box.Max.x &&
                            box.Min.y < box.Max.y && box.Min.z < box.Max.z &&
                            std::isfinite(box.Restitution) && std::isfinite(box.Friction),
                        "collision box");
            for (const auto& sphere : collision.Spheres)
                require(finite(sphere.Center) && std::isfinite(sphere.Radius) && sphere.Radius > 0.0f &&
                            std::isfinite(sphere.Restitution) && std::isfinite(sphere.Friction),
                        "collision sphere");
            for (const auto& field : config.ForceFields)
                require(static_cast<unsigned>(field.Type) <= 3 && static_cast<unsigned>(field.Falloff) <= 2 &&
                            finite(field.Position) && finite(field.Direction) &&
                            std::isfinite(field.Strength) && std::isfinite(field.Radius) &&
                            field.Radius >= 0 && std::isfinite(field.FalloffExponent) &&
                            std::isfinite(field.RadialSuction) && std::isfinite(field.AxialLift) &&
                            std::isfinite(field.WindInfluence) && std::isfinite(field.GustFrequency) &&
                            std::isfinite(field.GustAmplitude),
                        "force field");
            config.SizeDistribution.Validate(outErrors, "Emitter '" + emitter.Id + "' SizeDistribution");
            config.SpeedDistribution.Validate(outErrors, "Emitter '" + emitter.Id + "' SpeedDistribution");
            config.AlphaDistribution.Validate(outErrors, "Emitter '" + emitter.Id + "' AlphaDistribution");
            config.LinearColorGradient.Validate(outErrors, "Emitter '" + emitter.Id + "' LinearColorGradient");
            config.VelocityOverLifetimeX.Validate(outErrors, "Emitter '" + emitter.Id + "' VelocityOverLifetimeX");
            config.VelocityOverLifetimeY.Validate(outErrors, "Emitter '" + emitter.Id + "' VelocityOverLifetimeY");
            config.VelocityOverLifetimeZ.Validate(outErrors, "Emitter '" + emitter.Id + "' VelocityOverLifetimeZ");
            config.ForceOverLifetimeX.Validate(outErrors, "Emitter '" + emitter.Id + "' ForceOverLifetimeX");
            config.ForceOverLifetimeY.Validate(outErrors, "Emitter '" + emitter.Id + "' ForceOverLifetimeY");
            config.ForceOverLifetimeZ.Validate(outErrors, "Emitter '" + emitter.Id + "' ForceOverLifetimeZ");
            require(finite(config.OrbitalVelocity) && finite(config.OrbitalCenterOffset) &&
                        std::isfinite(config.OrbitalRadialVelocity),
                    "orbital velocity parameters");
            require(std::isfinite(config.FlowMapStrength) && config.FlowMapStrength >= 0.0f,
                    "flow map strength");
            const auto& vf = config.VectorField;
            require(std::isfinite(vf.Intensity) && std::isfinite(vf.Tightness) &&
                        vf.Tightness >= 0.0f && vf.Tightness <= 1.0f &&
                        finite(vf.BoundsScale) && vf.BoundsScale.x > 1e-5f &&
                        vf.BoundsScale.y > 1e-5f && vf.BoundsScale.z > 1e-5f &&
                        finite(vf.BoundsOffset),
                    "vector field parameters");
        }

        for (size_t i = 0; i < definition.ParameterBindings.size(); ++i) {
            const auto& binding = definition.ParameterBindings[i];
            if (binding.ParamId.empty()) {
                outErrors.push_back("ParameterBinding at index " + std::to_string(i) + " has empty ParamId.");
                continue;
            }
            const auto paramIt = std::find_if(definition.ExposedParameters.begin(), definition.ExposedParameters.end(),
                                              [&](const VFXExposedParameter& p) { return p.ParamId == binding.ParamId; });
            if (paramIt == definition.ExposedParameters.end()) {
                outErrors.push_back("ParameterBinding references unknown ParamId '" + binding.ParamId + "'.");
            } else if (paramIt->Type != VFXBlackboard::ExpectedValueType(binding.Target)) {
                outErrors.push_back("ParameterBinding '" + binding.ParamId + "' type does not match target property.");
            }
            if (!binding.EmitterId.empty() && !definition.HasEmitter(binding.EmitterId)) {
                outErrors.push_back("ParameterBinding '" + binding.ParamId + "' references unknown EmitterId '" + binding.EmitterId + "'.");
            }
        }

        if (poolCapacity > 4000000)
            outErrors.push_back("Effect exceeds the aggregate 4000000-particle CPU pool limit.");

        ValidateSubEmitterGraph(definition, outErrors);

        return outErrors.empty();
    }

    bool ValidateSubEmitterGraph(const ParticleEffectDefinition& definition, std::vector<std::string>& outErrors) {
        bool valid = true;

        std::unordered_map<std::string, size_t> idToIndex;
        std::unordered_map<std::string, size_t> nameToIndex;
        for (size_t i = 0; i < definition.Emitters.size(); ++i) {
            idToIndex[definition.Emitters[i].Id] = i;
            if (!definition.Emitters[i].Name.empty()) {
                nameToIndex[definition.Emitters[i].Name] = i;
            }
        }

        std::vector<std::vector<size_t>> adj(definition.Emitters.size());

        for (size_t i = 0; i < definition.Emitters.size(); ++i) {
            const auto& emitter = definition.Emitters[i];
            for (const auto& sub : emitter.Config.SubEmitters) {
                if (sub.TargetEmitterName.empty()) {
                    outErrors.push_back("Emitter '" + emitter.Id + "' has a sub-emitter trigger with an empty target.");
                    valid = false;
                    continue;
                }

                size_t targetIdx = definition.Emitters.size();
                auto itId = idToIndex.find(sub.TargetEmitterName);
                if (itId != idToIndex.end()) {
                    targetIdx = itId->second;
                } else {
                    auto itName = nameToIndex.find(sub.TargetEmitterName);
                    if (itName != nameToIndex.end()) {
                        const auto matches = std::count_if(
                            definition.Emitters.begin(), definition.Emitters.end(),
                            [&](const auto& candidate) { return candidate.Name == sub.TargetEmitterName; });
                        if (matches == 1)
                            targetIdx = itName->second;
                    }
                }

                if (targetIdx >= definition.Emitters.size()) {
                    outErrors.push_back("Emitter '" + emitter.Id + "' references non-existent sub-emitter target: '" + sub.TargetEmitterName + "'.");
                    valid = false;
                    continue;
                }

                if (targetIdx == i) {
                    outErrors.push_back("Emitter '" + emitter.Id + "' contains self-referencing sub-emitter target.");
                    valid = false;
                    continue;
                }

                adj[i].push_back(targetIdx);
            }
        }

        std::unordered_set<std::string> seenChannels;
        for (const auto& link : definition.EventLinks) {
            if (link.ChannelId.empty()) {
                outErrors.push_back("EventLink has empty ChannelId.");
                valid = false;
            } else if (!seenChannels.insert(link.ChannelId).second) {
                outErrors.push_back("Duplicate EventLink ChannelId: '" + link.ChannelId + "'.");
                valid = false;
            }
            if (!std::isfinite(link.Probability) || link.Probability < 0.0f || link.Probability > 1.0f) {
                outErrors.push_back("EventLink '" + link.ChannelId + "' has invalid Probability.");
                valid = false;
            }
            const auto srcIt = idToIndex.find(link.SourceEmitterId);
            const auto dstIt = idToIndex.find(link.TargetEmitterId);
            if (srcIt == idToIndex.end() || dstIt == idToIndex.end()) {
                outErrors.push_back("EventLink '" + link.ChannelId + "' references unknown emitter ID.");
                valid = false;
                continue;
            }
            if (srcIt->second == dstIt->second) {
                outErrors.push_back("EventLink '" + link.ChannelId + "' cannot target its own emitter.");
                valid = false;
                continue;
            }
            adj[srcIt->second].push_back(dstIt->second);
        }

        // Cycle detection via 3-color DFS
        std::vector<int> visitState(definition.Emitters.size(), 0);
        std::function<bool(size_t)> hasCycle = [&](size_t u) -> bool {
            visitState[u] = 1;
            for (size_t v : adj[u]) {
                if (visitState[v] == 1) {
                    outErrors.push_back("Cycle detected in sub-emitter graph: '" + definition.Emitters[u].Id + "' -> '" + definition.Emitters[v].Id + "'.");
                    return true;
                }
                if (visitState[v] == 0) {
                    if (hasCycle(v)) return true;
                }
            }
            visitState[u] = 2;
            return false;
        };

        for (size_t i = 0; i < definition.Emitters.size(); ++i) {
            if (visitState[i] == 0) {
                if (hasCycle(i)) {
                    valid = false;
                    break;
                }
            }
        }

        return valid;
    }

    ParticleEffectDefinition CreateDefaultParticleEffect(const std::string& name) {
        ParticleEffectDefinition def;
        def.SchemaVersion = 3;
        def.Name = name.empty() ? "Default Effect" : name;
        def.Seed = 1337;

        EmitterDefinition baseEmitter;
        baseEmitter.Id = GenerateUniqueEmitterId("emitter");
        baseEmitter.Name = "Base Emitter";
        baseEmitter.Enabled = true;
        baseEmitter.TriggerOnly = false;
        baseEmitter.LocalTransform = EmitterTransform{};
        baseEmitter.Config = ParticleEmitterConfig::CreateNeutral();
        baseEmitter.Config.Name = baseEmitter.Name;
        baseEmitter.Resources = EmitterResources{};

        def.Emitters.push_back(std::move(baseEmitter));
        return def;
    }

} // namespace Kite
