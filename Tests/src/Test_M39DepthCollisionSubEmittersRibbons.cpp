#include <Kite/Components.hpp>
#include <Kite/Entity.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/ParticleCollision.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/Timestep.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/VFXHashPRNG.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/VFXRoutePolicy.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    bool NearFloat(float a, float b, float eps = 1e-4f) {
        return std::abs(a - b) <= eps;
    }

    bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 5e-2f) {
        return glm::length(a - b) <= eps;
    }

    bool RunCpuTests() {
        using namespace Kite;
        std::cout << "[Suite] Running M39 Wave 1 CPU Tests (RoutePolicy + Serialization)...\n";
        bool ok = true;

        // 1. VFXRoutePolicy Wave 1 capability gates
        {
            VFXRouteContext ctx{};
            ok &= Check(ctx.SupportsGpuAnalyticCollision, "Expected SupportsGpuAnalyticCollision == true by default");
            ok &= Check(ctx.SupportsGpuDepthCollision, "Expected SupportsGpuDepthCollision == true by default");
            ok &= Check(ctx.SupportsGpuSubEmitterSource, "Expected SupportsGpuSubEmitterSource == true by default");
            ok &= Check(ctx.SupportsGpuRibbon, "Expected SupportsGpuRibbon == true by default");
            ok &= Check(ctx.MaxGpuAnalyticColliders == 32u, "Expected MaxGpuAnalyticColliders == 32");
            ok &= Check(ctx.MaxGpuRibbonTotalNodes == 262144u, "Expected MaxGpuRibbonTotalNodes == 262144");

            // 1A. Analytic collision within cap vs exceeding 32-collider cap
            {
                EmitterDefinition em{};
                em.Id = "analytic-32";
                em.Name = "Analytic32";
                em.RequestedRoute = VFXExecutionRoute::GPU;
                em.Config.MaxParticles = 128u;
                em.Config.Collision.Enabled = true;
                em.Config.Collision.CollisionMode = ParticleCollisionMode::PlanesAndBoxes;
                em.Config.Collision.Planes.resize(32u);
                const VFXRouteResolution rOk = VFXRoutePolicy::ResolveEmitter(em, nullptr, ctx);
                ok &= Check(rOk.ResolvedRoute == VFXExecutionRoute::GPU && !rOk.FallbackUsed,
                            "32 analytic colliders should resolve to GPU");

                em.Config.Collision.Spheres.resize(1u); // 33 total
                const VFXRouteResolution rCap = VFXRoutePolicy::ResolveEmitter(em, nullptr, ctx);
                ok &= Check(rCap.ResolvedRoute == VFXExecutionRoute::CPU && rCap.FallbackUsed &&
                            rCap.DiagnosticCode == "VFX_ROUTE_COLLIDERS_CAP_EXCEEDED",
                            "33 analytic colliders must fallback with VFX_ROUTE_COLLIDERS_CAP_EXCEEDED");
            }

            // 1B. Depth collision gate
            {
                EmitterDefinition em{};
                em.Id = "depth-col";
                em.Name = "DepthCol";
                em.RequestedRoute = VFXExecutionRoute::GPU;
                em.Config.MaxParticles = 1024u;
                em.Config.Collision.Enabled = true;
                em.Config.Collision.CollisionMode = ParticleCollisionMode::DepthBuffer;
                em.Config.Collision.EnableDepthCollision = true;
                const VFXRouteResolution rOk = VFXRoutePolicy::ResolveEmitter(em, nullptr, ctx);
                ok &= Check(rOk.ResolvedRoute == VFXExecutionRoute::GPU && !rOk.FallbackUsed,
                            "DepthBuffer collision should resolve to GPU");

                VFXRouteContext noDepthCtx = ctx;
                noDepthCtx.SupportsGpuDepthCollision = false;
                const VFXRouteResolution rOff = VFXRoutePolicy::ResolveEmitter(em, nullptr, noDepthCtx);
                ok &= Check(rOff.ResolvedRoute == VFXExecutionRoute::CPU && rOff.FallbackUsed &&
                            rOff.DiagnosticCode == "VFX_ROUTE_DEPTH_COLLISION_CPU_ONLY",
                            "Disabled depth collision capability must report VFX_ROUTE_DEPTH_COLLISION_CPU_ONLY");
            }

            // 1C. GPU Sub-Emitter source & child route resolution + cycle rejection
            {
                ParticleEffectDefinition eff = CreateDefaultParticleEffect("SubEmitPolicy");
                eff.SchemaVersion = 3u;
                eff.Emitters.resize(2);
                eff.Emitters[0].Id = "parent";
                eff.Emitters[0].Name = "Parent";
                eff.Emitters[0].RequestedRoute = VFXExecutionRoute::GPU;
                eff.Emitters[0].Config.MaxParticles = 64u;
                eff.Emitters[0].Config.Modules.SubEmitters = true;
                eff.Emitters[0].Config.SubEmitters.push_back(
                    SubEmitterConfig(SubEmitterTrigger::Death, "Child", 3u, 1.0f, true, true, 0.5f));

                eff.Emitters[1].Id = "child";
                eff.Emitters[1].Name = "Child";
                eff.Emitters[1].TriggerOnly = true;
                eff.Emitters[1].RequestedRoute = VFXExecutionRoute::GPU;
                eff.Emitters[1].Config.MaxParticles = 128u;

                const auto rp = VFXRoutePolicy::ResolveEmitter(eff.Emitters[0], &eff, ctx);
                const auto rc = VFXRoutePolicy::ResolveEmitter(eff.Emitters[1], &eff, ctx);
                ok &= Check(rp.ResolvedRoute == VFXExecutionRoute::GPU && !rp.CpuSimulationRequired,
                            "SubEmitter parent must resolve to GPU");
                ok &= Check(rc.ResolvedRoute == VFXExecutionRoute::GPU && !rc.CpuSimulationRequired,
                            "SubEmitter child must resolve to GPU");

                // Cycle A -> B -> A must fail ValidateSubEmitterGraph; CPU child forces parent CPU fallback
                eff.Emitters[1].Config.Modules.SubEmitters = true;
                eff.Emitters[1].Config.SubEmitters.push_back(
                    SubEmitterConfig(SubEmitterTrigger::Birth, "Parent", 1u));
                std::vector<std::string> graphErrs;
                ok &= Check(!ValidateSubEmitterGraph(eff, graphErrs) && !graphErrs.empty(),
                            "Cyclic sub-emitter graph must fail ValidateSubEmitterGraph");

                eff.Emitters[1].Config.Modules.SubEmitters = false;
                eff.Emitters[1].Config.SubEmitters.clear();
                eff.Emitters[1].RequestedRoute = VFXExecutionRoute::CPU;
                const auto rCpuTarget = VFXRoutePolicy::ResolveEmitter(eff.Emitters[0], &eff, ctx);
                ok &= Check(rCpuTarget.ResolvedRoute == VFXExecutionRoute::CPU && rCpuTarget.FallbackUsed &&
                            rCpuTarget.DiagnosticCode == "VFX_ROUTE_SUBEMITTER_TARGET_CPU_ONLY",
                            "CPU sub-emitter child target must fallback parent with VFX_ROUTE_SUBEMITTER_TARGET_CPU_ONLY");
            }

            // 1D. GPU Ribbon route resolution + VRAM total nodes cap
            {
                EmitterDefinition em{};
                em.Id = "rib-ok";
                em.Name = "RibOk";
                em.RequestedRoute = VFXExecutionRoute::GPU;
                em.OutputKind = VFXOutputKind::Ribbon;
                em.Config.MaxParticles = 128u;
                em.Config.Ribbon.MaxNodesPerTrail = 32u; // 4096 nodes <= 262144
                const auto rOk = VFXRoutePolicy::ResolveEmitter(em, nullptr, ctx);
                ok &= Check(rOk.ResolvedRoute == VFXExecutionRoute::GPU && !rOk.FallbackUsed,
                            "Bounded GPU Ribbon emitter must resolve to GPU");

                em.Config.MaxParticles = 10000u;
                em.Config.Ribbon.MaxNodesPerTrail = 64u; // 640000 > 262144
                const auto rCap = VFXRoutePolicy::ResolveEmitter(em, nullptr, ctx);
                ok &= Check(rCap.ResolvedRoute == VFXExecutionRoute::CPU && rCap.FallbackUsed &&
                            rCap.DiagnosticCode == "VFX_ROUTE_RIBBON_NODES_CAP_EXCEEDED",
                            "Oversized GPU Ribbon must fallback with VFX_ROUTE_RIBBON_NODES_CAP_EXCEEDED");
            }
        }

        // 2. Serialization Roundtrip (DepthCollision + Analytic Colliders + EventLinks + Ribbon)
        {
            ParticleEffectDefinition def = CreateDefaultParticleEffect("M39Wave1Roundtrip");
            def.SchemaVersion = 3u;
            def.Emitters.resize(2);

            auto& p = def.Emitters[0];
            p.Id = "parent-depth";
            p.Name = "ParentDepth";
            p.RequestedRoute = VFXExecutionRoute::GPU;
            p.OutputKind = VFXOutputKind::Ribbon;
            p.Config.MaxParticles = 64u;
            p.Config.Collision.Enabled = true;
            p.Config.Collision.CollisionMode = ParticleCollisionMode::DepthBuffer;
            p.Config.Collision.EnableDepthCollision = true;
            p.Config.Collision.DepthThickness = 0.75f;
            p.Config.Collision.Restitution = 0.65f;
            p.Config.Collision.Friction = 0.15f;
            p.Config.Collision.Planes.push_back(ParticleCollisionPlane({0.0f, 1.0f, 0.0f}, -1.0f, 0.7f, 0.1f, false));
            p.Config.Collision.Boxes.push_back(ParticleCollisionBox({-2.0f, -2.0f, -2.0f}, {2.0f, 0.0f, 2.0f}, false, 0.5f, 0.2f, false));
            p.Config.Collision.Spheres.push_back(ParticleCollisionSphere({0.0f, -3.0f, 0.0f}, 1.25f, false, 0.8f, 0.05f, true));
            p.Config.Ribbon.Width = 0.6f;
            p.Config.Ribbon.MinVertexDistance = 0.08f;
            p.Config.Ribbon.MaxLifetime = 1.5f;
            p.Config.Ribbon.MaxNodesPerTrail = 24u;
            p.Config.Ribbon.MaxMiterRatio = 2.5f;
            p.Config.Ribbon.UVTileLength = 0.4f;
            p.Config.Ribbon.UVMode = VFXRibbonUVMode::Wrap;
            p.Config.Ribbon.Alignment = VFXRibbonAlignment::Axial;
            p.Config.Ribbon.AxialAxis = glm::vec3(0.0f, 0.0f, 1.0f);
            p.Config.Ribbon.TaperTailWidth = true;
            p.Config.Ribbon.FadeTailAlpha = false;

            auto& c = def.Emitters[1];
            c.Id = "child-sparks";
            c.Name = "ChildSparks";
            c.TriggerOnly = true;
            c.RequestedRoute = VFXExecutionRoute::GPU;
            c.Config.MaxParticles = 128u;

            VFXEventLink link{};
            link.ChannelId = "impact";
            link.SourceEmitterId = "parent-depth";
            link.Trigger = SubEmitterTrigger::Collision;
            link.TargetEmitterId = "child-sparks";
            link.SpawnCount = 4u;
            link.InheritPosition = true;
            link.InheritVelocity = true;
            link.InheritColor = true;
            link.Probability = 0.9f;
            def.EventLinks.push_back(link);

            const std::string dsl = VFXAssetCodec::Serialize(def);
            ParticleEffectDefinition parsed;
            std::vector<VFXDiagnostic> diags;
            ok &= Check(VFXAssetCodec::Deserialize(dsl, parsed, &diags),
                        "VFXAssetCodec::Deserialize failed on Wave 1 schema");
            ok &= Check(parsed.Emitters.size() == 2u && parsed.EventLinks.size() == 1u,
                        "Roundtrip emitter/eventlink count mismatch");
            if (parsed.Emitters.size() == 2u) {
                const auto& col = parsed.Emitters[0].Config.Collision;
                ok &= Check(col.Enabled && col.CollisionMode == ParticleCollisionMode::DepthBuffer &&
                            col.EnableDepthCollision && NearFloat(col.DepthThickness, 0.75f, 1e-4f),
                            "DepthCollision config roundtrip mismatch");
                ok &= Check(col.Planes.size() == 1u && col.Boxes.size() == 1u && col.Spheres.size() == 1u &&
                            col.Spheres[0].KillOnCollision,
                            "Analytic colliders roundtrip mismatch");
                const auto& rib = parsed.Emitters[0].Config.Ribbon;
                ok &= Check(rib.MaxNodesPerTrail == 24u && rib.UVMode == VFXRibbonUVMode::Wrap &&
                            rib.Alignment == VFXRibbonAlignment::Axial &&
                            rib.TaperTailWidth && !rib.FadeTailAlpha &&
                            NearFloat(rib.MaxMiterRatio, 2.5f, 1e-4f),
                            "Ribbon config roundtrip mismatch");
            }
            if (!parsed.EventLinks.empty()) {
                const auto& rl = parsed.EventLinks[0];
                ok &= Check(rl.SourceEmitterId == "parent-depth" && rl.TargetEmitterId == "child-sparks" &&
                            rl.Trigger == SubEmitterTrigger::Collision && rl.SpawnCount == 4u &&
                            rl.InheritVelocity && NearFloat(rl.Probability, 0.9f, 1e-4f),
                            "EventLink roundtrip mismatch");
            }
        }

        return ok;
    }

    Kite::RenderVFXGpuEmitterStep BuildGpuCollisionStep(uint64_t poolKey,
                                                        const Kite::ParticleEmitterConfig& cfg,
                                                        std::vector<Kite::VFXGpuCollider>& outColliders,
                                                        uint64_t logicalTickId,
                                                        float dt,
                                                        float simTime,
                                                        uint32_t pendingSpawns,
                                                        uint32_t batchIndex,
                                                        bool resetPool,
                                                        const glm::vec3& worldOffset = glm::vec3(0.0f)) {
        using namespace Kite;
        RenderVFXGpuEmitterStep step{};
        step.PersistentPoolKey = poolKey;
        step.LogicalTickID = logicalTickId;
        step.PoolCapacity = cfg.MaxParticles;
        step.BatchIndex = batchIndex;
        step.ResetPool = resetPool;
        step.SimulateStep = true;

        auto& p = step.Params;
        p.LocalToWorld = glm::translate(glm::mat4(1.0f), worldOffset);
        p.ConstantAccelAndGravity = glm::vec4(
            cfg.Modules.Forces ? cfg.ConstantAcceleration : glm::vec3(0.0f),
            cfg.Modules.Forces ? (cfg.GravityModifier * -9.81f) : 0.0f);
        p.TimeAndDrag = glm::vec4(dt, simTime, cfg.Modules.Forces ? std::max(0.0f, cfg.Drag) : 0.0f, cfg.EmissionRate);
        p.Ranges0 = glm::vec4(cfg.Lifetime.Min, cfg.Lifetime.Max, cfg.InitialSpeed.Min, cfg.InitialSpeed.Max);
        p.Ranges1 = glm::vec4(cfg.StartSize.Min, cfg.StartSize.Max, cfg.EndSize.Min, cfg.EndSize.Max);
        p.RotRanges = glm::vec4(cfg.StartRotation.Min, cfg.StartRotation.Max, cfg.AngularVelocity.Min, cfg.AngularVelocity.Max);
        p.StartColor = cfg.StartColor;
        p.EndColor = glm::vec4(1.0f);

        const glm::vec3 rawDir = cfg.Shape.Direction;
        const float dirLen = glm::length(rawDir);
        const glm::vec3 normDir = (dirLen > 1e-5f) ? (rawDir / dirLen) : glm::vec3(0.0f, 1.0f, 0.0f);
        if (cfg.Shape.Type == ParticleEmitterShapeType::Box) {
            p.ShapeParams = glm::vec4(cfg.Shape.BoxExtents, cfg.Shape.LineLength);
        } else {
            p.ShapeParams = glm::vec4(cfg.Shape.Radius, cfg.Shape.Radius, cfg.Shape.ConeAngle, cfg.Shape.LineLength);
        }
        p.ShapeDirAndSurface = glm::vec4(normDir, cfg.Shape.SurfaceOnly ? 1.0f : 0.0f);
        p.CountsAndSeed = glm::uvec4(cfg.MaxParticles, pendingSpawns, 777u, 99u);

        uint32_t simFlags = 0u;
        if (resetPool) simFlags |= 4u;
        if (cfg.Modules.Forces) simFlags |= 256u;
        p.FlagsAndBridge = glm::uvec4(
            (cfg.SimulationSpace == ParticleSimulationSpace::Local) ? 1u : 0u,
            static_cast<uint32_t>(cfg.Shape.Type),
            0u,
            simFlags);
        p.IndirectAndFlipbook = glm::uvec4(6u, 1u, 1000u, 1u | (1u << 8u));
        p.CurveLutMeta = glm::uvec4(128u, 1u, 0u, 0u);

        const auto& colCfg = cfg.Collision;
        const uint32_t colOff = static_cast<uint32_t>(outColliders.size());
        uint32_t colCnt = 0u;
        uint32_t colFlags = 0u;
        if (colCfg.Enabled) {
            colFlags |= 1u;
            if (colCfg.CollisionMode == ParticleCollisionMode::Floor) colFlags |= 2u;
            if (colCfg.CollisionMode == ParticleCollisionMode::DepthBuffer || colCfg.EnableDepthCollision) {
                colFlags |= 4u;
                step.UsesDepthCollision = true;
            }
            if (colCfg.PrimitivesInLocalSpace) colFlags |= 8u;
            if (colCfg.KillOnCollision) colFlags |= 16u;
            if (colCfg.FloorKill) colFlags |= 32u;
            const uint32_t localBit = colCfg.PrimitivesInLocalSpace ? 2u : 0u;
            for (const auto& plane : colCfg.Planes) {
                if (colCnt >= 32u) break;
                VFXGpuCollider gc{};
                const float nl = glm::length(plane.Normal);
                const glm::vec3 n = (nl > 1e-5f) ? (plane.Normal / nl) : glm::vec3(0.0f, 1.0f, 0.0f);
                gc.Data0 = glm::vec4(n, plane.Distance);
                gc.Material = glm::vec4(plane.Restitution, plane.Friction, colCfg.MinBounceSpeed, 0.0f);
                gc.Type = 0u;
                gc.Flags = (plane.KillOnCollision ? 1u : 0u) | localBit;
                outColliders.push_back(gc);
                ++colCnt;
            }
            for (const auto& box : colCfg.Boxes) {
                if (colCnt >= 32u) break;
                VFXGpuCollider gc{};
                gc.Data0 = glm::vec4(box.Min, 0.0f);
                gc.Data1 = glm::vec4(box.Max, 0.0f);
                gc.Material = glm::vec4(box.Restitution, box.Friction, colCfg.MinBounceSpeed, box.CollideInside ? 1.0f : 0.0f);
                gc.Type = 1u;
                gc.Flags = (box.KillOnCollision ? 1u : 0u) | localBit;
                outColliders.push_back(gc);
                ++colCnt;
            }
            for (const auto& sph : colCfg.Spheres) {
                if (colCnt >= 32u) break;
                VFXGpuCollider gc{};
                gc.Data0 = glm::vec4(sph.Center, sph.Radius);
                gc.Material = glm::vec4(sph.Restitution, sph.Friction, colCfg.MinBounceSpeed, sph.CollideInside ? 1.0f : 0.0f);
                gc.Type = 2u;
                gc.Flags = (sph.KillOnCollision ? 1u : 0u) | localBit;
                outColliders.push_back(gc);
                ++colCnt;
            }
        }
        p.CollisionAndEventMeta = glm::uvec4(colOff, colCnt, colFlags, 0xFFFFFFFFu);
        p.CollisionParams0 = glm::vec4(colCfg.Restitution, colCfg.Friction, colCfg.MinBounceSpeed, colCfg.ParticleRadius);
        p.CollisionParams1 = glm::vec4(colCfg.FloorHeight, std::max(0.01f, colCfg.DepthThickness), 1.0f, 0.0f);
        return step;
    }

    Kite::RenderVFXEmitterBatch MakeGpuBatch(uint64_t poolKey,
                                             uint32_t capacity,
                                             const glm::vec3& boundsCenter = glm::vec3(0.0f)) {
        Kite::RenderVFXEmitterBatch b{};
        b.IsGpuIndirect = true;
        b.GpuPoolKey = poolKey;
        b.GpuPoolCapacity = capacity;
        b.GeometryMode = Kite::VFXGeometryMode::Billboard;
        b.BlendMode = Kite::VFXBlendMode::AlphaBlend;
        b.ShadingModel = Kite::VFXShadingModel::Unlit;
        b.Orientation = Kite::VFXOrientationMode::CameraFacing;
        b.ParticleCount = 1u;
        b.BoundsMin = boundsCenter - glm::vec3(20.0f);
        b.BoundsMax = boundsCenter + glm::vec3(20.0f);
        b.HasValidBounds = true;
        b.Material.BaseColor = glm::vec4(1.0f);
        b.Material.BlendMode = Kite::VFXBlendMode::AlphaBlend;
        b.Material.ShadingModel = Kite::VFXShadingModel::Unlit;
        return b;
    }

    void AddOpaqueCube(Kite::RenderWorld& world,
                       uint32_t entityId,
                       const std::shared_ptr<Kite::RHI::RHIMesh>& mesh,
                       const std::shared_ptr<const Kite::RHI::RHIMeshView>& view,
                       const std::shared_ptr<Kite::RHI::RHIMaterial>& mat,
                       const glm::mat4& xform) {
        Kite::RenderMeshInstance inst{};
        inst.EntityID = entityId;
        inst.StableUUID = static_cast<uint64_t>(entityId);
        inst.WorldTransform = xform;
        inst.PrevWorldTransform = xform;
        inst.CastsShadows = false;

        Kite::RenderMeshRecord mRec{};
        mRec.NativeMesh = mesh;
        mRec.NativeView = view;

        Kite::RenderMaterialRecord mtRec{};
        mtRec.RHIMaterialAsset = mat;
        mtRec.MaterialUUID = 9101ull;
        mtRec.PatternMode = 3;
        mtRec.AlbedoColor = mat->GetDesc().BaseColor;
        mtRec.Roughness = mat->GetDesc().Roughness;
        mtRec.Metallic = mat->GetDesc().Metallic;
        world.EmplaceMeshInstance(inst, mRec, mtRec);
    }

    bool RunBackendGpuTests(Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        std::cout << "[Backend] Running M39 Wave 1 GPU Tests on " << tag << "...\n";

        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping.\n";
            return true;
        }
        struct DeviceGuard {
            ~DeviceGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } dGuard;

        const uint64_t baselinePoolBytes =
            MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXPools).CurrentBytes;
        bool ok = true;

        {
            RHISceneRenderer renderer;
            if (!renderer.Init(device, false)) {
                return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed");
            }
            struct RendererGuard {
                RHI::RHIDevice* Dev;
                RHISceneRenderer* R;
                ~RendererGuard() {
                    if (Dev) Dev->WaitIdle();
                    if (R) R->Shutdown();
                }
            } rGuard{ &device, &renderer };

            constexpr uint32_t kW = 128u;
            constexpr uint32_t kH = 128u;
            RHI::RHITexture col, dep;
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M39B2_Col");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            if (!col.Init(colDesc) ||
                !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M39B2_Dep"))) {
                return Check(false, std::string(tag) + ": Failed creating RT textures");
            }

            auto viewTargets = std::make_shared<RHI::RHIViewTargets>();
            RHI::RHIViewTargetDesc vtDesc{};
            vtDesc.Width = kW;
            vtDesc.Height = kH;
            vtDesc.ColorFormat = RHI::RHITextureFormat::RGBA8_UNORM;
            vtDesc.DepthFormat = RHI::RHITextureFormat::D32_FLOAT;
            vtDesc.Samples = 1u;
            vtDesc.HistoryCount = 2u;
            vtDesc.OwnPrimary = false;
            vtDesc.EnableNormal = true;
            vtDesc.EnableVelocity = true;
            if (!viewTargets->Configure(vtDesc, &col, &dep)) {
                return Check(false, std::string(tag) + ": RHIViewTargets::Configure failed");
            }

            PerspectiveCamera cam;
            cam.SetPerspective(60.0f, 1.0f, 0.1f, 500.0f);
            cam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 0.0f, 10.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 0.0f, 10.0f));

            SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
            settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            settings.EnableClusteredLighting = false;
            settings.EnableBindlessMaterials = true;
            settings.EnableShadows = false;
            settings.EnableSkybox = false;
            settings.EnableDecals = false;
            settings.EnableTAA = false;
            settings.EnableParticles = true;

            // -----------------------------------------------------------------
            // Test 1: Analytic Collision Parity (Floor, Box, Sphere, Kill)
            // -----------------------------------------------------------------
            {
                auto runAnalyticCase = [&](const std::string& label,
                                           const ParticleEmitterConfig& cfg,
                                           const glm::vec3& origin,
                                           uint64_t poolKey,
                                           uint32_t expectedAlive) {
                    constexpr float kDt = 1.0f / 30.0f;
                    constexpr uint32_t kTicks = 12u;

                    ParticleSystem cpuSys(cfg);
                    cpuSys.SetDeterministicIdentity(777u, 99u);
                    for (uint32_t t = 0u; t < kTicks; ++t) {
                        cpuSys.Update(kDt, origin, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                    }
                    const auto& cpuPool = cpuSys.GetPool();

                    for (uint32_t t = 0u; t <= kTicks; ++t) {
                        RenderWorld world{};
                        VFXEmitterHeader hdr{};
                        hdr.LocalToWorld = glm::translate(glm::mat4(1.0f), origin);
                        world.VFX.EmitterHeaders.push_back(hdr);
                        world.VFX.Batches.push_back(MakeGpuBatch(poolKey, cfg.MaxParticles, origin));
                        const uint32_t spawns = (t == 0u) ? 1u : 0u;
                        const float stepDt = (t == 0u) ? 0.0f : kDt;
                        auto step = BuildGpuCollisionStep(
                            poolKey, cfg, world.VFX.GpuColliders,
                            static_cast<uint64_t>(t + 1u), stepDt, static_cast<float>(t) * kDt,
                            spawns, 0u, t == 0u, origin);
                        world.VFX.GpuEmitters.push_back(step);
                        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
                        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                    std::string(tag) + " [" + label + "]: RenderWorldView failed");
                    }

                    VFXGpuPoolCountersReadback rb{};
                    ok &= Check(renderer.InspectVFXGpuPoolCountersForTest(poolKey, rb) && rb.Valid,
                                std::string(tag) + " [" + label + "]: counter readback failed");
                    ok &= Check(rb.AliveCount + rb.FreeCount == rb.Capacity,
                                std::string(tag) + " [" + label + "]: pool conservation violated");
                    ok &= Check(rb.AliveCount == expectedAlive && cpuPool.GetActiveCount() == expectedAlive,
                                std::string(tag) + " [" + label + "]: expectedAlive=" +
                                std::to_string(expectedAlive) + " gpu=" + std::to_string(rb.AliveCount) +
                                " cpu=" + std::to_string(cpuPool.GetActiveCount()));
                    if (expectedAlive > 0u && rb.AliveCount > 0u && cpuPool.GetActiveCount() > 0u) {
                        std::vector<VFXRenderParticle> gpuParticles;
                        ok &= Check(renderer.InspectVFXRenderParticlesForTest(poolKey, gpuParticles) &&
                                    !gpuParticles.empty(),
                                    std::string(tag) + " [" + label + "]: particle readback failed");
                        if (!gpuParticles.empty()) {
                            const glm::vec3 cpuPos = cpuPool.GetPositions()[0];
                            const glm::vec3 cpuVel = cpuPool.GetVelocities()[0];
                            ok &= Check(NearVec3(gpuParticles[0].Position, cpuPos, 0.08f) &&
                                        NearVec3(gpuParticles[0].Velocity, cpuVel, 0.15f),
                                        std::string(tag) + " [" + label + "]: CPU/GPU bounce mismatch");
                        }
                    }
                };

                auto makeBaseColCfg = []() {
                    ParticleEmitterConfig cfg;
                    cfg.MaxParticles = 16u;
                    cfg.EmissionRate = 0.0f;
                    cfg.Lifetime = { 5.0f, 5.0f };
                    cfg.InitialSpeed = { 8.0f, 8.0f };
                    cfg.GravityModifier = 0.0f;
                    cfg.Drag = 0.0f;
                    cfg.StartSize = { 0.2f, 0.2f };
                    cfg.EndSize = { 0.2f, 0.2f };
                    cfg.Shape.Type = ParticleEmitterShapeType::Point;
                    cfg.Shape.Direction = glm::vec3(0.0f, -1.0f, 0.0f);
                    cfg.Modules.Forces = false;
                    cfg.Modules.Size = false;
                    cfg.Modules.Speed = false;
                    cfg.Modules.Color = false;
                    cfg.Modules.Alpha = false;
                    cfg.Modules.Rotation = false;
                    cfg.Bursts.push_back(ParticleBurst{ 0.0f, 1u, 1u, 1u, 0.0f });
                    return cfg;
                };

                // 1A. Floor bounce
                {
                    auto cfg = makeBaseColCfg();
                    cfg.Collision.Enabled = true;
                    cfg.Collision.CollisionMode = ParticleCollisionMode::Floor;
                    cfg.Collision.FloorHeight = 0.0f;
                    cfg.Collision.Restitution = 0.7f;
                    cfg.Collision.Friction = 0.15f;
                    cfg.Collision.ParticleRadius = 0.05f;
                    runAnalyticCase("AnalyticFloor", cfg, glm::vec3(0.0f, 1.0f, 0.0f), 0x39B101ull, 1u);
                }
                // 1B. Box bounce
                {
                    auto cfg = makeBaseColCfg();
                    cfg.Collision.Enabled = true;
                    cfg.Collision.CollisionMode = ParticleCollisionMode::PlanesAndBoxes;
                    cfg.Collision.Restitution = 0.65f;
                    cfg.Collision.Friction = 0.2f;
                    cfg.Collision.ParticleRadius = 0.05f;
                    cfg.Collision.Boxes.push_back(
                        ParticleCollisionBox(glm::vec3(-2.0f, -1.0f, -2.0f), glm::vec3(2.0f, 0.0f, 2.0f),
                                             false, 0.65f, 0.2f, false));
                    runAnalyticCase("AnalyticBox", cfg, glm::vec3(0.25f, 1.0f, 0.0f), 0x39B102ull, 1u);
                }
                // 1C. Sphere bounce
                {
                    auto cfg = makeBaseColCfg();
                    cfg.Collision.Enabled = true;
                    cfg.Collision.CollisionMode = ParticleCollisionMode::PlanesAndBoxes;
                    cfg.Collision.Restitution = 0.75f;
                    cfg.Collision.Friction = 0.1f;
                    cfg.Collision.ParticleRadius = 0.05f;
                    cfg.Collision.Spheres.push_back(
                        ParticleCollisionSphere(glm::vec3(0.0f, -1.0f, 0.0f), 1.0f, false, 0.75f, 0.1f, false));
                    runAnalyticCase("AnalyticSphere", cfg, glm::vec3(0.2f, 1.0f, 0.0f), 0x39B103ull, 1u);
                }
                // 1D. Floor kill
                {
                    auto cfg = makeBaseColCfg();
                    cfg.Collision.Enabled = true;
                    cfg.Collision.CollisionMode = ParticleCollisionMode::Floor;
                    cfg.Collision.FloorHeight = 0.0f;
                    cfg.Collision.FloorKill = true;
                    runAnalyticCase("AnalyticFloorKill", cfg, glm::vec3(0.0f, 0.8f, 0.0f), 0x39B104ull, 0u);
                }
            }

            // -----------------------------------------------------------------
            // Test 2 (C39-04): 50K-Particle Reversed-Z Depth-Buffer Collision
            // -----------------------------------------------------------------
            {
                auto slabMesh = RHI::RHIMesh::CreateCube(1.0f);
                RHI::RHIMaterialDesc matDesc{};
                matDesc.Name = "M39B2_DepthSlabMat";
                matDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
                matDesc.BaseColor = glm::vec4(0.6f, 0.6f, 0.65f, 1.0f);
                matDesc.Roughness = 0.9f;
                auto slabMat = std::make_shared<RHI::RHIMaterial>(matDesc);
                ok &= Check(slabMesh && slabMesh->IsValid() && slabMat,
                            std::string(tag) + ": Failed to create slab mesh for DepthCollision test");
                auto slabView = slabMesh ? slabMesh->CaptureView() : nullptr;

                // Large opaque slab at z=0 (front face z=+0.25) blocking z=1.5 -> z=0 particle stream
                const glm::mat4 slabXform = glm::scale(glm::mat4(1.0f), glm::vec3(30.0f, 30.0f, 0.5f));
                const uint64_t bouncePoolKey = 0x39B201ull;
                const uint64_t killPoolKey = 0x39B202ull;

                ParticleEmitterConfig depthBounceCfg;
                depthBounceCfg.MaxParticles = 50000u;
                depthBounceCfg.EmissionRate = 0.0f;
                depthBounceCfg.Lifetime = { 5.0f, 5.0f };
                depthBounceCfg.InitialSpeed = { 8.0f, 8.0f };
                depthBounceCfg.StartSize = { 0.05f, 0.05f };
                depthBounceCfg.EndSize = { 0.05f, 0.05f };
                depthBounceCfg.Shape.Type = ParticleEmitterShapeType::Box;
                depthBounceCfg.Shape.BoxExtents = glm::vec3(2.5f, 2.5f, 0.05f);
                depthBounceCfg.Shape.Direction = glm::vec3(0.0f, 0.0f, -1.0f);
                depthBounceCfg.Modules.Forces = false;
                depthBounceCfg.Modules.Size = false;
                depthBounceCfg.Modules.Speed = false;
                depthBounceCfg.Modules.Color = false;
                depthBounceCfg.Collision.Enabled = true;
                depthBounceCfg.Collision.CollisionMode = ParticleCollisionMode::DepthBuffer;
                depthBounceCfg.Collision.EnableDepthCollision = true;
                depthBounceCfg.Collision.Restitution = 0.8f;
                depthBounceCfg.Collision.Friction = 0.1f;
                depthBounceCfg.Collision.ParticleRadius = 0.05f;
                depthBounceCfg.Collision.DepthThickness = 1.2f;
                depthBounceCfg.Collision.KillOnCollision = false;

                ParticleEmitterConfig depthKillCfg = depthBounceCfg;
                depthKillCfg.MaxParticles = 1024u;
                depthKillCfg.Collision.KillOnCollision = true;

                const glm::vec3 emitPos(0.0f, 0.0f, 1.5f);
                for (uint32_t f = 0u; f <= 5u; ++f) {
                    RenderWorld world{};
                    if (slabMesh && slabView) {
                        AddOpaqueCube(world, 701u, slabMesh, slabView, slabMat, slabXform);
                    }
                    VFXEmitterHeader h0{}, h1{};
                    h0.LocalToWorld = glm::translate(glm::mat4(1.0f), emitPos);
                    h1.LocalToWorld = h0.LocalToWorld;
                    world.VFX.EmitterHeaders.push_back(h0);
                    world.VFX.EmitterHeaders.push_back(h1);
                    world.VFX.Batches.push_back(MakeGpuBatch(bouncePoolKey, depthBounceCfg.MaxParticles, emitPos));
                    world.VFX.Batches.push_back(MakeGpuBatch(killPoolKey, depthKillCfg.MaxParticles, emitPos));

                    const float dt = (f == 0u) ? 0.0f : (1.0f / 15.0f);
                    const uint32_t spawnsBounce = (f == 0u) ? 50000u : 0u;
                    const uint32_t spawnsKill = (f == 0u) ? 1024u : 0u;
                    world.VFX.GpuEmitters.push_back(BuildGpuCollisionStep(
                        bouncePoolKey, depthBounceCfg, world.VFX.GpuColliders,
                        static_cast<uint64_t>(f + 1u), dt, static_cast<float>(f) * (1.0f / 15.0f),
                        spawnsBounce, 0u, f == 0u, emitPos));
                    world.VFX.GpuEmitters.push_back(BuildGpuCollisionStep(
                        killPoolKey, depthKillCfg, world.VFX.GpuColliders,
                        static_cast<uint64_t>(f + 1u), dt, static_cast<float>(f) * (1.0f / 15.0f),
                        spawnsKill, 1u, f == 0u, emitPos));

                    renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, f == 0u);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": 50K DepthCollision frame " + std::to_string(f) + " failed");
                }

                VFXGpuPoolCountersReadback rbBounce{}, rbKill{};
                ok &= Check(renderer.InspectVFXGpuPoolCountersForTest(bouncePoolKey, rbBounce) && rbBounce.Valid,
                            std::string(tag) + ": 50K depth bounce counters failed");
                ok &= Check(rbBounce.AliveCount == 50000u && rbBounce.AliveCount + rbBounce.FreeCount == 50000u,
                            std::string(tag) + ": 50K depth bounce conservation mismatch (alive=" +
                            std::to_string(rbBounce.AliveCount) + ")");

                std::vector<VFXRenderParticle> bounceParticles;
                ok &= Check(renderer.InspectVFXRenderParticlesForTest(bouncePoolKey, bounceParticles) &&
                            bounceParticles.size() == 50000u,
                            std::string(tag) + ": 50K depth bounce readback failed");
                if (bounceParticles.size() == 50000u) {
                    uint32_t bouncedCount = 0u;
                    for (const auto& gp : bounceParticles) {
                        if (gp.Velocity.z > 0.5f && gp.Position.z > -0.2f) {
                            ++bouncedCount;
                        }
                    }
                    ok &= Check(bouncedCount >= 40000u,
                                std::string(tag) + ": Expected >= 40000 of 50000 particles to bounce off Reversed-Z depth slab (got " +
                                std::to_string(bouncedCount) + ")");
                }

                ok &= Check(renderer.InspectVFXGpuPoolCountersForTest(killPoolKey, rbKill) && rbKill.Valid,
                            std::string(tag) + ": Depth kill counters failed");
                ok &= Check(rbKill.AliveCount + rbKill.FreeCount == 1024u && rbKill.AliveCount < 100u,
                            std::string(tag) + ": Depth KillOnCollision expected < 100 alive (got " +
                            std::to_string(rbKill.AliveCount) + ")");
            }

            // -----------------------------------------------------------------
            // Test 3 (C39-05): Zero-Readback GPU Event Ring Sub-Emitters
            // & Test 4 (C39-06): GPU Compute Ribbon Strip Synthesis (Scene E2E)
            // -----------------------------------------------------------------
            {
                Kite::JobSystem::Init(2u);
                auto scene = std::make_shared<Kite::Scene>();
                scene->OnRuntimeStart(nullptr);

                Kite::VFXSignificanceObserver obs{};
                obs.Valid = true;
                obs.CameraPosition = cam.GetPosition();
                scene->GetVFXSystem().SetSignificanceObserver(obs);

                // Entity 1: GPU Sub-Emitters (Death + Collision + Birth)
                auto subEnt = scene->CreateEntity("GpuSubEmitterChain");
                subEnt.GetComponent<TransformComponent>().Translation = glm::vec3(0.0f, 0.3f, 0.0f);
                ParticleEffectDefinition subDef = CreateDefaultParticleEffect("GpuSubChain");
                subDef.SchemaVersion = 3u;
                subDef.SignificancePolicy = VFXSignificancePolicy::AuthoritativeGameplay;
                subDef.OffscreenPolicy = VFXOffscreenPolicy::PauseAndHold;
                subDef.Emitters.resize(4);

                // 0: Parent hitting Kill floor at y=0
                auto& eParent = subDef.Emitters[0];
                eParent.Id = "parent";
                eParent.Name = "Parent";
                eParent.RequestedRoute = VFXExecutionRoute::GPU;
                eParent.Config.MaxParticles = 32u;
                eParent.Config.EmissionRate = 0.0f;
                eParent.Config.Lifetime = { 5.0f, 5.0f };
                eParent.Config.InitialSpeed = { 10.0f, 10.0f };
                eParent.Config.GravityModifier = 0.0f;
                eParent.Config.StartColor = glm::vec4(0.9f, 0.4f, 0.1f, 1.0f);
                eParent.Config.Shape.Type = ParticleEmitterShapeType::Point;
                eParent.Config.Shape.Direction = glm::vec3(0.0f, -1.0f, 0.0f);
                eParent.Config.Modules.Forces = false;
                eParent.Config.Modules.SubEmitters = true;
                eParent.Config.Collision.Enabled = true;
                eParent.Config.Collision.CollisionMode = ParticleCollisionMode::Floor;
                eParent.Config.Collision.FloorHeight = 0.0f;
                eParent.Config.Collision.FloorKill = true;
                eParent.Config.Bursts.push_back(ParticleBurst{ 0.0f, 16u, 16u, 1u, 0.0f });
                eParent.Config.SubEmitters.push_back(SubEmitterConfig(SubEmitterTrigger::Collision, "ChildCollision", 2u, 1.0f, true, false, 1.0f));
                eParent.Config.SubEmitters.push_back(SubEmitterConfig(SubEmitterTrigger::Death, "ChildDeath", 3u, 1.0f, true, false, 1.0f));
                eParent.Config.SubEmitters.push_back(SubEmitterConfig(SubEmitterTrigger::Birth, "ChildBirth", 2u, 1.0f, true, false, 1.0f));

                auto makeTriggerChild = [](const char* id, const char* name) {
                    EmitterDefinition child{};
                    child.Id = id;
                    child.Name = name;
                    child.TriggerOnly = true;
                    child.RequestedRoute = VFXExecutionRoute::GPU;
                    child.Config.Name = name;
                    child.Config.MaxParticles = 128u;
                    child.Config.EmissionRate = 0.0f;
                    child.Config.Lifetime = { 2.0f, 2.0f };
                    child.Config.InitialSpeed = { 1.0f, 1.0f };
                    child.Config.GravityModifier = 0.0f;
                    child.Config.Modules.Forces = false;
                    child.Config.Modules.Color = false;
                    return child;
                };
                subDef.Emitters[1] = makeTriggerChild("child-col", "ChildCollision");
                subDef.Emitters[2] = makeTriggerChild("child-death", "ChildDeath");
                subDef.Emitters[3] = makeTriggerChild("child-birth", "ChildBirth");

                auto& subComp = subEnt.AddComponent<VFXComponent>();
                subComp.SetInlineDefinition(subDef);
                subComp.AutoPlay = true;
                subComp.Active = true;
                subComp.OffscreenPolicy = VFXOffscreenPolicy::PauseAndHold;

                // Entity 2: GPU Compute Ribbons (CameraFacing Stretch + Axial Wrap)
                auto ribEnt = scene->CreateEntity("GpuRibbons");
                ribEnt.GetComponent<TransformComponent>().Translation = glm::vec3(-2.0f, 0.5f, 0.0f);
                ParticleEffectDefinition ribDef = CreateDefaultParticleEffect("GpuRibbons");
                ribDef.SchemaVersion = 3u;
                ribDef.SignificancePolicy = VFXSignificancePolicy::AuthoritativeGameplay;
                ribDef.OffscreenPolicy = VFXOffscreenPolicy::PauseAndHold;
                ribDef.Emitters.resize(2);

                auto makeRibbonEmitter = [](const char* id, const char* name, VFXRibbonAlignment align, VFXRibbonUVMode uv) {
                    EmitterDefinition r{};
                    r.Id = id;
                    r.Name = name;
                    r.RequestedRoute = VFXExecutionRoute::GPU;
                    r.OutputKind = VFXOutputKind::Ribbon;
                    r.Config.Name = name;
                    r.Config.MaxParticles = 16u;
                    r.Config.EmissionRate = 0.0f;
                    r.Config.Lifetime = { 4.0f, 4.0f };
                    r.Config.InitialSpeed = { 5.0f, 5.0f };
                    r.Config.GravityModifier = 0.5f;
                    r.Config.StartSize = { 1.0f, 1.0f };
                    r.Config.EndSize = { 1.0f, 1.0f };
                    r.Config.Shape.Type = ParticleEmitterShapeType::Cone;
                    r.Config.Shape.Direction = glm::vec3(1.0f, 0.6f, 0.0f);
                    r.Config.Shape.ConeAngle = 0.3f;
                    r.Config.Modules.Forces = true;
                    r.Config.Modules.Size = false;
                    r.Config.Bursts.push_back(ParticleBurst{ 0.0f, 4u, 4u, 1u, 0.0f });
                    r.Config.Ribbon.Width = 0.8f;
                    r.Config.Ribbon.MinVertexDistance = 0.05f;
                    r.Config.Ribbon.MaxLifetime = 3.0f;
                    r.Config.Ribbon.MaxNodesPerTrail = 16u;
                    r.Config.Ribbon.MaxMiterRatio = 2.5f;
                    r.Config.Ribbon.UVTileLength = 0.5f;
                    r.Config.Ribbon.Alignment = align;
                    r.Config.Ribbon.UVMode = uv;
                    r.Config.Ribbon.AxialAxis = glm::vec3(0.0f, 1.0f, 0.0f);
                    r.Config.Ribbon.TaperTailWidth = true;
                    r.Config.Ribbon.FadeTailAlpha = true;
                    return r;
                };
                ribDef.Emitters[0] = makeRibbonEmitter("rib-cam", "RibCam", VFXRibbonAlignment::CameraFacing, VFXRibbonUVMode::Stretch);
                ribDef.Emitters[1] = makeRibbonEmitter("rib-ax", "RibAx", VFXRibbonAlignment::Axial, VFXRibbonUVMode::Wrap);

                auto& ribComp = ribEnt.AddComponent<VFXComponent>();
                ribComp.SetInlineDefinition(ribDef);
                ribComp.AutoPlay = true;
                ribComp.Active = true;
                ribComp.OffscreenPolicy = VFXOffscreenPolicy::PauseAndHold;

                // Ensure OnRuntimeStart / first tick instantiates components
                scene->ExecuteFixedTick(Timestep(1.0f / 30.0f), nullptr);
                renderer.RenderScene(scene, cam, &col, &dep, settings, nullptr, viewTargets);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + ": Scene Frame 0 render failed");

                const auto* subInst = scene->GetVFXSystem().GetInstance(subComp.RuntimeHandle);
                const auto* ribInst = scene->GetVFXSystem().GetInstance(ribComp.RuntimeHandle);
                ok &= Check(subInst && subInst->Emitters.size() == 4u && ribInst && ribInst->Emitters.size() == 2u,
                            std::string(tag) + ": Expected SceneVFXSystem runtime instances for sub-emitters and ribbons");

                uint64_t pKey = 0, cColKey = 0, cDeathKey = 0, cBirthKey = 0;
                uint64_t rCamKey = 0, rAxKey = 0;
                if (subInst && subInst->Emitters.size() == 4u) {
                    for (size_t ei = 0u; ei < 4u; ++ei) {
                        ok &= Check(subInst->Emitters[ei].ResolvedRoute == VFXExecutionRoute::GPU &&
                                    subInst->Emitters[ei].GpuPoolKey != 0ull,
                                    std::string(tag) + ": Sub-emitter chain member " + std::to_string(ei) + " must resolve to GPU");
                    }
                    pKey = subInst->Emitters[0].GpuPoolKey;
                    cColKey = subInst->Emitters[1].GpuPoolKey;
                    cDeathKey = subInst->Emitters[2].GpuPoolKey;
                    cBirthKey = subInst->Emitters[3].GpuPoolKey;
                }
                if (ribInst && ribInst->Emitters.size() == 2u) {
                    for (size_t ei = 0u; ei < 2u; ++ei) {
                        ok &= Check(ribInst->Emitters[ei].ResolvedRoute == VFXExecutionRoute::GPU &&
                                    ribInst->Emitters[ei].GpuPoolKey != 0ull,
                                    std::string(tag) + ": GPU Ribbon emitter " + std::to_string(ei) + " must resolve to GPU");
                    }
                    rCamKey = ribInst->Emitters[0].GpuPoolKey;
                    rAxKey = ribInst->Emitters[1].GpuPoolKey;
                }

                // Step frames to exercise Birth (tick 2), Collision/Death impact (~tick 3), and Ribbon trail growth (12 frames)
                bool checkedBirth = false;
                for (int f = 1; f <= 12; ++f) {
                    scene->ExecuteFixedTick(Timestep(1.0f / 30.0f), nullptr);
                    renderer.RenderScene(scene, cam, &col, &dep, settings, nullptr, viewTargets);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": Scene frame " + std::to_string(f) + " failed");
                    if (f == 1 && cBirthKey != 0ull) {
                        VFXGpuPoolCountersReadback rbBirth{};
                        ok &= Check(renderer.InspectVFXGpuPoolCountersForTest(cBirthKey, rbBirth) && rbBirth.Valid &&
                                    rbBirth.AliveCount >= 16u && rbBirth.AliveCount + rbBirth.FreeCount == rbBirth.Capacity,
                                    std::string(tag) + ": Birth double-buffered sub-emitter failed (alive=" +
                                    std::to_string(rbBirth.AliveCount) + ")");
                        checkedBirth = true;
                    }
                }
                ok &= Check(checkedBirth, std::string(tag) + ": Birth sub-emitter check did not execute");
                ok &= Check(scene->GetVFXSystem().GetTotalActiveParticleCount() == 0u,
                            std::string(tag) + ": Expected zero CPU active particles when all emitters are GPU");

                if (pKey != 0ull && cColKey != 0ull && cDeathKey != 0ull) {
                    VFXGpuPoolCountersReadback rbParent{}, rbCol{}, rbDeath{};
                    ok &= Check(renderer.InspectVFXGpuPoolCountersForTest(pKey, rbParent) && rbParent.Valid &&
                                rbParent.AliveCount == 0u && rbParent.FreeCount == rbParent.Capacity,
                                std::string(tag) + ": Parent emitter should have died on Kill floor (alive=" +
                                std::to_string(rbParent.AliveCount) + ")");
                    ok &= Check(renderer.InspectVFXGpuPoolCountersForTest(cColKey, rbCol) && rbCol.Valid &&
                                rbCol.AliveCount >= 32u && rbCol.AliveCount + rbCol.FreeCount == rbCol.Capacity,
                                std::string(tag) + ": Collision GPU sub-emitter failed (alive=" +
                                std::to_string(rbCol.AliveCount) + ")");
                    ok &= Check(renderer.InspectVFXGpuPoolCountersForTest(cDeathKey, rbDeath) && rbDeath.Valid &&
                                rbDeath.AliveCount >= 48u && rbDeath.AliveCount + rbDeath.FreeCount == rbDeath.Capacity,
                                std::string(tag) + ": Death GPU sub-emitter failed (alive=" +
                                std::to_string(rbDeath.AliveCount) + ")");
                }

                // Verify GPU Compute Ribbons (C39-06)
                auto verifyRibbon = [&](uint64_t poolKey, const char* rTag, bool expectAxial) {
                    VFXGpuRibbonDiagnosticsReadback diag{};
                    ok &= Check(renderer.InspectVFXRibbonForTest(poolKey, diag) && diag.Valid,
                                std::string(tag) + " [" + rTag + "]: InspectVFXRibbonForTest failed");
                    if (!diag.Valid) return;
                    ok &= Check(diag.ActiveTrails == 4u,
                                std::string(tag) + " [" + rTag + "]: expected 4 active trails, got " +
                                std::to_string(diag.ActiveTrails));
                    ok &= Check(diag.TotalNodes >= 16u,
                                std::string(tag) + " [" + rTag + "]: expected >= 16 ribbon nodes, got " +
                                std::to_string(diag.TotalNodes));
                    const uint32_t expectedIndices = (diag.TotalNodes - diag.ActiveTrails) * 6u;
                    ok &= Check(diag.TotalIndices == expectedIndices &&
                                diag.IndirectIndexNum == expectedIndices &&
                                diag.IndirectInstanceNum == 1u,
                                std::string(tag) + " [" + rTag + "]: ribbon index / indirect mismatch");

                    const uint32_t maxVertexRef = diag.TotalNodes * 2u;
                    bool idxRangeOk = !diag.Indices.empty();
                    for (uint32_t idxVal : diag.Indices) {
                        if (idxVal >= maxVertexRef) {
                            idxRangeOk = false;
                            break;
                        }
                    }
                    ok &= Check(idxRangeOk, std::string(tag) + " [" + rTag + "]: ribbon index out of bounds");

                    uint32_t startsSeen = 0u;
                    uint32_t endsSeen = 0u;
                    bool axialOk = true;
                    bool taperOk = false;
                    uint32_t curStart = 0u;
                    for (uint32_t ni = 0u; ni < static_cast<uint32_t>(diag.Nodes.size()); ++ni) {
                        const auto& nd = diag.Nodes[ni];
                        const bool hasStart = (nd.SegmentFlags & 1u) != 0u;
                        const bool hasEnd = (nd.SegmentFlags & 2u) != 0u;
                        const bool hasAxial = (nd.SegmentFlags & 4u) != 0u;
                        if (hasStart) {
                            ++startsSeen;
                            curStart = ni;
                        }
                        if (hasEnd) {
                            ++endsSeen;
                            if (ni > curStart && diag.Nodes[curStart].HalfWidth + 1e-4f < nd.HalfWidth) {
                                taperOk = true;
                            }
                            if (ni > curStart) {
                                ok &= Check(nd.VCoord > diag.Nodes[curStart].VCoord,
                                            std::string(tag) + " [" + rTag + "]: ribbon VCoord did not increase from tail to head");
                            }
                        }
                        if (hasAxial != expectAxial) {
                            axialOk = false;
                        }
                    }
                    ok &= Check(startsSeen == diag.ActiveTrails && endsSeen == diag.ActiveTrails,
                                std::string(tag) + " [" + rTag + "]: start/end SegmentFlags count mismatch");
                    ok &= Check(axialOk, std::string(tag) + " [" + rTag + "]: Axial SegmentFlag mismatch");
                    ok &= Check(taperOk, std::string(tag) + " [" + rTag + "]: Expected tail HalfWidth taper < head HalfWidth");
                };

                if (rCamKey != 0ull && rAxKey != 0ull) {
                    verifyRibbon(rCamKey, "RibbonCamStretch", false);
                    verifyRibbon(rAxKey, "RibbonAxialWrap", true);
                }

                scene->OnRuntimeStop(nullptr);
                scene.reset();
                Kite::JobSystem::Shutdown();
            }
        }

        const uint64_t afterPoolBytes =
            MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXPools).CurrentBytes;
        ok &= Check(afterPoolBytes == baselinePoolBytes,
                    std::string(tag) + ": MemoryDomain::VFXPools leaked bytes after shutdown");
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCpu = true;
    bool runGpu = true;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--cpu-only") {
            runCpu = true;
            runGpu = false;
        } else if (arg == "--gpu-only") {
            runCpu = false;
            runGpu = true;
        }
    }

    bool ok = true;
    if (runCpu) {
        ok &= RunCpuTests();
    }
    if (runGpu) {
        ok &= RunBackendGpuTests(Kite::RHI::RHIType::Direct3D12);
        ok &= RunBackendGpuTests(Kite::RHI::RHIType::Vulkan);
    }
    return ok ? 0 : 1;
}
