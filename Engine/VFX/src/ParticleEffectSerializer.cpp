#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/Path.hpp>
#include <Kite/AssetDSL.hpp>
#include "ParticleAssetFileIO.hpp"
#include <fstream>
#include <sstream>
#include <filesystem>
#include <chrono>
#include <cmath>
#include <algorithm>

namespace Kite {

    static std::string ShapeTypeToString(ParticleEmitterShapeType shape) {
        switch (shape) {
            case ParticleEmitterShapeType::Point: return "Point";
            case ParticleEmitterShapeType::Sphere: return "Sphere";
            case ParticleEmitterShapeType::Hemisphere: return "Hemisphere";
            case ParticleEmitterShapeType::Box: return "Box";
            case ParticleEmitterShapeType::Cone: return "Cone";
            case ParticleEmitterShapeType::Line: return "Line";
            case ParticleEmitterShapeType::Circle: return "Circle";
            case ParticleEmitterShapeType::MeshSurface: return "MeshSurface";
            default: return "Point";
        }
    }

    static ParticleEmitterShapeType StringToShapeType(std::string_view str) {
        if (str == "Point") return ParticleEmitterShapeType::Point;
        if (str == "Sphere") return ParticleEmitterShapeType::Sphere;
        if (str == "Hemisphere") return ParticleEmitterShapeType::Hemisphere;
        if (str == "Box") return ParticleEmitterShapeType::Box;
        if (str == "Cone") return ParticleEmitterShapeType::Cone;
        if (str == "Line") return ParticleEmitterShapeType::Line;
        if (str == "Circle") return ParticleEmitterShapeType::Circle;
        if (str == "MeshSurface") return ParticleEmitterShapeType::MeshSurface;
        return ParticleEmitterShapeType::Point;
    }

    static std::string BlendModeToString(ParticleBlendMode mode) {
        switch (mode) {
            case ParticleBlendMode::Additive: return "Additive";
            case ParticleBlendMode::AlphaBlend: return "AlphaBlend";
            case ParticleBlendMode::Multiply: return "Multiply";
            case ParticleBlendMode::Cutout: return "Cutout";
            case ParticleBlendMode::PremultipliedAlpha: return "PremultipliedAlpha";
            default: return "AlphaBlend";
        }
    }

    static ParticleBlendMode StringToBlendMode(std::string_view str) {
        if (str == "Additive") return ParticleBlendMode::Additive;
        if (str == "AlphaBlend") return ParticleBlendMode::AlphaBlend;
        if (str == "Multiply") return ParticleBlendMode::Multiply;
        if (str == "Cutout") return ParticleBlendMode::Cutout;
        if (str == "PremultipliedAlpha") return ParticleBlendMode::PremultipliedAlpha;
        return ParticleBlendMode::AlphaBlend;
    }

    static std::string ShadingModelToString(ParticleShadingModel model) {
        switch (model) {
            case ParticleShadingModel::Unlit: return "Unlit";
            case ParticleShadingModel::StandardPBR: return "StandardPBR";
            case ParticleShadingModel::VolumetricWrap:
            default: return "VolumetricWrap";
        }
    }

    static ParticleShadingModel StringToShadingModel(std::string_view str) {
        if (str == "Unlit") return ParticleShadingModel::Unlit;
        if (str == "StandardPBR") return ParticleShadingModel::StandardPBR;
        return ParticleShadingModel::VolumetricWrap;
    }

    static std::string SimSpaceToString(ParticleSimulationSpace space) {
        return space == ParticleSimulationSpace::Local ? "Local" : "World";
    }

    static ParticleSimulationSpace StringToSimSpace(std::string_view str) {
        return str == "Local" ? ParticleSimulationSpace::Local : ParticleSimulationSpace::World;
    }

    static std::string OrientationToString(ParticleOrientation orient) {
        switch (orient) {
            case ParticleOrientation::CameraFacing: return "CameraFacing";
            case ParticleOrientation::AxialY: return "AxialY";
            case ParticleOrientation::VelocityAligned: return "VelocityAligned";
            case ParticleOrientation::CustomAxis: return "CustomAxis";
            default: return "CameraFacing";
        }
    }

    static ParticleOrientation StringToOrientation(std::string_view str) {
        if (str == "CameraFacing") return ParticleOrientation::CameraFacing;
        if (str == "AxialY") return ParticleOrientation::AxialY;
        if (str == "VelocityAligned") return ParticleOrientation::VelocityAligned;
        if (str == "CustomAxis") return ParticleOrientation::CustomAxis;
        return ParticleOrientation::CameraFacing;
    }

    static std::string ExecutionRouteToString(VFXExecutionRoute r) {
        switch (r) {
            case VFXExecutionRoute::CPU: return "CPU";
            case VFXExecutionRoute::GPU: return "GPU";
            case VFXExecutionRoute::Auto:
            default:                     return "Auto";
        }
    }

    static VFXExecutionRoute StringToExecutionRoute(std::string_view s) {
        if (s == "CPU") return VFXExecutionRoute::CPU;
        if (s == "GPU") return VFXExecutionRoute::GPU;
        return VFXExecutionRoute::Auto;
    }

    static std::string OutputKindToString(VFXOutputKind k) {
        switch (k) {
            case VFXOutputKind::Ribbon:    return "Ribbon";
            case VFXOutputKind::Mesh:      return "Mesh";
            case VFXOutputKind::Billboard:
            default:                       return "Billboard";
        }
    }

    static VFXOutputKind StringToOutputKind(std::string_view s) {
        if (s == "Ribbon") return VFXOutputKind::Ribbon;
        if (s == "Mesh")   return VFXOutputKind::Mesh;
        return VFXOutputKind::Billboard;
    }

    static FloatRange ParseFloatRange(const AssetBlock& block, const std::string& key, FloatRange defaultVal) {
        if (!block.HasProperty(key)) return defaultVal;
        auto prop = block.GetProperty(key);
        if (prop->RawValue.find('[') != std::string::npos) {
            glm::vec2 v = prop->AsVec2(glm::vec2(defaultVal.Min, defaultVal.Max));
            return FloatRange(v.x, v.y);
        }
        float val = prop->AsFloat(defaultVal.Min);
        return FloatRange(val, val);
    }

    static void SerializeFloatRange(AssetBlock& block, const std::string& key, const FloatRange& range) {
        if (std::abs(range.Min - range.Max) < 0.0001f) {
            block.SetFloat(key, range.Min);
        } else {
            block.SetVec2(key, glm::vec2(range.Min, range.Max));
        }
    }

    void ParticleEffectSerializer::WriteEmitterConfig(AssetBlock& block, const ParticleEmitterConfig& config) {
        block.SetString("name", config.Name);
        block.SetBool("moduleEmission", config.Modules.Emission);
        block.SetBool("moduleShape", config.Modules.Shape);
        block.SetBool("moduleSize", config.Modules.Size);
        block.SetBool("moduleSpeed", config.Modules.Speed);
        block.SetBool("moduleColor", config.Modules.Color);
        block.SetBool("moduleAlpha", config.Modules.Alpha);
        block.SetBool("moduleRotation", config.Modules.Rotation);
        block.SetBool("moduleForces", config.Modules.Forces);
        block.SetBool("moduleTextureSheet", config.Modules.TextureSheet);
        block.SetBool("moduleSubEmitters", config.Modules.SubEmitters);

        block.SetUInt("maxParticles", config.MaxParticles);
        block.SetFloat("emissionRate", config.EmissionRate);
        block.SetFloat("rateOverDistance", config.RateOverDistance);
        block.SetFloat("teleportThreshold", config.TeleportThreshold);
        block.SetFloat("startDelay", config.StartDelay);
        block.SetFloat("prewarmTime", config.PrewarmTime);
        block.SetFloat("emitterVelocityInheritance", config.EmitterVelocityInheritance);
        block.SetFloat("duration", config.Duration);
        block.SetBool("looping", config.Looping);
        block.SetBool("playOnAwake", config.PlayOnAwake);

        if (!config.MaterialPath.empty()) {
            block.SetString("materialRef", config.MaterialPath);
        }

        block.SetUInt("burstCount", config.BurstCount);
        block.SetFloat("burstInterval", config.BurstInterval);
        block.SetString("materialAsset", std::to_string(config.MaterialAsset));

        SerializeFloatRange(block, "lifetime", config.Lifetime);
        SerializeFloatRange(block, "speed", config.InitialSpeed);
        if (config.ConstantAcceleration != glm::vec3(0.0f)) {
            block.SetVec3("acceleration", config.ConstantAcceleration);
        }
        if (config.GravityModifier != 0.0f) {
            block.SetFloat("gravityModifier", config.GravityModifier);
        }
        block.SetFloat("drag", config.Drag);

        block.SetString("shape", ShapeTypeToString(config.Shape.Type));
        block.SetFloat("coneAngle", config.Shape.ConeAngle);
        block.SetFloat("radius", config.Shape.Radius);
        block.SetBool("surfaceOnly", config.Shape.SurfaceOnly);
        block.SetVec3("boxExtents", config.Shape.BoxExtents);
        block.SetFloat("lineLength", config.Shape.LineLength);
        block.SetString("meshRef", config.Shape.MeshPath);
        block.SetVec3("direction", config.Shape.Direction);

        SerializeFloatRange(block, "startSize", config.StartSize);
        SerializeFloatRange(block, "endSize", config.EndSize);
        SerializeFloatRange(block, "startRotation", config.StartRotation);
        SerializeFloatRange(block, "angularVelocity", config.AngularVelocity);

        block.SetVec4("sizeCurveBezier", glm::vec4(config.SizeOverLifetime.P0.y, config.SizeOverLifetime.P1.y, config.SizeOverLifetime.P2.y, config.SizeOverLifetime.P3.y));
        block.SetInt("sizeCurveType", static_cast<int32_t>(config.SizeOverLifetime.Type));

        block.SetVec4("speedCurveBezier", glm::vec4(config.SpeedOverLifetime.P0.y, config.SpeedOverLifetime.P1.y, config.SpeedOverLifetime.P2.y, config.SpeedOverLifetime.P3.y));
        block.SetInt("speedCurveType", static_cast<int32_t>(config.SpeedOverLifetime.Type));

        block.SetVec4("alphaCurveBezier", glm::vec4(config.AlphaOverLifetime.P0.y, config.AlphaOverLifetime.P1.y, config.AlphaOverLifetime.P2.y, config.AlphaOverLifetime.P3.y));
        block.SetInt("alphaCurveType", static_cast<int32_t>(config.AlphaOverLifetime.Type));

        auto writeCurve = [&](const char* prefix, const FloatCurve& curve) {
            const auto name = std::string(prefix);
            block.SetVec4(name + "P01", glm::vec4(curve.P0, curve.P1));
            block.SetVec4(name + "P23", glm::vec4(curve.P2, curve.P3));
            for (const auto& key : curve.Keyframes) {
                auto child = std::make_shared<AssetBlock>();
                child->Type = name + "Key";
                child->SetFloat("time", key.Time);
                child->SetFloat("value", key.Value);
                block.Children.push_back(child);
            }
        };
        writeCurve("SizeCurve", config.SizeOverLifetime);
        writeCurve("SpeedCurve", config.SpeedOverLifetime);
        writeCurve("AlphaCurve", config.AlphaOverLifetime);

        block.SetVec4("particleStartColor", config.StartColor);
        block.SetVec4("startColor", config.ColorOverLifetime.StartColor);
        block.SetVec4("endColor", config.ColorOverLifetime.EndColor);

        block.SetUInt("textureRows", config.TextureRows);
        block.SetUInt("textureCols", config.TextureCols);
        block.SetUInt("totalFrames", config.TotalFrames);
        block.SetFloat("animationCycles", config.AnimationCycles);
        block.SetBool("subFrameBlending", config.SubFrameBlending);
        block.SetString("flipbookLoopMode", config.FlipbookLoopMode == ParticleFlipbookLoopMode::Clamp ? "Clamp" : "Wrap");
        block.SetBool("castShadows", config.CastShadows);
        block.SetBool("enable3DOrientation", config.Enable3DOrientation);
        if (config.StartScale3D != glm::vec3(1.0f)) {
            block.SetVec3("startScale3D", config.StartScale3D);
        }
        if (config.StartRotation3DEuler != glm::vec3(0.0f)) {
            block.SetVec3("startRotation3DEuler", config.StartRotation3DEuler);
        }
        if (config.AngularVelocity3D != glm::vec3(0.0f)) {
            block.SetVec3("angularVelocity3D", config.AngularVelocity3D);
        }
        {
            auto rBlock = std::make_shared<AssetBlock>();
            rBlock->Type = "Ribbon";
            rBlock->SetFloat("width", config.Ribbon.Width);
            rBlock->SetFloat("minVertexDistance", config.Ribbon.MinVertexDistance);
            rBlock->SetFloat("maxLifetime", config.Ribbon.MaxLifetime);
            rBlock->SetUInt("maxNodesPerTrail", config.Ribbon.MaxNodesPerTrail);
            rBlock->SetFloat("maxMiterRatio", config.Ribbon.MaxMiterRatio);
            rBlock->SetFloat("uvTileLength", config.Ribbon.UVTileLength);
            rBlock->SetString("uvMode", config.Ribbon.UVMode == VFXRibbonUVMode::Wrap ? "Wrap" : "Stretch");
            rBlock->SetString("alignment", config.Ribbon.Alignment == VFXRibbonAlignment::Axial ? "Axial" : "CameraFacing");
            rBlock->SetVec3("axialAxis", config.Ribbon.AxialAxis);
            rBlock->SetBool("taperTailWidth", config.Ribbon.TaperTailWidth);
            rBlock->SetBool("fadeTailAlpha", config.Ribbon.FadeTailAlpha);
            block.Children.push_back(std::move(rBlock));
        }

        block.SetString("blendMode", BlendModeToString(config.BlendMode));
        block.SetString("simulationSpace", SimSpaceToString(config.SimulationSpace));
        block.SetString("orientation", OrientationToString(config.Orientation));
        if (config.Orientation == ParticleOrientation::CustomAxis) {
            block.SetVec3("customAxis", config.CustomAxis);
        }
        block.SetFloat("velocityStretch", config.VelocityStretch);
        if (config.SortLayer != 0) block.SetInt("sortLayer", config.SortLayer);
        if (config.SortOrder != 0) block.SetInt("sortOrder", config.SortOrder);
        if (config.IncludeInReflectionCaptures) block.SetBool("includeInReflectionCaptures", true);

        block.SetBool("lightingEnabled", config.LightingEnabled);
        block.SetString("shadingModel", ShadingModelToString(config.ShadingModel));
        block.SetFloat("wrapLighting", config.WrapLighting);
        block.SetFloat("scatteringFactor", config.ScatteringFactor);
        block.SetFloat("normalMapStrength", config.NormalMapStrength);
        block.SetBool("nearFadeEnabled", config.NearFadeEnabled);
        block.SetFloat("nearFadeStart", config.NearFadeStart);
        block.SetFloat("nearFadeEnd", config.NearFadeEnd);
        block.SetBool("farFadeEnabled", config.FarFadeEnabled);
        block.SetFloat("farFadeStart", config.FarFadeStart);
        block.SetFloat("farFadeEnd", config.FarFadeEnd);
        block.SetFloat("softnessDistance", config.SoftnessDistance);
        block.SetBool("curlNoiseEnabled", config.CurlNoise.Enabled);
        block.SetFloat("curlNoiseFrequency", config.CurlNoise.Frequency);
        block.SetFloat("curlNoiseStrength", config.CurlNoise.Strength);
        block.SetUInt("curlNoiseOctaves", config.CurlNoise.Octaves);
        block.SetFloat("curlNoiseLacunarity", config.CurlNoise.Lacunarity);
        block.SetFloat("curlNoisePersistence", config.CurlNoise.Persistence);
        block.SetVec3("curlNoiseScroll", config.CurlNoise.ScrollSpeed);
        block.SetVec3("wind", config.Wind);
        block.SetFloat("windInfluence", config.WindInfluence);
        block.SetBool("followSceneWind", config.FollowSceneWind);
        block.SetFloat("buoyancy", config.Buoyancy);
        block.SetBool("useVelocityOverLifetime", config.UseVelocityOverLifetime);
        block.SetBool("velocityOverLifetimeLocalSpace", config.VelocityOverLifetimeLocalSpace);
        block.SetBool("useForceOverLifetime", config.UseForceOverLifetime);
        block.SetBool("forceOverLifetimeLocalSpace", config.ForceOverLifetimeLocalSpace);
        block.SetBool("orbitalVelocityEnabled", config.OrbitalVelocityEnabled);
        block.SetVec3("orbitalVelocity", config.OrbitalVelocity);
        block.SetVec3("orbitalCenterOffset", config.OrbitalCenterOffset);
        block.SetFloat("orbitalRadialVelocity", config.OrbitalRadialVelocity);
        block.SetBool("collisionEnabled", config.Collision.Enabled);
        block.SetInt("collisionMode", static_cast<int32_t>(config.Collision.CollisionMode));
        block.SetFloat("collisionRestitution", config.Collision.Restitution);
        block.SetFloat("collisionFriction", config.Collision.Friction);
        block.SetBool("killOnCollision", config.Collision.KillOnCollision);
        block.SetFloat("minBounceSpeed", config.Collision.MinBounceSpeed);
        block.SetFloat("particleRadius", config.Collision.ParticleRadius);
        block.SetFloat("floorHeight", config.Collision.FloorHeight);
        block.SetBool("floorKill", config.Collision.FloorKill);
        block.SetBool("primitivesInLocalSpace", config.Collision.PrimitivesInLocalSpace);
        block.SetString("collisionLayerMask", std::to_string(config.Collision.CollisionLayerMask));
        block.SetBool("ignoreTriggers", config.Collision.IgnoreTriggers);
        block.SetBool("ignoreOwnerBody", config.Collision.IgnoreOwnerBody);
        block.SetBool("useSphereCast", config.Collision.UseSphereCast);
        block.SetUInt("maxQueriesPerTick", config.Collision.MaxQueriesPerTick);
        block.SetBool("useSizeDistribution", config.UseSizeDistribution);
        block.SetBool("useSpeedDistribution", config.UseSpeedDistribution);
        block.SetBool("useAlphaDistribution", config.UseAlphaDistribution);
        block.SetBool("useLinearColorGradient", config.UseLinearColorGradient);

        for (const auto& plane : config.Collision.Planes) {
            auto child = std::make_shared<AssetBlock>();
            child->Type = "CollisionPlane";
            child->SetVec3("normal", plane.Normal);
            child->SetFloat("distance", plane.Distance);
            child->SetFloat("restitution", plane.Restitution);
            child->SetFloat("friction", plane.Friction);
            child->SetBool("kill", plane.KillOnCollision);
            block.Children.push_back(child);
        }
        for (const auto& box : config.Collision.Boxes) {
            auto child = std::make_shared<AssetBlock>();
            child->Type = "CollisionBox";
            child->SetVec3("min", box.Min);
            child->SetVec3("max", box.Max);
            child->SetBool("inside", box.CollideInside);
            child->SetFloat("restitution", box.Restitution);
            child->SetFloat("friction", box.Friction);
            child->SetBool("kill", box.KillOnCollision);
            block.Children.push_back(child);
        }
        for (const auto& sphere : config.Collision.Spheres) {
            auto child = std::make_shared<AssetBlock>();
            child->Type = "CollisionSphere";
            child->SetVec3("center", sphere.Center);
            child->SetFloat("radius", sphere.Radius);
            child->SetBool("inside", sphere.CollideInside);
            child->SetFloat("restitution", sphere.Restitution);
            child->SetFloat("friction", sphere.Friction);
            child->SetBool("kill", sphere.KillOnCollision);
            block.Children.push_back(child);
        }
        for (const auto& field : config.ForceFields) {
            auto child = std::make_shared<AssetBlock>();
            child->Type = "ForceField";
            child->SetInt("type", static_cast<int>(field.Type));
            child->SetInt("falloff", static_cast<int>(field.Falloff));
            child->SetVec3("position", field.Position);
            child->SetVec3("direction", field.Direction);
            child->SetFloat("strength", field.Strength);
            child->SetFloat("radius", field.Radius);
            child->SetFloat("falloffExponent", field.FalloffExponent);
            child->SetFloat("suction", field.RadialSuction);
            child->SetFloat("lift", field.AxialLift);
            child->SetFloat("windInfluence", field.WindInfluence);
            child->SetFloat("gustFrequency", field.GustFrequency);
            child->SetFloat("gustAmplitude", field.GustAmplitude);
            block.Children.push_back(child);
        }

        for (const auto& burst : config.Bursts) {
            auto bBlock = std::make_shared<AssetBlock>();
            bBlock->Type = "Burst";
            bBlock->SetFloat("time", burst.Time);
            bBlock->SetUInt("minCount", burst.MinCount);
            bBlock->SetUInt("maxCount", burst.MaxCount);
            bBlock->SetUInt("cycles", burst.Cycles);
            bBlock->SetFloat("interval", burst.Interval);
            bBlock->SetFloat("probability", burst.Probability);
            block.Children.push_back(bBlock);
        }

        for (const auto& sub : config.SubEmitters) {
            auto sBlock = std::make_shared<AssetBlock>();
            sBlock->Type = "SubEmitter";
            sBlock->SetString("trigger", sub.Trigger == SubEmitterTrigger::Birth ? "Birth" : (sub.Trigger == SubEmitterTrigger::Death ? "Death" : "Collision"));
            sBlock->SetString("target", sub.TargetEmitterName);
            sBlock->SetUInt("emitCount", sub.EmitCount);
            sBlock->SetFloat("probability", sub.Probability);
            sBlock->SetBool("inheritColor", sub.InheritColor);
            sBlock->SetBool("inheritVelocity", sub.InheritVelocity);
            sBlock->SetFloat("velocityInheritance", sub.VelocityInheritance);
            block.Children.push_back(sBlock);
        }

        for (const auto& ck : config.ColorOverLifetime.ColorKeys) {
            auto ckBlock = std::make_shared<AssetBlock>();
            ckBlock->Type = "ColorKey";
            ckBlock->SetFloat("time", ck.Time);
            ckBlock->SetVec3("color", ck.Color);
            block.Children.push_back(ckBlock);
        }
        for (const auto& ak : config.ColorOverLifetime.AlphaKeys) {
            auto akBlock = std::make_shared<AssetBlock>();
            akBlock->Type = "AlphaKey";
            akBlock->SetFloat("time", ak.Time);
            akBlock->SetFloat("alpha", ak.Alpha);
            block.Children.push_back(akBlock);
        }

        auto writeDistribution = [&](const char* slotName, const VFXFloatDistribution& dist) {
            auto dBlock = std::make_shared<AssetBlock>();
            dBlock->Type = "ScalarDistribution";
            dBlock->SetString("slot", slotName);
            dBlock->SetInt("mode", static_cast<int32_t>(dist.Mode));
            dBlock->SetFloat("constantValue", dist.ConstantValue);
            dBlock->SetFloat("minValue", dist.MinValue);
            dBlock->SetFloat("maxValue", dist.MaxValue);
            auto writeCurveKeys = [&](const char* blockType, const VFXScalarCurve& curve) {
                for (const auto& k : curve.Keys) {
                    auto kBlock = std::make_shared<AssetBlock>();
                    kBlock->Type = blockType;
                    kBlock->SetFloat("time", k.Time);
                    kBlock->SetFloat("value", k.Value);
                    kBlock->SetFloat("inTangent", k.InTangent);
                    kBlock->SetFloat("outTangent", k.OutTangent);
                    kBlock->SetInt("interp", static_cast<int32_t>(k.Mode));
                    dBlock->Children.push_back(std::move(kBlock));
                }
            };
            writeCurveKeys("MinKey", dist.MinCurve);
            writeCurveKeys("MaxKey", dist.MaxCurve);
            block.Children.push_back(std::move(dBlock));
        };
        writeDistribution("size", config.SizeDistribution);
        writeDistribution("speed", config.SpeedDistribution);
        writeDistribution("alpha", config.AlphaDistribution);

        auto writeAxisCurve = [&](const char* slotName, const VFXScalarCurve& curve) {
            auto aBlock = std::make_shared<AssetBlock>();
            aBlock->Type = "AxisCurve";
            aBlock->SetString("slot", slotName);
            for (const auto& k : curve.Keys) {
                auto kBlock = std::make_shared<AssetBlock>();
                kBlock->Type = "CurveKey";
                kBlock->SetFloat("time", k.Time);
                kBlock->SetFloat("value", k.Value);
                kBlock->SetFloat("inTangent", k.InTangent);
                kBlock->SetFloat("outTangent", k.OutTangent);
                kBlock->SetInt("interp", static_cast<int32_t>(k.Mode));
                aBlock->Children.push_back(std::move(kBlock));
            }
            block.Children.push_back(std::move(aBlock));
        };
        writeAxisCurve("velX", config.VelocityOverLifetimeX);
        writeAxisCurve("velY", config.VelocityOverLifetimeY);
        writeAxisCurve("velZ", config.VelocityOverLifetimeZ);
        writeAxisCurve("forceX", config.ForceOverLifetimeX);
        writeAxisCurve("forceY", config.ForceOverLifetimeY);
        writeAxisCurve("forceZ", config.ForceOverLifetimeZ);

        {
            auto lgBlock = std::make_shared<AssetBlock>();
            lgBlock->Type = "LinearColorGradient";
            for (const auto& cs : config.LinearColorGradient.ColorStops) {
                auto cBlock = std::make_shared<AssetBlock>();
                cBlock->Type = "ColorStop";
                cBlock->SetFloat("time", cs.Time);
                cBlock->SetVec3("linearRGB", cs.LinearRGB);
                lgBlock->Children.push_back(std::move(cBlock));
            }
            for (const auto& as : config.LinearColorGradient.AlphaStops) {
                auto aBlock = std::make_shared<AssetBlock>();
                aBlock->Type = "AlphaStop";
                aBlock->SetFloat("time", as.Time);
                aBlock->SetFloat("alpha", as.Alpha);
                lgBlock->Children.push_back(std::move(aBlock));
            }
            block.Children.push_back(std::move(lgBlock));
        }
    }

    bool ParticleEffectSerializer::ReadEmitterConfig(const AssetBlock& block,
                                                     ParticleEmitterConfig& outConfig,
                                                     std::vector<VFXDiagnostic>* outDiagnostics) {
        (void)outDiagnostics;
        outConfig.StartColor = block.GetVec4("particleStartColor", glm::vec4(1));
        outConfig.Name = block.GetString("name", outConfig.Name);
        outConfig.Modules.Emission = block.GetBool("moduleEmission", true);
        outConfig.Modules.Shape = block.GetBool("moduleShape", true);
        outConfig.Modules.Size = block.GetBool("moduleSize", true);
        outConfig.Modules.Speed = block.GetBool("moduleSpeed", true);
        outConfig.Modules.Color = block.GetBool("moduleColor", true);
        outConfig.Modules.Alpha = block.GetBool("moduleAlpha", true);
        outConfig.Modules.Rotation = block.GetBool("moduleRotation", true);
        outConfig.Modules.Forces = block.GetBool("moduleForces", true);
        outConfig.Modules.TextureSheet = block.GetBool("moduleTextureSheet", true);
        outConfig.Modules.SubEmitters = block.GetBool("moduleSubEmitters", true);

        outConfig.MaxParticles = block.GetUInt("maxParticles", outConfig.MaxParticles);
        outConfig.EmissionRate = block.GetFloat("emissionRate", outConfig.EmissionRate);
        outConfig.RateOverDistance = block.GetFloat("rateOverDistance", outConfig.RateOverDistance);
        outConfig.TeleportThreshold = block.GetFloat("teleportThreshold", outConfig.TeleportThreshold);
        outConfig.StartDelay = block.GetFloat("startDelay", outConfig.StartDelay);
        outConfig.PrewarmTime = block.GetFloat("prewarmTime", outConfig.PrewarmTime);
        outConfig.EmitterVelocityInheritance = block.GetFloat("emitterVelocityInheritance", outConfig.EmitterVelocityInheritance);
        outConfig.Duration = block.GetFloat("duration", outConfig.Duration);
        outConfig.Looping = block.GetBool("looping", outConfig.Looping);
        outConfig.PlayOnAwake = block.GetBool("playOnAwake", outConfig.PlayOnAwake);
        if (block.HasProperty("materialRef")) {
            outConfig.MaterialPath = block.GetString("materialRef", outConfig.MaterialPath);
        } else {
            outConfig.MaterialPath = block.GetString("material", outConfig.MaterialPath);
        }
        if (block.HasProperty("materialAsset")) {
            try {
                outConfig.MaterialAsset = std::stoull(block.GetString("materialAsset", "0"));
            } catch (const std::exception&) {
                return false;
            }
        }

        outConfig.BurstCount = block.GetUInt("burstCount", outConfig.BurstCount);
        outConfig.BurstInterval = block.GetFloat("burstInterval", outConfig.BurstInterval);

        if (block.HasProperty("lifetime")) {
            outConfig.Lifetime = ParseFloatRange(block, "lifetime", outConfig.Lifetime);
        }
        if (block.HasProperty("speed")) {
            outConfig.InitialSpeed = ParseFloatRange(block, "speed", outConfig.InitialSpeed);
        } else if (block.HasProperty("initialSpeed")) {
            outConfig.InitialSpeed = ParseFloatRange(block, "initialSpeed", outConfig.InitialSpeed);
        }

        outConfig.ConstantAcceleration = block.GetVec3("acceleration", outConfig.ConstantAcceleration);
        outConfig.GravityModifier = block.GetFloat("gravityModifier", outConfig.GravityModifier);
        outConfig.Drag = block.GetFloat("drag", outConfig.Drag);

        if (block.HasProperty("shape")) {
            outConfig.Shape.Type = StringToShapeType(block.GetString("shape"));
        }
        outConfig.Shape.Radius = block.GetFloat("radius", outConfig.Shape.Radius);
        outConfig.Shape.ConeAngle = block.GetFloat("coneAngle", outConfig.Shape.ConeAngle);
        outConfig.Shape.BoxExtents = block.GetVec3("boxExtents", outConfig.Shape.BoxExtents);
        outConfig.Shape.LineLength = block.GetFloat("lineLength", outConfig.Shape.LineLength);
        outConfig.Shape.SurfaceOnly = block.GetBool("surfaceOnly", outConfig.Shape.SurfaceOnly);
        outConfig.Shape.Direction = block.GetVec3("direction", outConfig.Shape.Direction);
        if (block.HasProperty("meshRef")) {
            outConfig.Shape.MeshPath = block.GetString("meshRef");
        } else if (block.HasProperty("meshPath")) {
            outConfig.Shape.MeshPath = block.GetString("meshPath");
        }

        if (block.HasProperty("startSize")) {
            outConfig.StartSize = ParseFloatRange(block, "startSize", outConfig.StartSize);
        }
        if (block.HasProperty("endSize")) {
            outConfig.EndSize = ParseFloatRange(block, "endSize", outConfig.EndSize);
        }
        if (block.HasProperty("startRotation")) {
            outConfig.StartRotation = ParseFloatRange(block, "startRotation", outConfig.StartRotation);
        }
        if (block.HasProperty("angularVelocity")) {
            outConfig.AngularVelocity = ParseFloatRange(block, "angularVelocity", outConfig.AngularVelocity);
        }

        if (block.HasProperty("sizeCurveBezier")) {
            glm::vec4 b = block.GetVec4("sizeCurveBezier", glm::vec4(1.0f, 1.0f, 0.5f, 0.0f));
            outConfig.SizeOverLifetime.SetCubicBezier(b.x, b.y, b.z, b.w);
            if (block.HasProperty("sizeCurveType")) {
                outConfig.SizeOverLifetime.Type = static_cast<CurveType>(block.GetInt("sizeCurveType", 0));
            }
        }
        if (block.HasProperty("speedCurveBezier")) {
            glm::vec4 b = block.GetVec4("speedCurveBezier", glm::vec4(1.0f, 1.0f, 1.0f, 1.0f));
            outConfig.SpeedOverLifetime.SetCubicBezier(b.x, b.y, b.z, b.w);
            if (block.HasProperty("speedCurveType")) {
                outConfig.SpeedOverLifetime.Type = static_cast<CurveType>(block.GetInt("speedCurveType", 0));
            }
        }
        if (block.HasProperty("alphaCurveBezier")) {
            glm::vec4 b = block.GetVec4("alphaCurveBezier", glm::vec4(1.0f, 1.0f, 1.0f, 1.0f));
            outConfig.AlphaOverLifetime.SetCubicBezier(b.x, b.y, b.z, b.w);
            if (block.HasProperty("alphaCurveType")) {
                outConfig.AlphaOverLifetime.Type = static_cast<CurveType>(block.GetInt("alphaCurveType", 0));
            }
        }

        auto readCurve = [&](const char* prefix, FloatCurve& curve) {
            const auto name = std::string(prefix);
            const auto a = block.GetVec4(name + "P01", glm::vec4(curve.P0, curve.P1));
            const auto b = block.GetVec4(name + "P23", glm::vec4(curve.P2, curve.P3));
            curve.P0 = {a.x, a.y};
            curve.P1 = {a.z, a.w};
            curve.P2 = {b.x, b.y};
            curve.P3 = {b.z, b.w};
            curve.Keyframes.clear();
            for (const auto& child : block.Children)
                if (child && child->Type == name + "Key")
                    curve.Keyframes.push_back({child->GetFloat("time", 0), child->GetFloat("value", 1)});
            std::stable_sort(curve.Keyframes.begin(), curve.Keyframes.end(),
                             [](const auto& x, const auto& y) { return x.Time < y.Time; });
        };
        readCurve("SizeCurve", outConfig.SizeOverLifetime);
        readCurve("SpeedCurve", outConfig.SpeedOverLifetime);
        readCurve("AlphaCurve", outConfig.AlphaOverLifetime);

        if (block.HasProperty("startColor")) {
            outConfig.ColorOverLifetime.StartColor = block.GetVec4("startColor", outConfig.ColorOverLifetime.StartColor);
        }
        if (block.HasProperty("endColor")) {
            outConfig.ColorOverLifetime.EndColor = block.GetVec4("endColor", outConfig.ColorOverLifetime.EndColor);
        }

        outConfig.TextureRows = block.GetUInt("textureRows", outConfig.TextureRows);
        outConfig.TextureCols = block.GetUInt("textureCols", outConfig.TextureCols);
        outConfig.TotalFrames = block.GetUInt("totalFrames", outConfig.TotalFrames);
        outConfig.AnimationCycles = block.GetFloat("animationCycles", outConfig.AnimationCycles);
        outConfig.SubFrameBlending = block.GetBool("subFrameBlending", outConfig.SubFrameBlending);
        outConfig.FlipbookLoopMode = (block.GetString("flipbookLoopMode", "Wrap") == "Clamp")
            ? ParticleFlipbookLoopMode::Clamp
            : ParticleFlipbookLoopMode::Wrap;
        outConfig.CastShadows = block.GetBool("castShadows", outConfig.CastShadows);
        outConfig.Enable3DOrientation = block.GetBool("enable3DOrientation", outConfig.Enable3DOrientation);
        outConfig.StartScale3D = block.GetVec3("startScale3D", outConfig.StartScale3D);
        outConfig.StartRotation3DEuler = block.GetVec3("startRotation3DEuler", outConfig.StartRotation3DEuler);
        outConfig.AngularVelocity3D = block.GetVec3("angularVelocity3D", outConfig.AngularVelocity3D);
        outConfig.UseSizeDistribution = block.GetBool("useSizeDistribution", false);
        outConfig.UseSpeedDistribution = block.GetBool("useSpeedDistribution", false);
        outConfig.UseAlphaDistribution = block.GetBool("useAlphaDistribution", false);
        outConfig.UseLinearColorGradient = block.GetBool("useLinearColorGradient", false);

        if (block.HasProperty("blendMode")) {
            outConfig.BlendMode = StringToBlendMode(block.GetString("blendMode"));
        }
        if (block.HasProperty("simulationSpace")) {
            outConfig.SimulationSpace = StringToSimSpace(block.GetString("simulationSpace"));
        }
        if (block.HasProperty("orientation")) {
            outConfig.Orientation = StringToOrientation(block.GetString("orientation"));
        }
        outConfig.CustomAxis = block.GetVec3("customAxis", outConfig.CustomAxis);
        outConfig.VelocityStretch = block.GetFloat("velocityStretch", outConfig.VelocityStretch);
        outConfig.SortLayer = block.GetInt("sortLayer", outConfig.SortLayer);
        outConfig.SortOrder = block.GetInt("sortOrder", outConfig.SortOrder);
        outConfig.IncludeInReflectionCaptures = block.GetBool("includeInReflectionCaptures", outConfig.IncludeInReflectionCaptures);

        outConfig.LightingEnabled = block.GetBool("lightingEnabled", outConfig.LightingEnabled);
        if (block.HasProperty("shadingModel")) {
            outConfig.ShadingModel = StringToShadingModel(block.GetString("shadingModel"));
        }
        outConfig.WrapLighting = block.GetFloat("wrapLighting", outConfig.WrapLighting);
        outConfig.ScatteringFactor = block.GetFloat("scatteringFactor", outConfig.ScatteringFactor);
        outConfig.NormalMapStrength = block.GetFloat("normalMapStrength", outConfig.NormalMapStrength);

        outConfig.NearFadeEnabled = block.GetBool("nearFadeEnabled", outConfig.NearFadeEnabled);
        outConfig.NearFadeStart = block.GetFloat("nearFadeStart", outConfig.NearFadeStart);
        outConfig.NearFadeEnd = block.GetFloat("nearFadeEnd", outConfig.NearFadeEnd);
        outConfig.FarFadeEnabled = block.GetBool("farFadeEnabled", outConfig.FarFadeEnabled);
        outConfig.FarFadeStart = block.GetFloat("farFadeStart", outConfig.FarFadeStart);
        outConfig.FarFadeEnd = block.GetFloat("farFadeEnd", outConfig.FarFadeEnd);
        outConfig.SoftnessDistance = block.GetFloat("softnessDistance", outConfig.SoftnessDistance);

        outConfig.CurlNoise.Enabled = block.GetBool("curlNoiseEnabled", outConfig.CurlNoise.Enabled);
        outConfig.CurlNoise.Frequency = block.GetFloat("curlNoiseFrequency", outConfig.CurlNoise.Frequency);
        outConfig.CurlNoise.Strength = block.GetFloat("curlNoiseStrength", outConfig.CurlNoise.Strength);
        outConfig.CurlNoise.Octaves = block.GetUInt("curlNoiseOctaves", outConfig.CurlNoise.Octaves);
        outConfig.CurlNoise.Lacunarity = block.GetFloat("curlNoiseLacunarity", outConfig.CurlNoise.Lacunarity);
        outConfig.CurlNoise.Persistence = block.GetFloat("curlNoisePersistence", outConfig.CurlNoise.Persistence);
        outConfig.CurlNoise.ScrollSpeed = block.GetVec3("curlNoiseScroll", outConfig.CurlNoise.ScrollSpeed);

        outConfig.Wind = block.GetVec3("wind", outConfig.Wind);
        outConfig.WindInfluence = block.GetFloat("windInfluence", outConfig.WindInfluence);
        outConfig.FollowSceneWind = block.GetBool("followSceneWind", outConfig.FollowSceneWind);
        outConfig.Buoyancy = block.GetFloat("buoyancy", outConfig.Buoyancy);
        outConfig.UseVelocityOverLifetime = block.GetBool("useVelocityOverLifetime", outConfig.UseVelocityOverLifetime);
        outConfig.VelocityOverLifetimeLocalSpace = block.GetBool("velocityOverLifetimeLocalSpace", outConfig.VelocityOverLifetimeLocalSpace);
        outConfig.UseForceOverLifetime = block.GetBool("useForceOverLifetime", outConfig.UseForceOverLifetime);
        outConfig.ForceOverLifetimeLocalSpace = block.GetBool("forceOverLifetimeLocalSpace", outConfig.ForceOverLifetimeLocalSpace);
        outConfig.OrbitalVelocityEnabled = block.GetBool("orbitalVelocityEnabled", outConfig.OrbitalVelocityEnabled);
        outConfig.OrbitalVelocity = block.GetVec3("orbitalVelocity", outConfig.OrbitalVelocity);
        outConfig.OrbitalCenterOffset = block.GetVec3("orbitalCenterOffset", outConfig.OrbitalCenterOffset);
        outConfig.OrbitalRadialVelocity = block.GetFloat("orbitalRadialVelocity", outConfig.OrbitalRadialVelocity);

        outConfig.Collision.Enabled = block.GetBool("collisionEnabled", outConfig.Collision.Enabled);
        outConfig.Collision.Restitution = block.GetFloat("collisionRestitution", outConfig.Collision.Restitution);
        outConfig.Collision.Friction = block.GetFloat("collisionFriction", outConfig.Collision.Friction);
        outConfig.Collision.KillOnCollision = block.GetBool("killOnCollision", outConfig.Collision.KillOnCollision);
        if (block.HasProperty("collisionMode")) {
            outConfig.Collision.CollisionMode = static_cast<ParticleCollisionMode>(block.GetInt("collisionMode"));
        }
        outConfig.Collision.MinBounceSpeed = block.GetFloat("minBounceSpeed", outConfig.Collision.MinBounceSpeed);
        outConfig.Collision.ParticleRadius = block.GetFloat("particleRadius", outConfig.Collision.ParticleRadius);
        outConfig.Collision.FloorHeight = block.GetFloat("floorHeight", outConfig.Collision.FloorHeight);
        outConfig.Collision.FloorKill = block.GetBool("floorKill", outConfig.Collision.FloorKill);
        outConfig.Collision.PrimitivesInLocalSpace =
            block.GetBool("primitivesInLocalSpace", outConfig.Collision.PrimitivesInLocalSpace);
        if (block.HasProperty("collisionLayerMask")) {
            try {
                outConfig.Collision.CollisionLayerMask = std::stoull(block.GetString("collisionLayerMask", "18446744073709551615"));
            } catch (const std::exception&) {
                outConfig.Collision.CollisionLayerMask = 0xFFFFFFFFFFFFFFFFull;
            }
        }
        outConfig.Collision.IgnoreTriggers = block.GetBool("ignoreTriggers", outConfig.Collision.IgnoreTriggers);
        outConfig.Collision.IgnoreOwnerBody = block.GetBool("ignoreOwnerBody", outConfig.Collision.IgnoreOwnerBody);
        outConfig.Collision.UseSphereCast = block.GetBool("useSphereCast", outConfig.Collision.UseSphereCast);
        outConfig.Collision.MaxQueriesPerTick = block.GetUInt("maxQueriesPerTick", outConfig.Collision.MaxQueriesPerTick);
        outConfig.Collision.Planes.clear();
        outConfig.Collision.Boxes.clear();
        outConfig.Collision.Spheres.clear();

        outConfig.Bursts.clear();
        outConfig.ForceFields.clear();
        outConfig.SubEmitters.clear();
        outConfig.ColorOverLifetime.ColorKeys.clear();
        outConfig.ColorOverLifetime.AlphaKeys.clear();

        for (const auto& child : block.Children) {
            if (child->Type == "Burst") {
                ParticleBurst b;
                b.Time = child->GetFloat("time", 0.0f);
                b.MinCount = child->GetUInt("minCount", 30);
                b.MaxCount = child->GetUInt("maxCount", 30);
                b.Cycles = child->GetUInt("cycles", 1);
                b.Interval = child->GetFloat("interval", 0.0f);
                b.Probability = child->GetFloat("probability", 1.0f);
                b.Reset();
                outConfig.Bursts.push_back(b);
            } else if (child->Type == "ForceField") {
                ParticleForceField field;
                field.Type = static_cast<ForceFieldType>(child->GetInt("type", 0));
                field.Falloff = static_cast<ForceFieldFalloff>(child->GetInt("falloff", 1));
                field.Position = child->GetVec3("position", field.Position);
                field.Direction = child->GetVec3("direction", field.Direction);
                field.Strength = child->GetFloat("strength", field.Strength);
                field.Radius = child->GetFloat("radius", field.Radius);
                field.FalloffExponent = child->GetFloat("falloffExponent", field.FalloffExponent);
                field.RadialSuction = child->GetFloat("suction", field.RadialSuction);
                field.AxialLift = child->GetFloat("lift", field.AxialLift);
                field.WindInfluence = child->GetFloat("windInfluence", field.WindInfluence);
                field.GustFrequency = child->GetFloat("gustFrequency", field.GustFrequency);
                field.GustAmplitude = child->GetFloat("gustAmplitude", field.GustAmplitude);
                outConfig.ForceFields.push_back(field);
            } else if (child->Type == "SubEmitter") {
                SubEmitterConfig sub;
                std::string trigStr = child->GetString("trigger", "Collision");
                if (trigStr == "Birth") sub.Trigger = SubEmitterTrigger::Birth;
                else if (trigStr == "Death") sub.Trigger = SubEmitterTrigger::Death;
                else sub.Trigger = SubEmitterTrigger::Collision;
                sub.TargetEmitterName = child->GetString("target", "");
                sub.EmitCount = child->GetUInt("emitCount", 10);
                sub.Probability = child->GetFloat("probability", 1.0f);
                sub.InheritColor = child->GetBool("inheritColor", true);
                sub.InheritVelocity = child->GetBool("inheritVelocity", false);
                sub.VelocityInheritance = child->GetFloat("velocityInheritance", 1.0f);
                outConfig.SubEmitters.push_back(sub);
            } else if (child->Type == "ColorKey") {
                GradientColorKey ck;
                ck.Time = child->GetFloat("time", 0.0f);
                ck.Color = child->GetVec3("color", glm::vec3(1.0f));
                outConfig.ColorOverLifetime.ColorKeys.push_back(ck);
            } else if (child->Type == "AlphaKey") {
                GradientAlphaKey ak;
                ak.Time = child->GetFloat("time", 0.0f);
                ak.Alpha = child->GetFloat("alpha", 1.0f);
                outConfig.ColorOverLifetime.AlphaKeys.push_back(ak);
            } else if (child->Type == "CollisionPlane") {
                ParticleCollisionPlane plane;
                plane.Normal = child->GetVec3("normal", plane.Normal);
                plane.Distance = child->GetFloat("distance", plane.Distance);
                plane.Restitution = child->GetFloat("restitution", plane.Restitution);
                plane.Friction = child->GetFloat("friction", plane.Friction);
                plane.KillOnCollision = child->GetBool("kill", plane.KillOnCollision);
                outConfig.Collision.Planes.push_back(plane);
            } else if (child->Type == "CollisionBox") {
                ParticleCollisionBox box;
                box.Min = child->GetVec3("min", box.Min);
                box.Max = child->GetVec3("max", box.Max);
                box.CollideInside = child->GetBool("inside", box.CollideInside);
                box.Restitution = child->GetFloat("restitution", box.Restitution);
                box.Friction = child->GetFloat("friction", box.Friction);
                box.KillOnCollision = child->GetBool("kill", box.KillOnCollision);
                outConfig.Collision.Boxes.push_back(box);
            } else if (child->Type == "CollisionSphere") {
                ParticleCollisionSphere sphere;
                sphere.Center = child->GetVec3("center", sphere.Center);
                sphere.Radius = child->GetFloat("radius", sphere.Radius);
                sphere.CollideInside = child->GetBool("inside", sphere.CollideInside);
                sphere.Restitution = child->GetFloat("restitution", sphere.Restitution);
                sphere.Friction = child->GetFloat("friction", sphere.Friction);
                sphere.KillOnCollision = child->GetBool("kill", sphere.KillOnCollision);
                outConfig.Collision.Spheres.push_back(sphere);
            } else if (child->Type == "ScalarDistribution") {
                const std::string slot = child->GetString("slot", "");
                VFXFloatDistribution* targetDist = nullptr;
                if (slot == "size") targetDist = &outConfig.SizeDistribution;
                else if (slot == "speed") targetDist = &outConfig.SpeedDistribution;
                else if (slot == "alpha") targetDist = &outConfig.AlphaDistribution;
                if (targetDist) {
                    targetDist->Mode = static_cast<VFXDistributionMode>(
                        std::clamp(child->GetInt("mode", 0), 0, 3));
                    targetDist->ConstantValue = child->GetFloat("constantValue", 1.0f);
                    targetDist->MinValue = child->GetFloat("minValue", 1.0f);
                    targetDist->MaxValue = child->GetFloat("maxValue", 1.0f);
                    targetDist->MinCurve.Keys.clear();
                    targetDist->MaxCurve.Keys.clear();
                    for (const auto& kChild : child->Children) {
                        if (!kChild) continue;
                        VFXCurveKey k;
                        k.Time = kChild->GetFloat("time", 0.0f);
                        k.Value = kChild->GetFloat("value", 1.0f);
                        k.InTangent = kChild->GetFloat("inTangent", 0.0f);
                        k.OutTangent = kChild->GetFloat("outTangent", 0.0f);
                        k.Mode = static_cast<VFXCurveInterpolation>(
                            std::clamp(kChild->GetInt("interp", 1), 0, 2));
                        if (kChild->Type == "MinKey") targetDist->MinCurve.Keys.push_back(k);
                        else if (kChild->Type == "MaxKey") targetDist->MaxCurve.Keys.push_back(k);
                    }
                }
            } else if (child->Type == "AxisCurve") {
                const std::string slot = child->GetString("slot", "");
                VFXScalarCurve* targetCurve = nullptr;
                if (slot == "velX") targetCurve = &outConfig.VelocityOverLifetimeX;
                else if (slot == "velY") targetCurve = &outConfig.VelocityOverLifetimeY;
                else if (slot == "velZ") targetCurve = &outConfig.VelocityOverLifetimeZ;
                else if (slot == "forceX") targetCurve = &outConfig.ForceOverLifetimeX;
                else if (slot == "forceY") targetCurve = &outConfig.ForceOverLifetimeY;
                else if (slot == "forceZ") targetCurve = &outConfig.ForceOverLifetimeZ;
                if (targetCurve) {
                    targetCurve->Keys.clear();
                    for (const auto& kChild : child->Children) {
                        if (!kChild || kChild->Type != "CurveKey") continue;
                        VFXCurveKey k;
                        k.Time = kChild->GetFloat("time", 0.0f);
                        k.Value = kChild->GetFloat("value", 0.0f);
                        k.InTangent = kChild->GetFloat("inTangent", 0.0f);
                        k.OutTangent = kChild->GetFloat("outTangent", 0.0f);
                        k.Mode = static_cast<VFXCurveInterpolation>(
                            std::clamp(kChild->GetInt("interp", 1), 0, 2));
                        targetCurve->Keys.push_back(k);
                    }
                }
            } else if (child->Type == "LinearColorGradient") {
                outConfig.LinearColorGradient.ColorStops.clear();
                outConfig.LinearColorGradient.AlphaStops.clear();
                for (const auto& gChild : child->Children) {
                    if (!gChild) continue;
                    if (gChild->Type == "ColorStop") {
                        outConfig.LinearColorGradient.ColorStops.push_back({
                            gChild->GetFloat("time", 0.0f),
                            gChild->GetVec3("linearRGB", glm::vec3(1.0f))
                        });
                    } else if (gChild->Type == "AlphaStop") {
                        outConfig.LinearColorGradient.AlphaStops.push_back({
                            gChild->GetFloat("time", 0.0f),
                            gChild->GetFloat("alpha", 1.0f)
                        });
                    }
                }
            } else if (child->Type == "Ribbon") {
                outConfig.Ribbon.Width = child->GetFloat("width", outConfig.Ribbon.Width);
                outConfig.Ribbon.MinVertexDistance = child->GetFloat("minVertexDistance", outConfig.Ribbon.MinVertexDistance);
                outConfig.Ribbon.MaxLifetime = child->GetFloat("maxLifetime", outConfig.Ribbon.MaxLifetime);
                outConfig.Ribbon.MaxNodesPerTrail = child->GetUInt("maxNodesPerTrail", outConfig.Ribbon.MaxNodesPerTrail);
                outConfig.Ribbon.MaxMiterRatio = child->GetFloat("maxMiterRatio", outConfig.Ribbon.MaxMiterRatio);
                outConfig.Ribbon.UVTileLength = child->GetFloat("uvTileLength", outConfig.Ribbon.UVTileLength);
                outConfig.Ribbon.UVMode = (child->GetString("uvMode", "Stretch") == "Wrap")
                    ? VFXRibbonUVMode::Wrap : VFXRibbonUVMode::Stretch;
                outConfig.Ribbon.Alignment = (child->GetString("alignment", "CameraFacing") == "Axial")
                    ? VFXRibbonAlignment::Axial : VFXRibbonAlignment::CameraFacing;
                outConfig.Ribbon.AxialAxis = child->GetVec3("axialAxis", outConfig.Ribbon.AxialAxis);
                outConfig.Ribbon.TaperTailWidth = child->GetBool("taperTailWidth", outConfig.Ribbon.TaperTailWidth);
                outConfig.Ribbon.FadeTailAlpha = child->GetBool("fadeTailAlpha", outConfig.Ribbon.FadeTailAlpha);
            }
        }

        std::stable_sort(outConfig.ColorOverLifetime.ColorKeys.begin(),
                         outConfig.ColorOverLifetime.ColorKeys.end(),
                         [](const auto& a, const auto& b) { return a.Time < b.Time; });
        std::stable_sort(outConfig.ColorOverLifetime.AlphaKeys.begin(),
                         outConfig.ColorOverLifetime.AlphaKeys.end(),
                         [](const auto& a, const auto& b) { return a.Time < b.Time; });
        return true;
    }

    void ParticleEffectSerializer::WriteEmitterBlock(AssetBlock& parentBlock, const EmitterDefinition& emitter) {
        auto eBlock = std::make_shared<AssetBlock>();
        eBlock->Type = "Emitter";
        eBlock->SetString("id", emitter.Id);
        eBlock->SetString("name", emitter.Name);
        eBlock->SetBool("enabled", emitter.Enabled);
        eBlock->SetBool("triggerOnly", emitter.TriggerOnly);
        eBlock->SetString("requestedRoute", ExecutionRouteToString(emitter.RequestedRoute));
        eBlock->SetString("outputKind", OutputKindToString(emitter.OutputKind));
        eBlock->SetInt("sortLayer", emitter.SortLayer);
        eBlock->SetInt("sortOrder", emitter.SortOrder);

        eBlock->SetVec3("translation", emitter.LocalTransform.Translation);
        eBlock->SetVec4("rotation", glm::vec4(emitter.LocalTransform.Rotation.w,
                                              emitter.LocalTransform.Rotation.x,
                                              emitter.LocalTransform.Rotation.y,
                                              emitter.LocalTransform.Rotation.z));
        eBlock->SetVec3("scale", emitter.LocalTransform.Scale);

        if (!emitter.Resources.TexturePath.empty()) {
            eBlock->SetString("textureRef", emitter.Resources.TexturePath);
        }
        eBlock->SetBool("useTexture", emitter.Resources.UseTexture);

        if (!emitter.Resources.NormalMapPath.empty()) {
            eBlock->SetString("normalMapRef", emitter.Resources.NormalMapPath);
        }
        eBlock->SetBool("useNormalMap", emitter.Resources.UseNormalMap);

        if (!emitter.Resources.MaterialPath.empty()) {
            eBlock->SetString("materialRef", emitter.Resources.MaterialPath);
        }
        if (emitter.MaterialAssetUUID != 0) {
            eBlock->SetString("materialAssetUUID", std::to_string(emitter.MaterialAssetUUID));
        }
        if (!emitter.MeshRef.empty()) {
            eBlock->SetString("meshRef", emitter.MeshRef);
        }
        if (!emitter.ShapeMeshRef.empty()) {
            eBlock->SetString("shapeMeshRef", emitter.ShapeMeshRef);
        }
        if (!emitter.ChildEffectRef.empty()) {
            eBlock->SetString("childEffectRef", emitter.ChildEffectRef);
        }

        auto cfgBlock = std::make_shared<AssetBlock>();
        cfgBlock->Type = "Config";
        WriteEmitterConfig(*cfgBlock, emitter.Config);
        eBlock->Children.push_back(cfgBlock);

        if (emitter.VisualGraph.Enabled || !emitter.VisualGraph.Nodes.empty() || !emitter.VisualGraph.Links.empty()) {
            auto vgBlock = std::make_shared<AssetBlock>();
            vgBlock->Type = "VisualGraph";
            vgBlock->SetBool("enabled", emitter.VisualGraph.Enabled);
            for (const auto& node : emitter.VisualGraph.Nodes) {
                auto nBlock = std::make_shared<AssetBlock>();
                nBlock->Type = "GraphNode";
                nBlock->SetString("id", node.NodeId);
                nBlock->SetString("kind", VFXGraphNodeKindToString(node.Kind));
                nBlock->SetString("stage", VFXGraphStageToString(node.Stage));
                if (!node.Label.empty()) {
                    nBlock->SetString("label", node.Label);
                }
                if (!node.ParamId.empty()) {
                    nBlock->SetString("paramId", node.ParamId);
                }
                nBlock->SetVec2("pos", node.EditorPosition);
                nBlock->SetInt("valueType", static_cast<int32_t>(node.ConstantValue.Type));
                nBlock->SetBool("constBool", node.ConstantValue.BoolVal);
                nBlock->SetInt("constInt", node.ConstantValue.IntVal);
                nBlock->SetVec4("constVec", node.ConstantValue.VecVal);
                vgBlock->Children.push_back(nBlock);
            }
            for (const auto& link : emitter.VisualGraph.Links) {
                auto lBlock = std::make_shared<AssetBlock>();
                lBlock->Type = "GraphLink";
                lBlock->SetString("id", link.LinkId);
                lBlock->SetString("fromNode", link.FromNodeId);
                lBlock->SetString("fromPin", link.FromPinId);
                lBlock->SetString("toNode", link.ToNodeId);
                lBlock->SetString("toPin", link.ToPinId);
                vgBlock->Children.push_back(lBlock);
            }
            eBlock->Children.push_back(vgBlock);
        }

        parentBlock.Children.push_back(eBlock);
    }

    bool ParticleEffectSerializer::ReadEmitterBlock(const AssetBlock& emitterBlock,
                                                    EmitterDefinition& outEmitter,
                                                    std::vector<VFXDiagnostic>* outDiagnostics) {
        outEmitter.Id = emitterBlock.GetString("id", "");
        if (outEmitter.Id.empty()) {
            if (outDiagnostics) {
                outDiagnostics->push_back({ VFXDiagnosticSeverity::Error, "MISSING_ID", "Emitter.id", "Emitter missing required non-empty ID" });
            }
            return false;
        }

        outEmitter.Name = emitterBlock.GetString("name", "Emitter");
        outEmitter.Enabled = emitterBlock.GetBool("enabled", true);
        outEmitter.TriggerOnly = emitterBlock.GetBool("triggerOnly", false);
        outEmitter.RequestedRoute = StringToExecutionRoute(emitterBlock.GetString("requestedRoute", "Auto"));
        outEmitter.OutputKind = StringToOutputKind(emitterBlock.GetString("outputKind", "Billboard"));
        outEmitter.SortLayer = emitterBlock.GetInt("sortLayer", 0);
        outEmitter.SortOrder = emitterBlock.GetInt("sortOrder", 0);

        outEmitter.LocalTransform.Translation = emitterBlock.GetVec3("translation", glm::vec3(0.0f));
        glm::vec4 rot = emitterBlock.GetVec4("rotation", glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
        outEmitter.LocalTransform.Rotation = glm::quat(rot.x, rot.y, rot.z, rot.w);
        outEmitter.LocalTransform.Scale = emitterBlock.GetVec3("scale", glm::vec3(1.0f));

        outEmitter.Resources.TexturePath = emitterBlock.HasProperty("textureRef")
            ? emitterBlock.GetString("textureRef", "")
            : emitterBlock.GetString("texture", "");
        outEmitter.Resources.UseTexture = emitterBlock.GetBool("useTexture", !outEmitter.Resources.TexturePath.empty());
        outEmitter.Resources.NormalMapPath = emitterBlock.HasProperty("normalMapRef")
            ? emitterBlock.GetString("normalMapRef", "")
            : emitterBlock.GetString("normalMap", "");
        outEmitter.Resources.UseNormalMap = emitterBlock.GetBool("useNormalMap", !outEmitter.Resources.NormalMapPath.empty());
        outEmitter.Resources.MaterialPath = emitterBlock.HasProperty("materialRef")
            ? emitterBlock.GetString("materialRef", "")
            : emitterBlock.GetString("material", "");
        if (emitterBlock.HasProperty("materialAssetUUID")) {
            try {
                outEmitter.MaterialAssetUUID = std::stoull(emitterBlock.GetString("materialAssetUUID", "0"));
            } catch (...) {
                outEmitter.MaterialAssetUUID = 0;
            }
        }
        outEmitter.MeshRef = emitterBlock.GetString("meshRef", "");
        outEmitter.ShapeMeshRef = emitterBlock.GetString("shapeMeshRef", "");
        outEmitter.ChildEffectRef = emitterBlock.GetString("childEffectRef", "");
        outEmitter.VisualGraph = VFXEmitterGraph{};

        bool ok = false;
        for (const auto& child : emitterBlock.Children) {
            if (child->Type == "Config") {
                ok = ReadEmitterConfig(*child, outEmitter.Config, outDiagnostics);
            } else if (child->Type == "VisualGraph") {
                outEmitter.VisualGraph.Enabled = child->GetBool("enabled", true);
                for (const auto& vgChild : child->Children) {
                    if (!vgChild) continue;
                    if (vgChild->Type == "GraphNode") {
                        VFXGraphNode node;
                        node.NodeId = vgChild->GetString("id", "");
                        node.Kind = StringToVFXGraphNodeKind(vgChild->GetString("kind", "Constant"));
                        node.Stage = StringToVFXGraphStage(vgChild->GetString("stage", "Update"));
                        node.Label = vgChild->GetString("label", "");
                        node.ParamId = vgChild->GetString("paramId", "");
                        node.EditorPosition = vgChild->GetVec2("pos", glm::vec2(0.0f));
                        node.ConstantValue.Type = static_cast<VFXValueType>(
                            std::clamp(vgChild->GetInt("valueType", 2), 0, static_cast<int32_t>(VFXValueType::Color)));
                        node.ConstantValue.BoolVal = vgChild->GetBool("constBool", false);
                        node.ConstantValue.IntVal = vgChild->GetInt("constInt", 0);
                        node.ConstantValue.VecVal = vgChild->GetVec4("constVec", glm::vec4(0.0f));
                        outEmitter.VisualGraph.Nodes.push_back(std::move(node));
                    } else if (vgChild->Type == "GraphLink") {
                        VFXGraphLink link;
                        link.LinkId = vgChild->GetString("id", "");
                        link.FromNodeId = vgChild->GetString("fromNode", "");
                        link.FromPinId = vgChild->GetString("fromPin", "");
                        link.ToNodeId = vgChild->GetString("toNode", "");
                        link.ToPinId = vgChild->GetString("toPin", "");
                        outEmitter.VisualGraph.Links.push_back(std::move(link));
                    }
                }
            }
        }
        if (!ok) {
            ok = ReadEmitterConfig(emitterBlock, outEmitter.Config, outDiagnostics);
        }
        return ok;
    }

    std::string ParticleEffectSerializer::Serialize(const ParticleEffectDefinition& effect) {
        return VFXAssetCodec::Serialize(effect);
    }

    bool ParticleEffectSerializer::Deserialize(std::string_view dslText,
                                               ParticleEffectDefinition& outEffect,
                                               std::vector<VFXDiagnostic>* outDiagnostics) {
        return VFXAssetCodec::Deserialize(dslText, outEffect, outDiagnostics);
    }

    bool ParticleEffectSerializer::SerializeToFile(const std::string& filePath,
                                                   const ParticleEffectDefinition& effect,
                                                   std::vector<VFXDiagnostic>* outDiagnostics) {
        return VFXAssetCodec::SaveToFile(filePath, effect, nullptr, outDiagnostics, false);
    }

    bool ParticleEffectSerializer::DeserializeFromFile(const std::string& filePath,
                                                       ParticleEffectDefinition& outEffect,
                                                       std::vector<VFXDiagnostic>* outDiagnostics) {
        return VFXAssetCodec::LoadFromFile(filePath, outEffect, nullptr, outDiagnostics, false);
    }

} // namespace Kite
