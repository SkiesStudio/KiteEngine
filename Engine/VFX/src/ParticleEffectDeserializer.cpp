#include "ParticleEffectSerializerInternal.hpp"

namespace Kite {
    using namespace VFXSerializerDetail;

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
        if (block.HasProperty("offscreenResolution")) {
            const std::string resStr = block.GetString("offscreenResolution", "Full");
            if (resStr == "Quarter") {
                outConfig.OffscreenResolution = VFXOffscreenResolution::Quarter;
            } else if (resStr == "Half") {
                outConfig.OffscreenResolution = VFXOffscreenResolution::Half;
            } else {
                outConfig.OffscreenResolution = VFXOffscreenResolution::Full;
            }
        }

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
        outConfig.FlowMapStrength = block.GetFloat("flowMapStrength", outConfig.FlowMapStrength);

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
        outConfig.Collision.DepthThickness = block.GetFloat("depthThickness", outConfig.Collision.DepthThickness);
        outConfig.Collision.EnableDepthCollision = block.GetBool("enableDepthCollision", outConfig.Collision.EnableDepthCollision);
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
            } else if (child->Type == "Beam") {
                outConfig.Beam.StartOffset = child->GetVec3("startOffset", outConfig.Beam.StartOffset);
                outConfig.Beam.EndOffset = child->GetVec3("endOffset", outConfig.Beam.EndOffset);
                outConfig.Beam.SegmentCount = child->GetUInt("segmentCount", outConfig.Beam.SegmentCount);
                outConfig.Beam.Width = child->GetFloat("width", outConfig.Beam.Width);
                outConfig.Beam.NoiseAmplitude = child->GetFloat("noiseAmplitude", outConfig.Beam.NoiseAmplitude);
                outConfig.Beam.NoiseFrequency = child->GetFloat("noiseFrequency", outConfig.Beam.NoiseFrequency);
                outConfig.Beam.NoiseScrollSpeed = child->GetFloat("noiseScrollSpeed", outConfig.Beam.NoiseScrollSpeed);
                outConfig.Beam.UVTileLength = child->GetFloat("uvTileLength", outConfig.Beam.UVTileLength);
                outConfig.Beam.UVMode = (child->GetString("uvMode", "Stretch") == "Wrap")
                    ? VFXRibbonUVMode::Wrap : VFXRibbonUVMode::Stretch;
                outConfig.Beam.Alignment = (child->GetString("alignment", "CameraFacing") == "Axial")
                    ? VFXRibbonAlignment::Axial : VFXRibbonAlignment::CameraFacing;
                outConfig.Beam.AxialAxis = child->GetVec3("axialAxis", outConfig.Beam.AxialAxis);
                outConfig.Beam.TaperEnds = child->GetBool("taperEnds", outConfig.Beam.TaperEnds);
                outConfig.Beam.UseParticleEndpoints = child->GetBool("useParticleEndpoints", outConfig.Beam.UseParticleEndpoints);
                outConfig.Beam.MaxParticleBeams = child->GetUInt("maxParticleBeams", outConfig.Beam.MaxParticleBeams);
            } else if (child->Type == "Decal") {
                if (child->HasProperty("materialRef")) {
                    outConfig.Decal.MaterialPath = child->GetString("materialRef", outConfig.Decal.MaterialPath);
                } else {
                    outConfig.Decal.MaterialPath = child->GetString("materialPath", outConfig.Decal.MaterialPath);
                }
                outConfig.Decal.BoxExtents = child->GetVec3("boxExtents", outConfig.Decal.BoxExtents);
                outConfig.Decal.Opacity = child->GetFloat("opacity", outConfig.Decal.Opacity);
                outConfig.Decal.Priority = child->GetInt("priority", outConfig.Decal.Priority);
                outConfig.Decal.SortOrder = child->GetInt("sortOrder", outConfig.Decal.SortOrder);
                outConfig.Decal.LayerMask = child->GetUInt("layerMask", outConfig.Decal.LayerMask);
                outConfig.Decal.ChannelMask = child->GetUInt("channelMask", outConfig.Decal.ChannelMask);
                outConfig.Decal.FadeDistance = child->GetFloat("fadeDistance", outConfig.Decal.FadeDistance);
                outConfig.Decal.FadeRange = child->GetFloat("fadeRange", outConfig.Decal.FadeRange);
                outConfig.Decal.AngleFadeStart = child->GetFloat("angleFadeStart", outConfig.Decal.AngleFadeStart);
                outConfig.Decal.AngleFadeEnd = child->GetFloat("angleFadeEnd", outConfig.Decal.AngleFadeEnd);
                outConfig.Decal.UVScale = child->GetVec2("uvScale", outConfig.Decal.UVScale);
                outConfig.Decal.UVOffset = child->GetVec2("uvOffset", outConfig.Decal.UVOffset);
                outConfig.Decal.AlignToVelocity = child->GetBool("alignToVelocity", outConfig.Decal.AlignToVelocity);
                outConfig.Decal.AffectStaticMeshes = child->GetBool("affectStaticMeshes", outConfig.Decal.AffectStaticMeshes);
                outConfig.Decal.AffectSkeletalMeshes = child->GetBool("affectSkeletalMeshes", outConfig.Decal.AffectSkeletalMeshes);
                outConfig.Decal.MaxDecalsPerEmitter = child->GetUInt("maxDecalsPerEmitter", outConfig.Decal.MaxDecalsPerEmitter);
            } else if (child->Type == "ParticleLight") {
                outConfig.ParticleLight.Enabled = child->GetBool("enabled", outConfig.ParticleLight.Enabled);
                outConfig.ParticleLight.Ratio = child->GetFloat("ratio", outConfig.ParticleLight.Ratio);
                outConfig.ParticleLight.MaxLightsPerEmitter =
                    child->GetUInt("maxLightsPerEmitter", outConfig.ParticleLight.MaxLightsPerEmitter);
                outConfig.ParticleLight.Range = child->GetFloat("range", outConfig.ParticleLight.Range);
                outConfig.ParticleLight.Intensity = child->GetFloat("intensity", outConfig.ParticleLight.Intensity);
                outConfig.ParticleLight.ColorTint = child->GetVec3("colorTint", outConfig.ParticleLight.ColorTint);
                outConfig.ParticleLight.UseParticleColor =
                    child->GetBool("useParticleColor", outConfig.ParticleLight.UseParticleColor);
                outConfig.ParticleLight.SizeAffectsRange =
                    child->GetBool("sizeAffectsRange", outConfig.ParticleLight.SizeAffectsRange);
                outConfig.ParticleLight.AlphaAffectsIntensity =
                    child->GetBool("alphaAffectsIntensity", outConfig.ParticleLight.AlphaAffectsIntensity);
            } else if (child->Type == "VectorField") {
                outConfig.VectorField.Enabled = child->GetBool("enabled", outConfig.VectorField.Enabled);
                outConfig.VectorField.VectorFieldPath = child->GetString("path", outConfig.VectorField.VectorFieldPath);
                outConfig.VectorField.Intensity = child->GetFloat("intensity", outConfig.VectorField.Intensity);
                outConfig.VectorField.Tightness = child->GetFloat("tightness", outConfig.VectorField.Tightness);
                outConfig.VectorField.LocalSpace = child->GetBool("localSpace", outConfig.VectorField.LocalSpace);
                outConfig.VectorField.Tiled = child->GetBool("tiled", outConfig.VectorField.Tiled);
                outConfig.VectorField.BoundsScale = child->GetVec3("boundsScale", outConfig.VectorField.BoundsScale);
                outConfig.VectorField.BoundsOffset = child->GetVec3("boundsOffset", outConfig.VectorField.BoundsOffset);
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
        outEmitter.Resources.FlowMapPath = emitterBlock.HasProperty("flowMapRef")
            ? emitterBlock.GetString("flowMapRef", "")
            : emitterBlock.GetString("flowMap", "");
        outEmitter.Resources.UseFlowMap = emitterBlock.GetBool("useFlowMap", !outEmitter.Resources.FlowMapPath.empty());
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
                            std::clamp(vgChild->GetInt("valueType", 2), 0, static_cast<int32_t>(VFXValueType::Gradient)));
                        node.ConstantValue.BoolVal = vgChild->GetBool("constBool", false);
                        node.ConstantValue.IntVal = vgChild->GetInt("constInt", 0);
                        node.ConstantValue.VecVal = vgChild->GetVec4("constVec", glm::vec4(0.0f));
                        if (node.Kind == VFXGraphNodeKind::SampleCurve && !vgChild->Children.empty()) {
                            node.CurveValue.Keys.clear();
                            for (const auto& nChild : vgChild->Children) {
                                if (!nChild || nChild->Type != "CurveKey") continue;
                                VFXCurveKey k;
                                k.Time = nChild->GetFloat("time", 0.0f);
                                k.Value = nChild->GetFloat("value", 1.0f);
                                k.InTangent = nChild->GetFloat("inTangent", 0.0f);
                                k.OutTangent = nChild->GetFloat("outTangent", 0.0f);
                                k.Mode = static_cast<VFXCurveInterpolation>(std::clamp(nChild->GetInt("interp", 1), 0, 2));
                                node.CurveValue.Keys.push_back(k);
                            }
                        } else if (node.Kind == VFXGraphNodeKind::SampleGradient && !vgChild->Children.empty()) {
                            node.GradientValue.ColorStops.clear();
                            node.GradientValue.AlphaStops.clear();
                            for (const auto& nChild : vgChild->Children) {
                                if (!nChild) continue;
                                if (nChild->Type == "ColorStop") {
                                    node.GradientValue.ColorStops.push_back({nChild->GetFloat("time", 0.0f), nChild->GetVec3("linearRGB", glm::vec3(1.0f))});
                                } else if (nChild->Type == "AlphaStop") {
                                    node.GradientValue.AlphaStops.push_back({nChild->GetFloat("time", 0.0f), nChild->GetFloat("alpha", 1.0f)});
                                }
                            }
                        }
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


    bool ParticleEffectSerializer::Deserialize(std::string_view dslText,
                                               ParticleEffectDefinition& outEffect,
                                               std::vector<VFXDiagnostic>* outDiagnostics) {
        return VFXAssetCodec::Deserialize(dslText, outEffect, outDiagnostics);
    }


    bool ParticleEffectSerializer::DeserializeFromFile(const std::string& filePath,
                                                       ParticleEffectDefinition& outEffect,
                                                       std::vector<VFXDiagnostic>* outDiagnostics) {
        return VFXAssetCodec::LoadFromFile(filePath, outEffect, nullptr, outDiagnostics, false);
    }


} // namespace Kite
