#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Kite {
    namespace RHI {
        class RHIMesh;
        class RHIMeshView;
    }

    enum class VFXBlendMode : uint8_t {
        Additive = 0,
        AlphaBlend = 1,
        Multiply = 2,
        Cutout = 3,
        PremultipliedAlpha = 4
    };

    enum class VFXShadingModel : uint8_t {
        Unlit = 0,
        VolumetricWrap = 1,
        StandardPBR = 2
    };

    enum class VFXOrientationMode : uint8_t {
        CameraFacing = 0,
        AxialY = 1,
        VelocityAligned = 2,
        CustomAxis = 3
    };

    enum class VFXGeometryMode : uint8_t {
        Billboard = 0,
        Ribbon = 1,
        Mesh = 2
    };

    enum class VFXSimulationSpaceMode : uint8_t {
        World = 0,
        Local = 1
    };

    enum class VFXRenderResolution : uint8_t {
        Full = 0,
        Half = 1,
        Quarter = 2
    };

    // =========================================================================
    // SM 6.0 space7 Binary Draw Contracts (ARCHITECTURE.md §4.2 - §4.3)
    // =========================================================================

    // 64 bytes (1 cache line) — supports BOTH 2D Billboards AND 3D Mesh Particles
    struct alignas(16) VFXRenderParticle {
        glm::vec3 Position{0.0f};      float    ScaleX = 1.0f;           // 0..15
        glm::vec3 Velocity{0.0f};      float    ScaleY = 1.0f;           // 16..31
        float     ScaleZ = 1.0f;       uint32_t QuatSnorm16_XY = 0;      // 32..39
        uint32_t  QuatSnorm16_ZW = 0x7FFF0000u; uint32_t ParticleUID = 0; // 40..47 (w=+1.0, z=0)
        uint32_t  ColorRG_Half = 0;    uint32_t ColorBA_Half = 0;        // 48..55 (RGBA16F linear HDR)
        uint32_t  FlipbookFrames16 = 0; uint32_t AgeAndSubBlend_Half2 = 0; // 56..63
    };
    static_assert(sizeof(VFXRenderParticle) == 64, "VFXRenderParticle must be exactly 64 bytes!");

    // 48 bytes — camera-facing / axial ribbon control node keyed by (ParticleUID, Generation)
    struct alignas(16) VFXRibbonNode {
        glm::vec3 Position{0.0f};      float    HalfWidth = 0.25f;       // 0..15
        glm::vec3 Tangent{0.0f, 1.0f, 0.0f}; float VCoord = 0.0f;        // 16..31
        uint32_t  ColorRG_Half = 0;    uint32_t ColorBA_Half = 0;        // 32..39
        uint32_t  AgeAndFade_Half2 = 0; uint32_t SegmentFlags = 0;       // 40..47
    };
    static_assert(sizeof(VFXRibbonNode) == 48, "VFXRibbonNode must be exactly 48 bytes!");

    // 128 bytes — per-emitter draw header uploaded once per visible emitter per view (t3, space7)
    struct alignas(16) VFXEmitterHeader {
        glm::mat4  LocalToWorld{1.0f};                                   // 0..63
        glm::vec4  AtlasAndSoftParams{1.0f, 1.0f, 2.0f, 0.5f};           // 64..79 (Cols, Rows, InvSoftnessDist, AlphaCutoff)
        glm::vec4  FadeParams{0.2f, 1.0f, 100.0f, 200.0f};               // 80..95 (NearStart, NearEnd, FarStart, FarEnd)
        glm::vec4  LightingAndStretch{0.4f, 0.25f, 1.0f, 0.25f};         // 96..111 (Wrap, Scatter, NormalStrength, VelocityStretch)
        glm::uvec4 ModeFlags{0u, 0u, 1u, 0u};                            // 112..127 (Orientation, SimSpace, BlendMode, HeaderFlags)
    };
    static_assert(sizeof(VFXEmitterHeader) == 128, "VFXEmitterHeader must be exactly 128 bytes!");

    // 256-byte aligned Dynamic Root CBV slice (never push constants!)
    // Matches M19 SkinnedDrawConstants pattern; nri::DrawIndexedDesc::baseInstance is always 0.
    struct alignas(256) VFXDrawConstants {
        uint32_t EmitterHeaderIdx = 0;
        uint32_t BaseParticleOffset = 0;
        uint32_t BaseIndexOffset = 0;
        uint32_t RenderFlags = 0;
        // Bit flags in RenderFlags:
        //  bit 0 (1):    HasTexture
        //  bit 1 (2):    SubFrameBlending
        //  bit 2 (4):    HasNormalMap
        //  bit 3 (8):    LightingEnabled
        //  bit 4 (16):   NearFadeEnabled
        //  bit 5 (32):   FarFadeEnabled
        //  bit 6 (64):   SoftParticlesEnabled
        //  bits 7..8:    ShadingModel (0=Unlit, 1=VolumetricWrap, 2=StandardPBR)
        //  bits 9..11:   BlendMode (0=Add, 1=Alpha, 2=Mul, 3=Cutout, 4=PremulAlpha)
        //  bit 12 (4096): ReactiveAlphaFloor (additive-like vs standard)

        float    FrameDeltaSeconds = 1.0f / 60.0f;
        uint32_t MaterialFlags = 0;
        uint32_t InstanceFlags = 0;
        uint32_t CustomDataStride = 0;

        glm::vec4 MaterialTint{1.0f};                                    // 32..47
        glm::vec4 MaterialEmission{0.0f};                                // 48..63 (rgb, intensity)
        glm::vec4 UVTransform{1.0f, 1.0f, 0.0f, 0.0f};                   // 64..79 (scale.xy, offset.xy)
        glm::vec4 MaterialPBR{0.5f, 0.0f, 1.0f, 0.5f};                   // 80..95 (Roughness, Metallic, AO, AlphaCutoff)
        glm::vec4 CustomAxisAndSoft{0.0f, 1.0f, 0.0f, 0.5f};             // 96..111 (CustomAxis.xyz, SoftnessDist)
        glm::vec4 CameraNearFarScreen{0.1f, 1000.0f, 1.0f / 1280.0f, 1.0f / 720.0f}; // 112..127
        glm::vec4 CameraRight{1.0f, 0.0f, 0.0f, 0.0f};                   // 128..143
        glm::vec4 CameraUp{0.0f, 1.0f, 0.0f, 0.0f};                      // 144..159
        glm::vec4 CameraForward{0.0f, 0.0f, -1.0f, 0.0f};                // 160..175
        glm::vec4 CameraPosAndTime{0.0f};                                // 176..191
        glm::uvec4 CustomDataInfo{0u, 0u, 0u, 0u};                       // 192..207 (x = BaseCustomDataOffset)
        glm::vec4 AtlasAndRibbonParams{0.0f, 0.0f, 2.0f, 0.0f};          // 208..223 (xy=InvAtlasTexSize, z=MaxMiter, w=RibbonFlags)
        glm::vec4 FlowMapParams{0.0f, 1.0f, 1.0f, 0.0f};                 // 224..239 (x=Strength, y=1/Cols, z=1/Rows, w=0)
        uint32_t  Padding[4]{};                                          // 240..255
    };
    static_assert(sizeof(VFXDrawConstants) == 256, "VFXDrawConstants must be exactly 256 bytes!");

    enum VFXDrawFlagBits : uint32_t {
        VFXDrawFlag_HasTexture       = 1u << 0,
        VFXDrawFlag_SubFrameBlending = 1u << 1,
        VFXDrawFlag_HasNormalMap     = 1u << 2,
        VFXDrawFlag_LightingEnabled  = 1u << 3,
        VFXDrawFlag_NearFadeEnabled  = 1u << 4,
        VFXDrawFlag_FarFadeEnabled       = 1u << 5,
        VFXDrawFlag_SoftParticles        = 1u << 6,
        VFXDrawFlag_SoftDepthAvailable   = 1u << 13,
        VFXDrawFlag_IsBillboard          = 1u << 14,
        VFXDrawFlag_HasFlowMap           = 1u << 15,
    };

    inline uint16_t VFXFloatToHalf(float value) {
        return static_cast<uint16_t>(glm::detail::toFloat16(value));
    }

    inline float VFXHalfToFloat(uint16_t bits) {
        return glm::detail::toFloat32(static_cast<glm::detail::hdata>(bits));
    }

    inline uint32_t VFXPackHalf2(float a, float b) {
        const uint32_t lo = VFXFloatToHalf(a);
        const uint32_t hi = VFXFloatToHalf(b);
        return (lo & 0xFFFFu) | ((hi & 0xFFFFu) << 16u);
    }

    inline glm::vec2 VFXUnpackHalf2(uint32_t packed) {
        return {
            VFXHalfToFloat(static_cast<uint16_t>(packed & 0xFFFFu)),
            VFXHalfToFloat(static_cast<uint16_t>((packed >> 16u) & 0xFFFFu))
        };
    }

    inline int16_t VFXPackSnorm16Scalar(float v) {
        const float clamped = std::clamp(std::isfinite(v) ? v : 0.0f, -1.0f, 1.0f);
        const float scaled = clamped * 32767.0f;
        return static_cast<int16_t>(std::lround(scaled));
    }

    inline float VFXUnpackSnorm16Scalar(int16_t s) {
        return (std::max)(-1.0f, static_cast<float>(s) / 32767.0f);
    }

    inline uint32_t VFXPackSnorm16Pair(float a, float b) {
        const uint16_t lo = static_cast<uint16_t>(VFXPackSnorm16Scalar(a));
        const uint16_t hi = static_cast<uint16_t>(VFXPackSnorm16Scalar(b));
        return static_cast<uint32_t>(lo) | (static_cast<uint32_t>(hi) << 16u);
    }

    inline glm::vec2 VFXUnpackSnorm16Pair(uint32_t packed) {
        const auto lo = static_cast<int16_t>(packed & 0xFFFFu);
        const auto hi = static_cast<int16_t>((packed >> 16u) & 0xFFFFu);
        return {VFXUnpackSnorm16Scalar(lo), VFXUnpackSnorm16Scalar(hi)};
    }

    inline void VFXPackQuatSnorm16(const glm::quat& q, uint32_t& outXY, uint32_t& outZW) {
        glm::quat n = q;
        const float len2 = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
        if (len2 > 1e-8f && std::isfinite(len2)) {
            n = glm::normalize(q);
        } else {
            n = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        }
        outXY = VFXPackSnorm16Pair(n.x, n.y);
        outZW = VFXPackSnorm16Pair(n.z, n.w);
    }

    inline void VFXPackQuatFrom2DRotation(float radians, uint32_t& outXY, uint32_t& outZW) {
        const float halfAngle = 0.5f * (std::isfinite(radians) ? radians : 0.0f);
        const glm::quat q(std::cos(halfAngle), 0.0f, 0.0f, std::sin(halfAngle));
        VFXPackQuatSnorm16(q, outXY, outZW);
    }

    inline glm::quat VFXUnpackQuatSnorm16(uint32_t xy, uint32_t zw) {
        const glm::vec2 pxy = VFXUnpackSnorm16Pair(xy);
        const glm::vec2 pzw = VFXUnpackSnorm16Pair(zw);
        glm::quat q(pzw.y, pxy.x, pxy.y, pzw.x);
        const float len2 = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
        return (len2 > 1e-8f) ? glm::normalize(q) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }

    inline uint32_t VFXPackFrames16(uint16_t frame0, uint16_t frame1) {
        return static_cast<uint32_t>(frame0) | (static_cast<uint32_t>(frame1) << 16u);
    }

    struct VFXMaterialDiagnostic {
        bool IsWarning = false;
        std::string Code;
        std::string Field;
        std::string Message;
    };

    struct VFXMaterialSettings {
        glm::vec4 BaseColor{1.0f};
        std::string TexturePath;
        std::string NormalMapPath;
        std::string MaterialPath;
        std::string FlowMapPath;
        VFXBlendMode BlendMode = VFXBlendMode::AlphaBlend;
        VFXShadingModel ShadingModel = VFXShadingModel::VolumetricWrap;
        float AlphaCutoff = 0.5f;
        bool DepthWrite = false;
        bool UseTexture = false;
        bool UseNormalMap = false;
        bool UseMaterialGraph = false;
        bool UseFlowMap = false;
        float FlowMapStrength = 0.0f;

        bool LightingEnabled = false;
        float WrapLighting = 0.4f;
        float ScatteringFactor = 0.25f;
        float NormalMapStrength = 1.0f;
        float Roughness = 0.5f;
        float Metallic = 0.0f;
        float AO = 1.0f;
        glm::vec3 EmissiveColor{0.0f};
        float EmissiveIntensity = 0.0f;
        glm::vec2 UVScale{1.0f};
        glm::vec2 UVOffset{0.0f};

        std::vector<VFXMaterialDiagnostic> Diagnostics;
    };

    struct RenderVFXEmitterBatch {
        uint32_t EntityID = 0;
        uint64_t EntityUUID = 0;
        uint32_t EmitterStableOrder = 0;
        uint32_t ParticleOffset = 0;
        uint32_t ParticleCount = 0;
        uint32_t HeaderIndex = 0;
        uint32_t CustomDataOffset = 0;
        uint32_t CustomDataCount = 0;
        uint32_t RibbonNodeOffset = 0;
        uint32_t RibbonNodeCount = 0;
        uint32_t RibbonIndexOffset = 0;
        uint32_t RibbonIndexCount = 0;

        bool IsGpuIndirect = false;
        bool RequiresViewSort = false;
        uint64_t GpuPoolKey = 0;
        uint32_t GpuPoolCapacity = 0;

        VFXGeometryMode GeometryMode = VFXGeometryMode::Billboard;
        VFXBlendMode BlendMode = VFXBlendMode::AlphaBlend;
        VFXShadingModel ShadingModel = VFXShadingModel::VolumetricWrap;
        VFXOrientationMode Orientation = VFXOrientationMode::CameraFacing;
        VFXSimulationSpaceMode SimulationSpace = VFXSimulationSpaceMode::World;

        int32_t SortLayer = 0;
        int32_t SortOrder = 0;
        bool IncludeInReflectionCaptures = false;
        bool HasLocalWorldRaycast = false; // Always false on snapshot; for extraction audit parity
        bool CastShadows = false;
        bool IsOpaqueOrCutoutMesh = false;
        bool RibbonAxial = false;
        VFXRenderResolution RenderResolution = VFXRenderResolution::Full;
        float MaxMiterRatio = 2.0f;

        // Rendering params copied cleanly on CPU (zero ParticlePool copy!)
        bool SubFrameBlending = false;
        bool LightingEnabled = false;
        bool NearFadeEnabled = true;
        float NearFadeStart = 0.2f;
        float NearFadeEnd = 1.0f;
        bool FarFadeEnabled = false;
        float FarFadeStart = 100.0f;
        float FarFadeEnd = 200.0f;
        float SoftnessDistance = 0.5f;
        float WrapLighting = 0.4f;
        float ScatteringFactor = 0.25f;
        float NormalMapStrength = 1.0f;
        float VelocityStretch = 0.25f;
        uint32_t TextureCols = 1;
        uint32_t TextureRows = 1;
        glm::vec3 CustomAxis{0.0f, 1.0f, 0.0f};

        glm::vec3 Position{0.0f};
        glm::quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 Scale{1.0f};
        glm::vec3 BoundsMin{-1.0f};
        glm::vec3 BoundsMax{1.0f};
        bool HasValidBounds = false;
        float MaxRenderDistance = 0.0f;

        std::string EmitterName;
        std::string TexturePath;
        std::string NormalMapPath;
        std::string MaterialPath;
        std::string FlowMapPath;
        std::string MeshPath;
        std::shared_ptr<RHI::RHIMesh> MeshAsset;
        std::shared_ptr<const RHI::RHIMeshView> MeshView;
        bool UseTexture = false;
        bool UseNormalMap = false;
        bool UseFlowMap = false;
        float FlowMapStrength = 0.0f;

        VFXMaterialSettings Material;
        bool MaterialResolved = false;
    };

    struct alignas(16) VFXGpuParticleState {
        glm::vec3 Position{0.0f};
        float Age = 0.0f;

        glm::vec3 Velocity{0.0f};
        float Lifetime = 1.0f;

        float StartSize = 0.25f;
        float EndSize = 0.25f;
        float Rotation = 0.0f;
        float AngularVelocity = 0.0f;

        glm::vec4 StartColor{1.0f};
        glm::vec4 CustomData{0.0f};

        uint32_t SeedUID = 0u;
        uint32_t AliveFlags = 0u; // bit 0 = alive
        uint32_t Pad0 = 0u;
        uint32_t Pad1 = 0u;
    };
    static_assert(sizeof(VFXGpuParticleState) == 96, "VFXGpuParticleState ABI must be 96 bytes");

    struct alignas(16) VFXGpuBridgeSpawn {
        glm::vec3 Position{0.0f};
        float Scale = 1.0f;

        glm::vec3 Velocity{0.0f};
        uint32_t SeedSalt = 0u;

        glm::vec4 Color{1.0f};
    };
    static_assert(sizeof(VFXGpuBridgeSpawn) == 48, "VFXGpuBridgeSpawn ABI must be 48 bytes");

    struct alignas(16) VFXGpuForceField {
        glm::vec4 PositionAndRadius{0.0f};                    // xyz = pos, w = radius (<= 0 = infinite)
        glm::vec4 DirectionAndStrength{0.0f, 1.0f, 0.0f, 0.0f}; // xyz = normDir, w = strength
        glm::vec4 Params0{0.0f};                              // x = windInfluence, y = gustFreq, z = gustAmp, w = radialSuction
        uint32_t  Type = 0u;                                  // 0=DirectionalWind, 1=Buoyancy, 2=PointAttractor, 3=Vortex
        uint32_t  Falloff = 0u;                               // 0=None, 1=Linear, 2=InverseSquare
        float     AxialLift = 0.0f;
        float     Pad = 0.0f;
    };
    static_assert(sizeof(VFXGpuForceField) == 64, "VFXGpuForceField ABI must be 64 bytes");

    struct alignas(16) VFXGpuCollider {
        glm::vec4 Data0{0.0f};                      // Plane: Normal.xyz, Distance | Box: Min.xyz, 0 | Sphere: Center.xyz, Radius
        glm::vec4 Data1{0.0f};                      // Box: Max.xyz, 0
        glm::vec4 Material{0.5f, 0.2f, 0.1f, 0.0f}; // Restitution, Friction, MinBounceSpeed, CollideInside
        uint32_t  Type = 0u;                        // 0=Plane, 1=Box, 2=Sphere
        uint32_t  Flags = 0u;                       // bit0=KillOnCollision, bit1=LocalSpace
        float     Pad0 = 0.0f;
        float     Pad1 = 0.0f;
    };
    static_assert(sizeof(VFXGpuCollider) == 64, "VFXGpuCollider ABI must be 64 bytes");

    struct alignas(16) VFXGpuEventRecord {
        glm::vec3 Position{0.0f};
        float     Scale = 1.0f;
        glm::vec3 Velocity{0.0f};
        uint32_t  SeedSalt = 0u;
        glm::vec4 Color{1.0f};
    };
    static_assert(sizeof(VFXGpuEventRecord) == 48, "VFXGpuEventRecord ABI must be 48 bytes");

    struct alignas(16) VFXGpuFrameSimCB {
        glm::mat4  PrevViewProj{1.0f};
        glm::mat4  PrevInvViewProj{1.0f};
        glm::mat4  PrevProj{1.0f};
        glm::vec4  DepthDimsAndFlags{1.0f, 1.0f, 1.0f, 1.0f}; // x=W, y=H, z=1/W, w=1/H
        glm::vec4  CameraPosAndFlags{0.0f};                   // xyz=prevCamPosRel, w=depthValid(>0.5)
        glm::uvec4 EventRingConfig{64u, 256u, 0u, 0u};        // x=MaxChannels, y=EventsPerChannel
        glm::vec4  Pad{0.0f};
    };
    static_assert(sizeof(VFXGpuFrameSimCB) == 256, "VFXGpuFrameSimCB ABI must be 256 bytes");

    struct alignas(16) VFXGpuUberParams {
        glm::mat4 LocalToWorld{1.0f};

        glm::vec4 ConstantAccelAndGravity{0.0f}; // xyz = ConstAccel, w = GravityModifier * -9.81f
        glm::vec4 TimeAndDrag{0.0f};             // x = DeltaTime, y = SimTime, z = Drag, w = EmissionRate
        glm::vec4 Ranges0{1.0f, 1.0f, 0.0f, 0.0f}; // x = LifeMin, y = LifeMax, z = SpeedMin, w = SpeedMax
        glm::vec4 Ranges1{0.25f, 0.25f, 0.25f, 0.25f}; // x = StartSizeMin, y = StartSizeMax, z = EndSizeMin, w = EndSizeMax
        glm::vec4 RotRanges{0.0f};               // x = StartRotMin, y = StartRotMax, z = AngVelMin, w = AngVelMax
        glm::vec4 StartColor{1.0f};
        glm::vec4 EndColor{1.0f};
        glm::vec4 ShapeParams{0.0f, 1.0f, 0.52359877f, 1.0f}; // x=Ext.x/Radius, y=Ext.y/Radius, z=Ext.z/ConeAngle, w=LineLength
        glm::vec4 ShapeDirAndSurface{0.0f, 1.0f, 0.0f, 0.0f};  // xyz=NormDir, w=SurfaceOnly

        glm::uvec4 CountsAndSeed{0u};          // x=Capacity, y=PendingRateSpawns, z=InstanceSeed, w=EmitterSalt
        glm::uvec4 FlagsAndBridge{0u};         // x=SimSpace(0=World,1=Local), y=ShapeType, z=BridgeSpawnCount, w=SimFlags|(WindInf<<16)
        glm::uvec4 IndirectAndFlipbook{6u, 1u, 1000u, 0u}; // x=DrawIndexCount, y=TotalFrames, z=AnimCyclesScaled1000, w=Cols|(Rows<<8)|(LoopClamp<<16)|(SubBlend<<17)
        glm::uvec4 BridgeSliceAndReserved{0u, 0u, 0u, 0u}; // x=BridgeSpawnOffset, y=ExposedParamCount
        glm::vec4  ExposedParams[16]{};

        // M39 Wave 0 parity fields (11 slots + 4 reserved = 15 vec4s -> exact 768 B struct)
        glm::uvec4 CurveLutRows0{0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu}; // x=Size, y=ColorGrad, z=Alpha, w=Speed
        glm::uvec4 CurveLutRows1{0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u};          // x=VelOverLife, y=ForceOverLife, z=Reserved, w=GraphLutBaseRow
        glm::uvec4 CurveLutMeta{128u, 1u, 0u, 0u};                                    // x=Width, y=RowCount, z=ForceFieldOffset, w=ForceFieldCount
        glm::vec4  CurlNoiseParams0{0.0f};                                            // x=Frequency, y=Strength, z=Lacunarity, w=Persistence
        glm::vec4  CurlNoiseScrollAndOctaves{0.0f};                                   // xyz=ScrollSpeed, w=float(Octaves) (0=disabled)
        glm::vec4  PrevEmitterPosAndDistance{0.0f};                                   // xyz=PrevWorldPos, w=float(DistanceSpawns)
        glm::vec4  LwcOriginShiftAndBuoyancy{0.0f};                                   // xyz=-(ViewOriginD-PrevViewOriginD), w=Buoyancy
        glm::vec4  OrbitalVelAndRadial{0.0f};                                         // xyz=OrbitalVelocity, w=OrbitalRadialVelocity
        glm::vec4  OrbitalCenterAndFlags{0.0f};                                       // xyz=OrbitalCenterOffset, w=OrbitalEnabled(>0.5)
        glm::vec4  EmitterWorldVelocityAndFlags{0.0f};                                // xyz=EmitterWorldVelocity, w=VelocityInheritance
        glm::vec4  EmitterWindAndInfluence{0.0f};                                     // xyz=LocalWind, w=WindInfluence
        glm::uvec4 CollisionAndEventMeta{0u, 0u, 0u, 0xFFFFFFFFu};                    // x=ColOff, y=ColCnt, z=ColFlags, w=PackedEvCh(D|C|B|L)
        glm::vec4  CollisionParams0{0.5f, 0.2f, 0.1f, 0.05f};                         // Restitution, Friction, MinBounceSpeed, ParticleRadius
        glm::vec4  CollisionParams1{0.0f, 0.5f, 1.0f, 0.0f};                          // FloorHeight, DepthThickness, SubEmitterVelScale, Reserved
        glm::uvec4 EventSubEmitterMeta{0u, 0u, 0u, 0u};                               // x=EmitCountPerEvent, y=EventFlags, z=Reserved, w=Reserved

        // M39 Wave 2: 3D Vector Field advection params (+16 slots -> 1024 B)
        glm::vec4  VectorFieldBoundsMinAndIntensity{-1.0f, -1.0f, -1.0f, 0.0f};       // xyz=BoundsMin, w=Intensity
        glm::vec4  VectorFieldBoundsMaxAndTightness{ 1.0f,  1.0f,  1.0f, 0.0f};       // xyz=BoundsMax, w=Tightness
        glm::vec4  VectorFieldScaleAndReserved{1.0f, 1.0f, 1.0f, 0.0f};               // xyz=BoundsScale, w=0
        glm::vec4  VectorFieldOffsetAndReserved{0.0f, 0.0f, 0.0f, 0.0f};              // xyz=BoundsOffset, w=0
        glm::uvec4 VectorFieldMeta{0u, 0u, 0u, 0u};                                   // x=Flags(bit0=En,bit1=Local,bit2=Tiled), yzw=SizeXYZ
        // M39 Wave 3: GPU MeshSurface / Skeletal surface sampling params (3 slots)
        glm::uvec4 MeshSurfaceMeta{0u, 0u, 0u, 0u};                                   // x=TriCount, y=Flags(bit0=Static,bit1=Skinned,bit2=Morph,bit3=DQS,bit4=Hybrid), z=CurrPaletteOffset, w=JointCount
        glm::uvec4 MeshSurfaceMorph{0u, 0u, 0u, 0u};                                  // x=MorphDeltaBase, y=MorphActiveWeightOff, z=MorphActiveCnt, w=SkinFlags
        glm::vec4  MeshSurfaceScaleAndHybrid{1.0f, 1.0f, 1.0f, 0.0f};                 // xyz=Scale, w=HybridDQSBlendFactor
        glm::vec4  ReservedM39[8]{};
    };
    static_assert(sizeof(VFXGpuUberParams) == 1024, "VFXGpuUberParams ABI must be 1024 bytes");

    struct alignas(16) VFXGpuMeshAliasEntry {
        float    ProbThreshold = 1.0f;
        uint32_t AliasIndex = 0u;
        uint32_t I0 = 0u;
        uint32_t I1 = 0u;
        uint32_t I2 = 0u;
        uint32_t Flags = 0u;
        uint32_t Pad0 = 0u;
        uint32_t Pad1 = 0u;
    };
    static_assert(sizeof(VFXGpuMeshAliasEntry) == 32, "VFXGpuMeshAliasEntry ABI must be 32 bytes");

    struct alignas(16) VFXGpuMeshSurfaceVertex {
        glm::vec3 Position{0.0f};
        float     Pad0 = 0.0f;
        glm::vec3 Normal{0.0f, 1.0f, 0.0f};
        float     Pad1 = 0.0f;
    };
    static_assert(sizeof(VFXGpuMeshSurfaceVertex) == 32, "VFXGpuMeshSurfaceVertex ABI must be 32 bytes");

    struct VFXGpuPoolCountersReadback {
        bool Valid = false;
        uint32_t AliveCount = 0u;
        uint32_t FreeCount = 0u;
        uint32_t Capacity = 0u;
        uint32_t IndirectIndexNum = 0u;
        uint32_t IndirectInstanceNum = 0u;
    };

    struct VFXGpuAsyncPoolTelemetry {
        uint64_t PoolKey = 0ull;
        uint32_t AliveCount = 0u;
        uint32_t Capacity = 0u;
        uint64_t GpuPoolBytes = 0ull;
    };

    struct alignas(16) VFXGpuRibbonTrailHeader {
        uint32_t LastParticleUID = 0u;
        uint32_t LastGeneration = 0u;
        uint32_t Head = 0u;
        uint32_t Count = 0u;
        float    TotalArcLength = 0.0f;
        uint32_t TrailActive = 0u;
        uint32_t Reserved0 = 0u;
        uint32_t Reserved1 = 0u;
    };
    static_assert(sizeof(VFXGpuRibbonTrailHeader) == 32, "VFXGpuRibbonTrailHeader must be 32 bytes");

    struct alignas(16) VFXGpuRibbonSample {
        glm::vec3 Position{0.0f};
        float     SpawnTime = 0.0f;
        glm::vec3 Velocity{0.0f};
        float     BaseHalfWidth = 0.25f;
        uint32_t  ColorRG_Half = 0u;
        uint32_t  ColorBA_Half = 0u;
        float     ArcDist = 0.0f;
        uint32_t  SampleFlags = 0u;
    };
    static_assert(sizeof(VFXGpuRibbonSample) == 48, "VFXGpuRibbonSample must be 48 bytes");

    struct alignas(256) VFXGpuRibbonParams {
        uint32_t PoolCapacity = 0u;
        uint32_t MaxNodesPerTrail = 32u;
        uint32_t RibbonFlags = 0u;      // bit0=TaperTailWidth, bit1=FadeTailAlpha, bit2=Axial, bit3=UVWrap, bit4=UVFixed
        uint32_t ResetAllTrails = 0u;
        float    CurrentTime = 0.0f;
        float    DeltaTime = 0.0f;
        float    MinVertexDistSq = 0.0025f;
        float    MaxLifetime = 2.0f;
        float    DefaultHalfWidth = 0.25f;
        float    MaxMiterRatio = 2.0f;
        float    InvUVTileLength = 1.0f;
        float    ReservedScalar = 0.0f;
        glm::vec4 AxialAxis{0.0f, 1.0f, 0.0f, 0.0f};
        glm::vec4 LwcOriginShift{0.0f};
        uint32_t Padding[44]{};
    };
    static_assert(sizeof(VFXGpuRibbonParams) == 256, "VFXGpuRibbonParams must be 256 bytes");

    struct VFXGpuRibbonDiagnosticsReadback {
        bool Valid = false;
        uint32_t PoolCapacity = 0u;
        uint32_t MaxNodesPerTrail = 0u;
        uint32_t ActiveTrails = 0u;
        uint32_t TotalNodes = 0u;
        uint32_t TotalIndices = 0u;
        uint32_t IndirectIndexNum = 0u;
        uint32_t IndirectInstanceNum = 0u;
        std::vector<VFXRibbonNode> Nodes;
        std::vector<uint32_t> Indices;
    };

    struct VFXGpuViewSortReadback {
        bool Valid = false;
        uint32_t VisibleCount = 0u;
        uint32_t SortCapacity = 0u;
        uint32_t IndirectInstanceNum = 0u;
        std::vector<uint32_t> SortKeys;
        std::vector<uint32_t> SortedIndices;
    };

    inline constexpr uint32_t kVFXMaxParticleLightsPerEmitter = 16u;
    inline constexpr uint32_t kVFXMaxParticleLightsPerFrame   = 64u;
    inline constexpr uint32_t kVFXMaxDecalsPerFrame           = 64u;

    struct alignas(16) VFXGpuParticleLight {
        glm::vec4 PositionAndRange{0.0f};   // xyz = worldPos, w = range
        glm::vec4 ColorAndIntensity{0.0f};  // rgb = linear tint/color, w = intensity
    };
    static_assert(sizeof(VFXGpuParticleLight) == 32, "VFXGpuParticleLight must be 32 bytes");

    struct VFXGpuParticleLightEmitterConfig {
        bool      Enabled = false;
        uint32_t  MaxLights = 4u;
        float     Ratio = 0.1f;
        float     Range = 6.0f;
        float     Intensity = 2.0f;
        glm::vec3 ColorTint{1.0f};
        bool      UseParticleColor = true;
        bool      SizeAffectsRange = false;
        bool      AlphaAffectsIntensity = true;
        VFXSimulationSpaceMode SimulationSpace = VFXSimulationSpaceMode::World;
        glm::mat4 LocalToWorld{1.0f};
    };

    struct RenderVFXGpuEmitterStep {
        uint64_t PersistentPoolKey = 0ull;
        uint64_t LogicalTickID = 0ull;
        uint64_t CustomShaderKey = 0ull;
        uint32_t PoolCapacity = 0u;
        uint32_t BatchIndex = 0u;
        uint32_t BridgeSpawnOffset = 0u;
        uint32_t BridgeSpawnCount = 0u;
        uint32_t PrewarmTickCount = 0u;
        float PrewarmStepDt = 1.0f / 60.0f;
        bool ResetPool = false;
        bool SimulateStep = true;
        bool RequiresViewSort = false;
        bool UsesDepthCollision = false;
        bool UsesEventRing = false;
        bool ListensToEventRing = false;
        bool IsRibbon = false;
        uint32_t RibbonMaxNodesPerTrail = 32u;
        uint64_t VectorFieldHash = 0ull;
        uint32_t VectorFieldSizeX = 0u;
        uint32_t VectorFieldSizeY = 0u;
        uint32_t VectorFieldSizeZ = 0u;
        std::shared_ptr<const std::vector<uint16_t>> VectorFieldRGBA16F;
        uint64_t MeshSurfaceHash = 0ull;
        std::shared_ptr<const std::vector<VFXGpuMeshAliasEntry>> MeshSurfaceAlias;
        std::shared_ptr<const std::vector<VFXGpuMeshSurfaceVertex>> MeshSurfaceVertices;
        int32_t SkinnedWorldSkinIndex = -1;
        bool UseSkinnedSurface = false;
        VFXGpuUberParams Params{};
        VFXGpuRibbonParams RibbonParams{};
        VFXGpuParticleLightEmitterConfig LightConfig{};
    };

    struct RenderVFXSnapshot {
        std::vector<VFXRenderParticle> Particles;
        std::vector<RenderVFXGpuEmitterStep> GpuEmitters;
        std::vector<VFXGpuBridgeSpawn> GpuBridgeSpawns;
        std::vector<VFXGpuForceField> GpuForceFields;
        std::vector<VFXGpuCollider> GpuColliders;
        std::vector<VFXGpuParticleLight> CpuParticleLights;
        std::vector<uint16_t> GpuCurveLutRGBA16F;
        uint32_t GpuCurveLutWidth = 128u;
        uint32_t GpuCurveLutRowCount = 0u;
        uint64_t GpuCurveLutHash = 0ull;
        glm::dvec3 ViewOriginD{0.0};
        bool HasViewOriginD = false;
        std::vector<VFXRibbonNode> RibbonNodes;
        std::vector<uint32_t> RibbonIndices;
        std::vector<VFXEmitterHeader> EmitterHeaders;
        std::vector<RenderVFXEmitterBatch> Batches;
        std::vector<glm::vec4> CustomData;

        void Clear() {
            Particles.clear();
            GpuEmitters.clear();
            GpuBridgeSpawns.clear();
            GpuForceFields.clear();
            GpuColliders.clear();
            CpuParticleLights.clear();
            GpuCurveLutRGBA16F.clear();
            GpuCurveLutWidth = 128u;
            GpuCurveLutRowCount = 0u;
            GpuCurveLutHash = 0ull;
            ViewOriginD = glm::dvec3(0.0);
            HasViewOriginD = false;
            RibbonNodes.clear();
            RibbonIndices.clear();
            EmitterHeaders.clear();
            Batches.clear();
            CustomData.clear();
        }

        bool IsEmpty() const {
            return Batches.empty() || (Particles.empty() && RibbonNodes.empty() && GpuEmitters.empty());
        }

        static bool HasBatchTranslucentGeom(const RenderVFXEmitterBatch& b) {
            if (b.IsGpuIndirect) {
                return b.GpuPoolCapacity > 0u;
            }
            return (b.GeometryMode == VFXGeometryMode::Ribbon) ? (b.RibbonIndexCount > 0u) : (b.ParticleCount > 0u);
        }

        bool HasPreTransparent() const {
            for (const auto& b : Batches) {
                if (b.IsOpaqueOrCutoutMesh) continue;
                if (HasBatchTranslucentGeom(b) && b.SortLayer < 0) return true;
            }
            return false;
        }

        bool HasPostTransparent() const {
            for (const auto& b : Batches) {
                if (b.IsOpaqueOrCutoutMesh) continue;
                if (HasBatchTranslucentGeom(b) && b.SortLayer >= 0) return true;
            }
            return false;
        }

        bool HasOpaqueMeshes() const {
            for (const auto& b : Batches) {
                if (b.IsOpaqueOrCutoutMesh && (b.IsGpuIndirect ? (b.GpuPoolCapacity > 0u) : (b.ParticleCount > 0)) && b.MeshView) return true;
            }
            return false;
        }

        bool HasShadowCastingMeshes() const {
            for (const auto& b : Batches) {
                if (b.IsOpaqueOrCutoutMesh && b.CastShadows && (b.IsGpuIndirect ? (b.GpuPoolCapacity > 0u) : (b.ParticleCount > 0)) && b.MeshView) return true;
            }
            return false;
        }

        bool AnySoftParticles() const {
            for (const auto& b : Batches) {
                if (b.IsOpaqueOrCutoutMesh) continue;
                if (HasBatchTranslucentGeom(b) && (b.SoftnessDistance > 0.0f || b.Material.UseMaterialGraph)) return true;
            }
            return false;
        }

        bool HasOffscreenTranslucent(bool preTransparent, VFXRenderResolution res) const {
            if (res == VFXRenderResolution::Full) return false;
            for (const auto& b : Batches) {
                if (b.IsOpaqueOrCutoutMesh) continue;
                if ((b.SortLayer < 0) != preTransparent) continue;
                if (b.RenderResolution == res && HasBatchTranslucentGeom(b)) return true;
            }
            return false;
        }

        bool HasAnyGpuLightEmitters() const {
            for (const auto& step : GpuEmitters) {
                if (step.LightConfig.Enabled && step.LightConfig.MaxLights > 0u &&
                    step.LightConfig.Range > 0.0f && step.LightConfig.Intensity > 0.0f) {
                    return true;
                }
            }
            return false;
        }
    };

} // namespace Kite
