#include "ParticleEffectSerializerInternal.hpp"

namespace Kite {
    using namespace VFXSerializerDetail;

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

        if (config.Beam != VFXBeamConfig{}) {
            auto bBlock = std::make_shared<AssetBlock>();
            bBlock->Type = "Beam";
            bBlock->SetVec3("startOffset", config.Beam.StartOffset);
            bBlock->SetVec3("endOffset", config.Beam.EndOffset);
            bBlock->SetUInt("segmentCount", config.Beam.SegmentCount);
            bBlock->SetFloat("width", config.Beam.Width);
            bBlock->SetFloat("noiseAmplitude", config.Beam.NoiseAmplitude);
            bBlock->SetFloat("noiseFrequency", config.Beam.NoiseFrequency);
            bBlock->SetFloat("noiseScrollSpeed", config.Beam.NoiseScrollSpeed);
            bBlock->SetFloat("uvTileLength", config.Beam.UVTileLength);
            bBlock->SetString("uvMode", config.Beam.UVMode == VFXRibbonUVMode::Wrap ? "Wrap" : "Stretch");
            bBlock->SetString("alignment", config.Beam.Alignment == VFXRibbonAlignment::Axial ? "Axial" : "CameraFacing");
            bBlock->SetVec3("axialAxis", config.Beam.AxialAxis);
            bBlock->SetBool("taperEnds", config.Beam.TaperEnds);
            bBlock->SetBool("useParticleEndpoints", config.Beam.UseParticleEndpoints);
            bBlock->SetUInt("maxParticleBeams", config.Beam.MaxParticleBeams);
            block.Children.push_back(std::move(bBlock));
        }

        if (config.Decal != VFXDecalConfig{}) {
            auto dBlock = std::make_shared<AssetBlock>();
            dBlock->Type = "Decal";
            if (!config.Decal.MaterialPath.empty()) {
                dBlock->SetString("materialRef", config.Decal.MaterialPath);
            }
            dBlock->SetVec3("boxExtents", config.Decal.BoxExtents);
            dBlock->SetFloat("opacity", config.Decal.Opacity);
            dBlock->SetInt("priority", config.Decal.Priority);
            dBlock->SetInt("sortOrder", config.Decal.SortOrder);
            dBlock->SetUInt("layerMask", config.Decal.LayerMask);
            dBlock->SetUInt("channelMask", config.Decal.ChannelMask);
            dBlock->SetFloat("fadeDistance", config.Decal.FadeDistance);
            dBlock->SetFloat("fadeRange", config.Decal.FadeRange);
            dBlock->SetFloat("angleFadeStart", config.Decal.AngleFadeStart);
            dBlock->SetFloat("angleFadeEnd", config.Decal.AngleFadeEnd);
            dBlock->SetVec2("uvScale", config.Decal.UVScale);
            dBlock->SetVec2("uvOffset", config.Decal.UVOffset);
            dBlock->SetBool("alignToVelocity", config.Decal.AlignToVelocity);
            dBlock->SetBool("affectStaticMeshes", config.Decal.AffectStaticMeshes);
            dBlock->SetBool("affectSkeletalMeshes", config.Decal.AffectSkeletalMeshes);
            dBlock->SetUInt("maxDecalsPerEmitter", config.Decal.MaxDecalsPerEmitter);
            block.Children.push_back(std::move(dBlock));
        }

        {
            auto plBlock = std::make_shared<AssetBlock>();
            plBlock->Type = "ParticleLight";
            plBlock->SetBool("enabled", config.ParticleLight.Enabled);
            plBlock->SetFloat("ratio", config.ParticleLight.Ratio);
            plBlock->SetUInt("maxLightsPerEmitter", config.ParticleLight.MaxLightsPerEmitter);
            plBlock->SetFloat("range", config.ParticleLight.Range);
            plBlock->SetFloat("intensity", config.ParticleLight.Intensity);
            plBlock->SetVec3("colorTint", config.ParticleLight.ColorTint);
            plBlock->SetBool("useParticleColor", config.ParticleLight.UseParticleColor);
            plBlock->SetBool("sizeAffectsRange", config.ParticleLight.SizeAffectsRange);
            plBlock->SetBool("alphaAffectsIntensity", config.ParticleLight.AlphaAffectsIntensity);
            block.Children.push_back(std::move(plBlock));
        }

        if (config.VectorField.Enabled || !config.VectorField.VectorFieldPath.empty()) {
            auto vfBlock = std::make_shared<AssetBlock>();
            vfBlock->Type = "VectorField";
            vfBlock->SetBool("enabled", config.VectorField.Enabled);
            vfBlock->SetString("path", config.VectorField.VectorFieldPath);
            vfBlock->SetFloat("intensity", config.VectorField.Intensity);
            vfBlock->SetFloat("tightness", config.VectorField.Tightness);
            vfBlock->SetBool("localSpace", config.VectorField.LocalSpace);
            vfBlock->SetBool("tiled", config.VectorField.Tiled);
            vfBlock->SetVec3("boundsScale", config.VectorField.BoundsScale);
            vfBlock->SetVec3("boundsOffset", config.VectorField.BoundsOffset);
            block.Children.push_back(std::move(vfBlock));
        }

        if (config.FlowMapStrength > 0.0f) {
            block.SetFloat("flowMapStrength", config.FlowMapStrength);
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
        if (config.OffscreenResolution != VFXOffscreenResolution::Full) {
            block.SetString("offscreenResolution",
                            config.OffscreenResolution == VFXOffscreenResolution::Quarter ? "Quarter" : "Half");
        }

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
        block.SetFloat("depthThickness", config.Collision.DepthThickness);
        block.SetBool("enableDepthCollision", config.Collision.EnableDepthCollision);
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

        if (!emitter.Resources.FlowMapPath.empty()) {
            eBlock->SetString("flowMapRef", emitter.Resources.FlowMapPath);
        }
        if (emitter.Resources.UseFlowMap || !emitter.Resources.FlowMapPath.empty()) {
            eBlock->SetBool("useFlowMap", emitter.Resources.UseFlowMap);
        }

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
                if (node.Kind == VFXGraphNodeKind::SampleCurve) {
                    for (const auto& k : node.CurveValue.Keys) {
                        auto kBlock = std::make_shared<AssetBlock>();
                        kBlock->Type = "CurveKey";
                        kBlock->SetFloat("time", k.Time);
                        kBlock->SetFloat("value", k.Value);
                        kBlock->SetFloat("inTangent", k.InTangent);
                        kBlock->SetFloat("outTangent", k.OutTangent);
                        kBlock->SetInt("interp", static_cast<int32_t>(k.Mode));
                        nBlock->Children.push_back(std::move(kBlock));
                    }
                } else if (node.Kind == VFXGraphNodeKind::SampleGradient) {
                    for (const auto& cs : node.GradientValue.ColorStops) {
                        auto cBlock = std::make_shared<AssetBlock>();
                        cBlock->Type = "ColorStop";
                        cBlock->SetFloat("time", cs.Time);
                        cBlock->SetVec3("linearRGB", cs.LinearRGB);
                        nBlock->Children.push_back(std::move(cBlock));
                    }
                    for (const auto& as : node.GradientValue.AlphaStops) {
                        auto aBlock = std::make_shared<AssetBlock>();
                        aBlock->Type = "AlphaStop";
                        aBlock->SetFloat("time", as.Time);
                        aBlock->SetFloat("alpha", as.Alpha);
                        nBlock->Children.push_back(std::move(aBlock));
                    }
                }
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


    std::string ParticleEffectSerializer::Serialize(const ParticleEffectDefinition& effect) {
        return VFXAssetCodec::Serialize(effect);
    }


    bool ParticleEffectSerializer::SerializeToFile(const std::string& filePath,
                                                   const ParticleEffectDefinition& effect,
                                                   std::vector<VFXDiagnostic>* outDiagnostics) {
        return VFXAssetCodec::SaveToFile(filePath, effect, nullptr, outDiagnostics, false);
    }


} // namespace Kite
