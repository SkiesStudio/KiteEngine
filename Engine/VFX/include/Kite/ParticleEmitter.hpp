#pragma once
#include <Kite/Export.hpp>

#include <Kite/VFXCommon.hpp>
#include <Kite/VFXSchemaTypes.hpp>
#include <Kite/VFXParameterDistribution.hpp>
#include <Kite/CurlNoise.hpp>
#include <Kite/ParticleCollision.hpp>
#include <Kite/ParticleForceField.hpp>
#include <string>

namespace Kite {

    class ParticleMeshSampler;

    struct ParticleEmitterShape {
        ParticleEmitterShapeType Type = ParticleEmitterShapeType::Point;
        float Radius = 1.0f;
        float ConeAngle = 0.52359877f; // 30 degrees in radians
        glm::vec3 BoxExtents = glm::vec3(1.0f);
        float LineLength = 1.0f;
        glm::vec3 Direction = glm::vec3(0.0f, 1.0f, 0.0f); // Primary emission axis
        bool SurfaceOnly = false; // For sphere/box: emit only on surface shell vs inside volume

        // Mesh surface sampling
        std::string MeshPath;
        std::shared_ptr<ParticleMeshSampler> MeshSampler;

        void Sample(glm::vec3& outOffset, glm::vec3& outDir) const;
        void Sample(glm::vec3& outOffset, glm::vec3& outDir, std::mt19937& rng) const;
        void SampleDeterministic(glm::vec3& outOffset,
                                 glm::vec3& outDir,
                                 uint32_t instanceSeed,
                                 uint32_t emitterSalt,
                                 uint32_t particleUID) const;
    };

    struct VFXParticleLightConfig {
        bool      Enabled = false;
        float     Ratio = 0.1f;               // Fraction of live particles emitting light [0..1]
        uint32_t  MaxLightsPerEmitter = 4u;   // Clamped to [1..16] at runtime
        float     Range = 6.0f;
        float     Intensity = 2.0f;
        glm::vec3 ColorTint{1.0f, 1.0f, 1.0f};
        bool      UseParticleColor = true;
        bool      SizeAffectsRange = false;
        bool      AlphaAffectsIntensity = true;
    };

    struct VFXVectorFieldConfig {
        bool Enabled = false;
        std::string VectorFieldPath;
        float Intensity = 1.0f;
        float Tightness = 0.0f;
        bool LocalSpace = true;
        bool Tiled = false;
        glm::vec3 BoundsScale{ 1.0f, 1.0f, 1.0f };
        glm::vec3 BoundsOffset{ 0.0f, 0.0f, 0.0f };

        bool operator==(const VFXVectorFieldConfig&) const = default;
    };

    // Missing flags in older assets preserve the original simulation behavior.
    struct ParticleModuleState {
        bool Emission = true;
        bool Shape = true;
        bool Size = true;
        bool Speed = true;
        bool Color = true;
        bool Alpha = true;
        bool Rotation = true;
        bool Forces = true;
        bool TextureSheet = true;
        bool SubEmitters = true;
    };

    struct ParticleEmitterConfig {
        ParticleModuleState Modules;
        std::string Name = "DefaultEmitter";

        // Emission rate, distance emission & timing continuity (M20-03.1)
        float EmissionRate = 50.0f;        // Particles spawned per second
        float RateOverDistance = 0.0f;     // Particles spawned per meter moved
        float TeleportThreshold = 10.0f;   // Meters per step above which teleport cut triggers
        float StartDelay = 0.0f;           // Seconds before emission/bursts begin
        float PrewarmTime = 0.0f;          // Bounded [0..10s] prewarm duration on start/restart
        float EmitterVelocityInheritance = 0.0f; // Velocity scale inherited from emitter world motion
        uint32_t BurstCount = 0;           // Periodic burst particle count
        float BurstInterval = 0.0f;        // Seconds between bursts (0 = no periodic burst)
        uint32_t MaxParticles = 5000;      // Pool allocation limit

        // Duration & Playback
        float Duration = 5.0f;
        bool Looping = true;
        bool PlayOnAwake = true;

        // Advanced Multi-Bursts (Unity Shuriken style)
        std::vector<ParticleBurst> Bursts;

        // Particle lifecycle & kinematics
        FloatRange Lifetime = { 1.0f, 2.0f };
        FloatRange InitialSpeed = { 2.0f, 5.0f };
        glm::vec3 ConstantAcceleration = glm::vec3(0.0f);
        float GravityModifier = 0.0f;      // Multiplied by -9.81 m/s^2 along Y
        float Drag = 0.1f;                 // Air resistance drag factor

        // Size & Rotation
        FloatRange StartSize = { 0.2f, 0.4f };
        FloatRange EndSize = { 0.8f, 1.2f };
        FloatRange StartRotation = { 0.0f, 6.2831853f };
        FloatRange AngularVelocity = { -1.5f, 1.5f };

        // Shuriken Modular Curves (Size, Speed, Alpha over Lifetime)
        FloatCurve SizeOverLifetime = FloatCurve(1.0f, 0.0f);
        FloatCurve SpeedOverLifetime = FloatCurve(1.0f, 1.0f);
        FloatCurve AlphaOverLifetime = FloatCurve(1.0f, 1.0f);

        // Rich distributions & scene-linear color gradient (M20-02.1)
        bool UseSizeDistribution = false;
        VFXFloatDistribution SizeDistribution = VFXFloatDistribution::MakeConstant(1.0f);
        bool UseSpeedDistribution = false;
        VFXFloatDistribution SpeedDistribution = VFXFloatDistribution::MakeConstant(1.0f);
        bool UseAlphaDistribution = false;
        VFXFloatDistribution AlphaDistribution = VFXFloatDistribution::MakeConstant(1.0f);
        bool UseLinearColorGradient = false;
        VFXColorAlphaGradient LinearColorGradient;

        glm::vec4 StartColor{1.0f};

        // Color & Multi-Key Alpha Gradient
        ColorGradient ColorOverLifetime = { glm::vec4(1.0f), glm::vec4(1.0f, 1.0f, 1.0f, 0.0f) };

        // Sub-Emitters (Trigger on Birth, Collision, Death)
        std::vector<SubEmitterConfig> SubEmitters;

        // Per-Emitter Material Binding
        std::string MaterialPath;
        uint64_t MaterialAsset = 0;

        // Flipbook Texture Sheet Animation & Sub-Frame Interpolation
        uint32_t TextureRows = 1;
        uint32_t TextureCols = 1;
        uint32_t TotalFrames = 1;
        float AnimationCycles = 1.0f;
        bool SubFrameBlending = false;
        ParticleFlipbookLoopMode FlipbookLoopMode = ParticleFlipbookLoopMode::Wrap;
        float FlowMapStrength = 0.0f;

        // Native Ribbon, Beam, Decal & Indexed Mesh Output Controls (M20-B2.3, M39-D1.2)
        VFXRibbonConfig Ribbon;
        VFXBeamConfig Beam;
        VFXDecalConfig Decal;
        bool CastShadows = false;
        bool Enable3DOrientation = false;
        glm::vec3 StartScale3D{1.0f, 1.0f, 1.0f};
        glm::vec3 StartRotation3DEuler{0.0f, 0.0f, 0.0f};
        glm::vec3 AngularVelocity3D{0.0f, 0.0f, 0.0f};

        // Volumetric Lighting & Shading
        bool LightingEnabled = false;
        ParticleShadingModel ShadingModel = ParticleShadingModel::VolumetricWrap;
        float WrapLighting = 0.4f;
        float ScatteringFactor = 0.25f;
        float NormalMapStrength = 1.0f;
        VFXParticleLightConfig ParticleLight;

        // Camera Near-Plane & Distance Fading
        bool NearFadeEnabled = true;
        float NearFadeStart = 0.2f;
        float NearFadeEnd = 1.0f;
        bool FarFadeEnabled = false;
        float FarFadeStart = 100.0f;
        float FarFadeEnd = 200.0f;
        float SoftnessDistance = 0.5f;

        // Space, Blend Mode, Orientation & Ordering
        ParticleSimulationSpace SimulationSpace = ParticleSimulationSpace::World;
        ParticleBlendMode BlendMode = ParticleBlendMode::AlphaBlend;
        ParticleOrientation Orientation = ParticleOrientation::CameraFacing;
        glm::vec3 CustomAxis = glm::vec3(0.0f, 1.0f, 0.0f);
        float VelocityStretch = 0.25f;
        int32_t SortLayer = 0;
        int32_t SortOrder = 0;
        bool IncludeInReflectionCaptures = false;
        VFXOffscreenResolution OffscreenResolution = VFXOffscreenResolution::Full;

        // Shape
        ParticleEmitterShape Shape;

        // Simulation Dynamics: Curl Noise Turbulence
        CurlNoiseConfig CurlNoise;

        // Environmental Forces, Velocity/Force Curves & Orbital Velocity
        glm::vec3 Wind = glm::vec3(0.0f);
        float WindInfluence = 0.5f;
        bool FollowSceneWind = false;
        float Buoyancy = 0.0f;
        std::vector<ParticleForceField> ForceFields;
        VFXVectorFieldConfig VectorField;

        bool UseVelocityOverLifetime = false;
        bool VelocityOverLifetimeLocalSpace = true;
        VFXScalarCurve VelocityOverLifetimeX = VFXScalarCurve::FromConstant(0.0f);
        VFXScalarCurve VelocityOverLifetimeY = VFXScalarCurve::FromConstant(0.0f);
        VFXScalarCurve VelocityOverLifetimeZ = VFXScalarCurve::FromConstant(0.0f);

        bool UseForceOverLifetime = false;
        bool ForceOverLifetimeLocalSpace = false;
        VFXScalarCurve ForceOverLifetimeX = VFXScalarCurve::FromConstant(0.0f);
        VFXScalarCurve ForceOverLifetimeY = VFXScalarCurve::FromConstant(0.0f);
        VFXScalarCurve ForceOverLifetimeZ = VFXScalarCurve::FromConstant(0.0f);

        bool OrbitalVelocityEnabled = false;
        glm::vec3 OrbitalVelocity = glm::vec3(0.0f);
        glm::vec3 OrbitalCenterOffset = glm::vec3(0.0f);
        float OrbitalRadialVelocity = 0.0f;

        // Particle Physics Collisions
        ParticleCollisionConfig Collision;

        // Neutral authoring defaults, independent of optional gameplay presets.
        KITE_API static ParticleEmitterConfig CreateNeutral();

        // Factory Presets for common automotive & character gameplay VFX
        KITE_API static ParticleEmitterConfig CreateSmoke(const glm::vec3& color = glm::vec3(0.8f));
        KITE_API static ParticleEmitterConfig CreateFire();
        KITE_API static ParticleEmitterConfig CreateSparks();
        KITE_API static ParticleEmitterConfig CreateTireBurnout();
        KITE_API static ParticleEmitterConfig CreateDustTrail();
        KITE_API static ParticleEmitterConfig CreateExhaustBackfire();
    };

}
