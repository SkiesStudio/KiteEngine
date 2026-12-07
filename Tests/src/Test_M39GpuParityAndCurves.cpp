#include <Kite/Components.hpp>
#include <Kite/CurlNoise.hpp>
#include <Kite/Entity.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/ParticleEffectDefinition.hpp>
#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/ParticleEmitter.hpp>
#include <Kite/ParticleForceField.hpp>
#include <Kite/ParticleSystem.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/SceneVFXSystem.hpp>
#include <Kite/VFXAssetCodec.hpp>
#include <Kite/VFXCompileQueue.hpp>
#include <Kite/VFXComponents.hpp>
#include <Kite/VFXGraph.hpp>
#include <Kite/VFXHashPRNG.hpp>
#include <Kite/VFXHlslGenerator.hpp>
#include <Kite/VFXParameterDistribution.hpp>
#include <Kite/VFXProgramIR.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/VFXRoutePolicy.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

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

    bool NearVec3(const glm::vec3& a, const glm::vec3& b, float eps = 1e-2f) {
        return glm::length(a - b) <= eps;
    }

    bool NearVec4(const glm::vec4& a, const glm::vec4& b, float eps = 3e-2f) {
        return std::abs(a.x - b.x) <= eps &&
               std::abs(a.y - b.y) <= eps &&
               std::abs(a.z - b.z) <= eps &&
               std::abs(a.w - b.w) <= eps;
    }

    Kite::VFXScalarCurve MakeTestSizeCurve() {
        Kite::VFXScalarCurve c;
        c.Keys = {
            { 0.0f, 0.5f },
            { 0.5f, 2.0f },
            { 1.0f, 0.25f }
        };
        return c;
    }

    Kite::VFXColorAlphaGradient MakeTestColorGradient() {
        Kite::VFXColorAlphaGradient g;
        g.ColorStops = {
            { 0.0f, glm::vec3(0.2f, 0.8f, 0.4f) },
            { 1.0f, glm::vec3(0.9f, 0.2f, 0.1f) }
        };
        g.AlphaStops = {
            { 0.0f, 1.0f },
            { 1.0f, 0.2f }
        };
        return g;
    }

    Kite::ParticleEffectDefinition MakeCurveGraphEffect() {
        using namespace Kite;
        ParticleEffectDefinition effect = CreateDefaultParticleEffect("M39CurveGraphTest");
        effect.SchemaVersion = 3u;

        VFXExposedParameter curveParam{};
        curveParam.ParamId = "sizeCurve";
        curveParam.DisplayName = "Size Curve";
        curveParam.Type = VFXValueType::Curve;
        curveParam.DefaultValue = VFXTypedValue::FromCurve();
        curveParam.CurveValue = MakeTestSizeCurve();
        effect.ExposedParameters.push_back(curveParam);

        VFXExposedParameter gradParam{};
        gradParam.ParamId = "tintGrad";
        gradParam.DisplayName = "Tint Gradient";
        gradParam.Type = VFXValueType::Gradient;
        gradParam.DefaultValue = VFXTypedValue::FromGradient();
        gradParam.GradientValue = MakeTestColorGradient();
        effect.ExposedParameters.push_back(gradParam);

        effect.Emitters.resize(1);
        auto& em = effect.Emitters[0];
        em.Id = "em-curve-graph";
        em.Name = "CurveGraphEmitter";
        em.RequestedRoute = VFXExecutionRoute::GPU;
        em.VisualGraph.Enabled = true;

        VFXGraphNode spawnCtx{};
        spawnCtx.NodeId = "spawn";
        spawnCtx.Kind = VFXGraphNodeKind::SpawnContext;
        spawnCtx.Stage = VFXGraphStage::Spawn;

        VFXGraphNode initCtx{};
        initCtx.NodeId = "init";
        initCtx.Kind = VFXGraphNodeKind::InitializeContext;
        initCtx.Stage = VFXGraphStage::Initialize;

        VFXGraphNode updateCtx{};
        updateCtx.NodeId = "update";
        updateCtx.Kind = VFXGraphNodeKind::UpdateContext;
        updateCtx.Stage = VFXGraphStage::Update;

        VFXGraphNode outCtx{};
        outCtx.NodeId = "output";
        outCtx.Kind = VFXGraphNodeKind::OutputContext;
        outCtx.Stage = VFXGraphStage::Output;

        VFXGraphNode ageNode{};
        ageNode.NodeId = "age";
        ageNode.Kind = VFXGraphNodeKind::ParticleAge;
        ageNode.Stage = VFXGraphStage::Update;

        VFXGraphNode scNode{};
        scNode.NodeId = "sample_curve";
        scNode.Kind = VFXGraphNodeKind::SampleCurve;
        scNode.Stage = VFXGraphStage::Update;
        scNode.ParamId = "sizeCurve";

        VFXGraphNode sgNode{};
        sgNode.NodeId = "sample_grad";
        sgNode.Kind = VFXGraphNodeKind::SampleGradient;
        sgNode.Stage = VFXGraphStage::Update;
        sgNode.ParamId = "tintGrad";

        em.VisualGraph.Nodes = { spawnCtx, initCtx, updateCtx, outCtx, ageNode, scNode, sgNode };
        em.VisualGraph.Links = {
            VFXGraphLink{ "l1", "age", "normalized", "sample_curve", "t" },
            VFXGraphLink{ "l2", "sample_curve", "out", "update", "sizeScale" },
            VFXGraphLink{ "l3", "age", "normalized", "sample_grad", "t" },
            VFXGraphLink{ "l4", "sample_grad", "out", "update", "colorMultiply" }
        };
        return effect;
    }

    bool RunCpuTests() {
        using namespace Kite;
        std::cout << "[Suite] Running M39 CPU Tests...\n";
        bool ok = true;

        // 1. VCRV KTDC & Section serialization roundtrip + corruption rejection
        {
            VFXLutAtlas atlas(128u);
            const uint32_t rCurve = atlas.AddScalarCurveRow(MakeTestSizeCurve());
            const VFXFloatDistribution dualDist = VFXFloatDistribution::MakeRandomBetweenTwoCurves(
                MakeTestSizeCurve(), VFXScalarCurve::FromLinear(1.0f, 3.0f));
            const uint32_t rDual = atlas.AddDualCurveRow(dualDist);
            const uint32_t rGrad = atlas.AddLinearGradientRow(MakeTestColorGradient());
            ok &= Check(rCurve == 0u && rDual == 1u && rGrad == 2u && atlas.GetRowCount() == 3u,
                        "VFXLutAtlas row allocation mismatch");

            std::vector<uint8_t> secBytes;
            std::string diag;
            ok &= Check(atlas.SerializeVCRVSection(secBytes, &diag), "SerializeVCRVSection failed: " + diag);
            VFXLutAtlas secRestored(16u);
            ok &= Check(secRestored.DeserializeVCRVSection(secBytes, &diag), "DeserializeVCRVSection failed: " + diag);
            ok &= Check(secRestored == atlas && secRestored.ComputeHash() == atlas.ComputeHash(),
                        "VCRV section roundtrip mismatch");

            std::vector<uint8_t> ktdcBytes;
            ok &= Check(atlas.SerializeToKTDC(ktdcBytes, &diag), "SerializeToKTDC failed: " + diag);
            VFXLutAtlas ktdcRestored(16u);
            ok &= Check(ktdcRestored.DeserializeFromKTDC(ktdcBytes, &diag), "DeserializeFromKTDC failed: " + diag);
            ok &= Check(ktdcRestored == atlas && ktdcRestored.ComputeHash() == atlas.ComputeHash(),
                        "VCRV KTDC roundtrip mismatch");

            // Corruption tests
            if (ktdcBytes.size() > 8u) {
                auto badMagic = ktdcBytes;
                badMagic[0] ^= 0xFFu;
                VFXLutAtlas tmp;
                ok &= Check(!tmp.DeserializeFromKTDC(badMagic, &diag), "Corrupted KTDC header must be rejected");
                auto badPayload = ktdcBytes;
                badPayload.back() ^= 0x5Au;
                ok &= Check(!tmp.DeserializeFromKTDC(badPayload, &diag), "Corrupted KTDC payload must be rejected");
            }
            if (secBytes.size() > 8u) {
                auto badSec = secBytes;
                badSec[0] ^= 0x11u;
                VFXLutAtlas tmp;
                ok &= Check(!tmp.DeserializeVCRVSection(badSec, &diag), "Corrupted VCRV section must be rejected");
            }
        }

        // 2. Curve/Gradient ExposedParam AssetDSL roundtrip, IR compilation, CPU eval, HLSL gen & diagnostics
        {
            const ParticleEffectDefinition authored = MakeCurveGraphEffect();
            const std::string dsl = VFXAssetCodec::Serialize(authored);
            ParticleEffectDefinition parsed;
            std::vector<VFXDiagnostic> codecDiags;
            ok &= Check(VFXAssetCodec::Deserialize(dsl, parsed, &codecDiags),
                        "VFXAssetCodec::Deserialize failed on Curve/Gradient exposed params");
            ok &= Check(parsed.ExposedParameters.size() == 2u, "Expected 2 exposed params after YAML roundtrip");
            if (parsed.ExposedParameters.size() == 2u) {
                ok &= Check(parsed.ExposedParameters[0].Type == VFXValueType::Curve &&
                            NearFloat(parsed.ExposedParameters[0].CurveValue.Evaluate(0.5f), 2.0f, 1e-4f),
                            "Curve ExposedParam YAML roundtrip value mismatch");
                ok &= Check(parsed.ExposedParameters[1].Type == VFXValueType::Gradient &&
                            NearVec4(parsed.ExposedParameters[1].GradientValue.EvaluateLinear(0.5f),
                                     glm::vec4(0.55f, 0.5f, 0.25f, 0.6f), 1e-3f),
                            "Gradient ExposedParam YAML roundtrip value mismatch");
            }

            VFXCompiledEmitterIR ir;
            std::vector<VFXGraphDiagnostic> irDiags;
            ok &= Check(VFXEffectCompiler::CompileEmitter(parsed, parsed.Emitters[0], 1ull, ir, irDiags) &&
                        ir.Valid && ir.UsesCustomShader && ir.BakedGraphLut.GetRowCount() == 2u,
                        "VFXEffectCompiler failed on SampleCurve/SampleGradient graph");

            VFXIrEvalContext evalCtx{};
            evalCtx.Age = 0.5f;
            evalCtx.Lifetime = 1.0f;
            const VFXIrUpdateOutputs cpuOut = VFXEffectCompiler::EvaluateUpdateCpu(ir, evalCtx);
            ok &= Check(cpuOut.HasSizeScale && NearFloat(cpuOut.SizeScale, 2.0f, 2e-2f),
                        "CPU IR SampleCurve evaluation mismatch at t=0.5");
            ok &= Check(cpuOut.HasColorMultiply &&
                        NearVec4(cpuOut.ColorMultiply, glm::vec4(0.55f, 0.5f, 0.25f, 0.6f), 2e-2f),
                        "CPU IR SampleGradient evaluation mismatch at t=0.5");

            const auto gen = VFXHlslGenerator::GenerateComputeShader(ir);
            ok &= Check(gen.Success && gen.HlslSource.find("VFXSampleLutRow(") != std::string::npos &&
                        gen.HlslSource.find("VFXEvaluateCurlNoiseAnimated") != std::string::npos,
                        "Generated HLSL missing VFXSampleLutRow or VFXEvaluateCurlNoiseAnimated");

            // Negative diagnostic cases: missing ParamId & type mismatch
            ParticleEffectDefinition missingParam = authored;
            missingParam.Emitters[0].VisualGraph.Nodes[5].ParamId = "nonexistentCurve";
            VFXCompiledEmitterIR badIr;
            std::vector<VFXGraphDiagnostic> badDiags;
            ok &= Check(!VFXEffectCompiler::CompileEmitter(missingParam, missingParam.Emitters[0], 1ull, badIr, badDiags),
                        "Unknown ParamId in SampleCurve must fail compile");
            bool sawUnknown = false;
            for (const auto& d : badDiags) {
                if (d.Code == "VFX_GRAPH_UNKNOWN_PARAM") sawUnknown = true;
            }
            ok &= Check(sawUnknown, "Expected VFX_GRAPH_UNKNOWN_PARAM diagnostic");

            ParticleEffectDefinition mismatchParam = authored;
            mismatchParam.Emitters[0].VisualGraph.Nodes[5].ParamId = "tintGrad"; // Gradient into SampleCurve
            badDiags.clear();
            ok &= Check(!VFXEffectCompiler::CompileEmitter(mismatchParam, mismatchParam.Emitters[0], 1ull, badIr, badDiags),
                        "Type-mismatched ParamId in SampleCurve must fail compile");
            bool sawMismatch = false;
            for (const auto& d : badDiags) {
                if (d.Code == "VFX_GRAPH_TYPE_MISMATCH") sawMismatch = true;
            }
            ok &= Check(sawMismatch, "Expected VFX_GRAPH_TYPE_MISMATCH diagnostic");
        }

        // 3. VFXRoutePolicy Wave 0 unlock + capability gates
        {
            EmitterDefinition ed{};
            ed.Id = "em-policy";
            ed.RequestedRoute = VFXExecutionRoute::Auto;
            ed.Config.MaxParticles = 1000u;
            ed.Config.CurlNoise.Enabled = true;
            ed.Config.CurlNoise.Strength = 2.0f;
            ed.Config.ForceFields.push_back(ParticleForceField::CreateAttractor(glm::vec3(0.0f), 5.0f, 10.0f));
            ed.Config.RateOverDistance = 12.0f;
            ed.Config.PrewarmTime = 0.5f;

            VFXRouteContext ctx{};
            const VFXRouteResolution resGpu = VFXRoutePolicy::ResolveEmitter(ed, nullptr, ctx);
            ok &= Check(resGpu.ResolvedRoute == VFXExecutionRoute::GPU && !resGpu.FallbackUsed,
                        "Unlocked Wave 0 features (CurlNoise, ForceFields, RateOverDistance, Prewarm) must resolve to GPU");

            EmitterDefinition gpuReq = ed;
            gpuReq.RequestedRoute = VFXExecutionRoute::GPU;
            VFXRouteContext noCurlCtx = ctx;
            noCurlCtx.SupportsGpuCurlNoise = false;
            const VFXRouteResolution resNoCurl = VFXRoutePolicy::ResolveEmitter(gpuReq, nullptr, noCurlCtx);
            ok &= Check(resNoCurl.ResolvedRoute == VFXExecutionRoute::CPU &&
                        resNoCurl.DiagnosticCode == "VFX_ROUTE_CURL_NOISE_CPU_ONLY",
                        "Disabling SupportsGpuCurlNoise must fall back cleanly with diagnostic");

            EmitterDefinition tooManyFields = gpuReq;
            tooManyFields.Config.ForceFields.assign(33u, ParticleForceField::CreateBuoyancy(1.0f));
            const VFXRouteResolution resCap = VFXRoutePolicy::ResolveEmitter(tooManyFields, nullptr, ctx);
            ok &= Check(resCap.ResolvedRoute == VFXExecutionRoute::CPU &&
                        resCap.DiagnosticCode == "VFX_ROUTE_FORCE_FIELDS_CAP_EXCEEDED",
                        "ForceFields > 32 must fall back cleanly with VFX_ROUTE_FORCE_FIELDS_CAP_EXCEEDED");
        }

        return ok;
    }

    Kite::RenderVFXGpuEmitterStep BuildGpuStepFromConfig(uint64_t poolKey,
                                                        const Kite::ParticleEmitterConfig& cfg,
                                                        Kite::VFXLutAtlas& lutAtlas,
                                                        std::vector<Kite::VFXGpuForceField>& outForceFields,
                                                        uint64_t logicalTickId,
                                                        float dt,
                                                        float simTime,
                                                        uint32_t pendingSpawns,
                                                        uint32_t batchIndex,
                                                        bool resetPool) {
        using namespace Kite;
        RenderVFXGpuEmitterStep step{};
        step.PersistentPoolKey = poolKey;
        step.LogicalTickID = logicalTickId;
        step.PoolCapacity = cfg.MaxParticles;
        step.BatchIndex = batchIndex;
        step.ResetPool = resetPool;
        step.SimulateStep = true;

        auto& p = step.Params;
        p.LocalToWorld = glm::mat4(1.0f);
        p.ConstantAccelAndGravity = glm::vec4(
            cfg.Modules.Forces ? cfg.ConstantAcceleration : glm::vec3(0.0f),
            cfg.Modules.Forces ? (cfg.GravityModifier * -9.81f) : 0.0f);
        p.TimeAndDrag = glm::vec4(dt, simTime, cfg.Modules.Forces ? std::max(0.0f, cfg.Drag) : 0.0f, cfg.EmissionRate);
        p.Ranges0 = glm::vec4(cfg.Lifetime.Min, cfg.Lifetime.Max, cfg.InitialSpeed.Min, cfg.InitialSpeed.Max);
        p.Ranges1 = glm::vec4(cfg.StartSize.Min, cfg.StartSize.Max, cfg.EndSize.Min, cfg.EndSize.Max);
        p.RotRanges = glm::vec4(cfg.StartRotation.Min, cfg.StartRotation.Max, cfg.AngularVelocity.Min, cfg.AngularVelocity.Max);
        p.StartColor = cfg.StartColor;
        p.EndColor = cfg.Modules.Color ? cfg.ColorOverLifetime.Evaluate(1.0f) : glm::vec4(1.0f);
        p.ShapeParams = glm::vec4(cfg.Shape.Radius, cfg.Shape.Radius, cfg.Shape.ConeAngle, cfg.Shape.LineLength);
        p.ShapeDirAndSurface = glm::vec4(0.0f, 1.0f, 0.0f, cfg.Shape.SurfaceOnly ? 1.0f : 0.0f);
        p.CountsAndSeed = glm::uvec4(cfg.MaxParticles, pendingSpawns, 777u, 99u);

        uint32_t simFlags = 0u;
        if (cfg.Modules.Size) simFlags |= 1u;
        if (cfg.Modules.Color) simFlags |= 2u;
        if (resetPool) simFlags |= 4u;
        if (cfg.VelocityOverLifetimeLocalSpace) simFlags |= 64u;
        if (cfg.ForceOverLifetimeLocalSpace) simFlags |= 128u;
        if (cfg.Modules.Forces) simFlags |= 256u;
        if (cfg.Modules.Speed) simFlags |= 512u;
        if (cfg.Modules.Alpha) simFlags |= 2048u;

        if (cfg.Modules.Size) {
            const VFXFloatDistribution d = cfg.UseSizeDistribution
                ? cfg.SizeDistribution
                : VFXFloatDistribution::MakeCurve(VFXScalarCurve::FromFloatCurve(cfg.SizeOverLifetime, 32u));
            p.CurveLutRows0.x = lutAtlas.AddDualCurveRow(d);
        }
        if (cfg.Modules.Color) {
            const VFXColorAlphaGradient g = cfg.UseLinearColorGradient
                ? cfg.LinearColorGradient
                : VFXColorAlphaGradient::FromColorGradient(cfg.ColorOverLifetime, false);
            p.CurveLutRows0.y = lutAtlas.AddLinearGradientRow(g);
        }
        if (cfg.Modules.Alpha) {
            const VFXFloatDistribution d = cfg.UseAlphaDistribution
                ? cfg.AlphaDistribution
                : VFXFloatDistribution::MakeCurve(VFXScalarCurve::FromFloatCurve(cfg.AlphaOverLifetime, 32u));
            p.CurveLutRows0.z = lutAtlas.AddDualCurveRow(d);
        }
        if (cfg.Modules.Speed) {
            const VFXFloatDistribution d = cfg.UseSpeedDistribution
                ? cfg.SpeedDistribution
                : VFXFloatDistribution::MakeCurve(VFXScalarCurve::FromFloatCurve(cfg.SpeedOverLifetime, 32u));
            p.CurveLutRows0.w = lutAtlas.AddDualCurveRow(d);
        }
        if (cfg.UseVelocityOverLifetime) {
            p.CurveLutRows1.x = lutAtlas.AddScalarCurveRow(
                cfg.VelocityOverLifetimeX, &cfg.VelocityOverLifetimeY, &cfg.VelocityOverLifetimeZ);
        }
        if (cfg.UseForceOverLifetime) {
            p.CurveLutRows1.y = lutAtlas.AddScalarCurveRow(
                cfg.ForceOverLifetimeX, &cfg.ForceOverLifetimeY, &cfg.ForceOverLifetimeZ);
        }

        const uint32_t ffOff = static_cast<uint32_t>(outForceFields.size());
        uint32_t ffCnt = 0u;
        if (cfg.Modules.Forces) {
            for (size_t i = 0u; i < std::min<size_t>(cfg.ForceFields.size(), 32u); ++i) {
                const auto& sf = cfg.ForceFields[i];
                VFXGpuForceField df{};
                const float dl = glm::length(sf.Direction);
                const glm::vec3 nd = (dl > 1e-5f) ? (sf.Direction / dl) : glm::vec3(0.0f, 1.0f, 0.0f);
                df.PositionAndRadius = glm::vec4(sf.Position, sf.Radius);
                df.DirectionAndStrength = glm::vec4(nd, sf.Strength);
                df.Params0 = glm::vec4(sf.WindInfluence, sf.GustFrequency, sf.GustAmplitude, sf.RadialSuction);
                df.Type = static_cast<uint32_t>(sf.Type);
                df.Falloff = static_cast<uint32_t>(sf.Falloff);
                df.AxialLift = sf.AxialLift;
                outForceFields.push_back(df);
                ++ffCnt;
            }
        }
        p.CurveLutMeta = glm::uvec4(lutAtlas.GetWidth(), 1u, ffOff, ffCnt);
        p.CurlNoiseParams0 = glm::vec4(cfg.CurlNoise.Frequency, cfg.CurlNoise.Strength,
                                       cfg.CurlNoise.Lacunarity, cfg.CurlNoise.Persistence);
        p.CurlNoiseScrollAndOctaves = glm::vec4(
            cfg.CurlNoise.ScrollSpeed,
            (cfg.CurlNoise.Enabled && cfg.CurlNoise.Strength != 0.0f)
                ? static_cast<float>(std::max(1u, cfg.CurlNoise.Octaves)) : 0.0f);
        p.LwcOriginShiftAndBuoyancy = glm::vec4(0.0f, 0.0f, 0.0f, cfg.Modules.Forces ? cfg.Buoyancy : 0.0f);
        p.OrbitalVelAndRadial = glm::vec4(cfg.OrbitalVelocity, cfg.OrbitalRadialVelocity);
        p.OrbitalCenterAndFlags = glm::vec4(cfg.OrbitalCenterOffset, cfg.OrbitalVelocityEnabled ? 1.0f : 0.0f);
        p.EmitterWindAndInfluence = (cfg.Modules.Forces && glm::length(cfg.Wind) > 1e-5f)
            ? glm::vec4(cfg.Wind, cfg.WindInfluence) : glm::vec4(0.0f);
        p.FlagsAndBridge = glm::uvec4(
            (cfg.SimulationSpace == ParticleSimulationSpace::Local) ? 1u : 0u,
            static_cast<uint32_t>(cfg.Shape.Type),
            0u,
            simFlags);
        p.IndirectAndFlipbook = glm::uvec4(6u, 1u, 1000u, 1u | (1u << 8u));
        return step;
    }

    Kite::RenderVFXEmitterBatch MakeBasicBatch(uint64_t poolKey, uint32_t capacity) {
        Kite::RenderVFXEmitterBatch b{};
        b.IsGpuIndirect = true;
        b.GpuPoolKey = poolKey;
        b.GpuPoolCapacity = capacity;
        b.GeometryMode = Kite::VFXGeometryMode::Billboard;
        b.BlendMode = Kite::VFXBlendMode::AlphaBlend;
        b.ShadingModel = Kite::VFXShadingModel::Unlit;
        b.BoundsMin = glm::vec3(-100.0f);
        b.BoundsMax = glm::vec3(100.0f);
        b.HasValidBounds = true;
        return b;
    }

    bool RunBackendGpuTests(Kite::RHI::RHIType backend) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
        std::cout << "[Backend] Running M39 GPU Parity Tests on " << tag << "...\n";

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

        const uint64_t baselineLutBytes =
            MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXCurveLUTs).CurrentBytes;
        bool sawLutAlloc = false;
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
            auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M39_Col");
            colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
            if (!col.Init(colDesc) ||
                !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M39_Dep"))) {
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
            cam.SetPosition(glm::vec3(0.0f, 1.0f, 12.0f));
            cam.SetPerspective(60.0f, 1.0f, 0.1f, 500.0f);

            SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
            settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            settings.EnableClusteredLighting = false;
            settings.EnableBindlessMaterials = true;
            settings.EnableShadows = false;
            settings.EnableSkybox = false;
            settings.EnableDecals = false;
            settings.EnableTAA = false;

            auto uploadAtlas = [](RenderWorld& w, const VFXLutAtlas& atlas) {
                if (atlas.GetRowCount() > 0u) {
                    w.VFX.GpuCurveLutWidth = atlas.GetWidth();
                    w.VFX.GpuCurveLutRowCount = atlas.GetRowCount();
                    w.VFX.GpuCurveLutHash = atlas.ComputeHash();
                    w.VFX.GpuCurveLutRGBA16F = atlas.GetRGBA16FData();
                }
            };

            // 1A. Curve & Gradient LUT Parity (Uber Shader vs CPU ParticleSystem)
            {
                ParticleEmitterConfig cfg;
                cfg.Name = "CurveLutParity";
                cfg.MaxParticles = 64u;
                cfg.EmissionRate = 0.0f;
                cfg.Lifetime = { 2.0f, 2.0f };
                cfg.InitialSpeed = { 1.0f, 1.0f };
                cfg.StartSize = { 0.4f, 0.4f };
                cfg.EndSize = { 0.4f, 0.4f };
                cfg.StartColor = glm::vec4(1.0f);
                cfg.Shape.Type = ParticleEmitterShapeType::Point;
                cfg.GravityModifier = 0.0f;
                cfg.Drag = 0.0f;
                cfg.Modules.Emission = true;
                cfg.Modules.Shape = true;
                cfg.Modules.Forces = true;
                cfg.Modules.Size = true;
                cfg.Modules.Speed = true;
                cfg.Modules.Color = true;
                cfg.Modules.Alpha = true;
                cfg.UseSizeDistribution = true;
                cfg.SizeDistribution = VFXFloatDistribution::MakeCurve(MakeTestSizeCurve());
                cfg.UseLinearColorGradient = true;
                cfg.LinearColorGradient = MakeTestColorGradient();
                cfg.UseAlphaDistribution = true;
                cfg.AlphaDistribution = VFXFloatDistribution::MakeCurve(VFXScalarCurve::FromLinear(0.9f, 0.3f));
                cfg.UseSpeedDistribution = true;
                cfg.SpeedDistribution = VFXFloatDistribution::MakeCurve(VFXScalarCurve::FromLinear(0.5f, 1.5f));
                cfg.UseVelocityOverLifetime = true;
                cfg.VelocityOverLifetimeX = VFXScalarCurve::FromLinear(0.4f, 1.2f);
                cfg.VelocityOverLifetimeY = VFXScalarCurve::FromConstant(0.0f);
                cfg.VelocityOverLifetimeZ = VFXScalarCurve::FromConstant(0.0f);
                cfg.UseForceOverLifetime = true;
                cfg.ForceOverLifetimeX = VFXScalarCurve::FromConstant(0.0f);
                cfg.ForceOverLifetimeY = VFXScalarCurve::FromConstant(0.0f);
                cfg.ForceOverLifetimeZ = VFXScalarCurve::FromLinear(1.0f, 2.0f);
                cfg.Bursts.push_back(ParticleBurst{ 0.0f, 1u, 1u, 1u, 0.0f });

                ParticleSystem cpuSys(cfg);
                cpuSys.SetDeterministicIdentity(777u, 99u);
                constexpr float kDt = 0.1f;
                for (int k = 1; k <= 9; ++k) {
                    cpuSys.Update(kDt, glm::vec3(0.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f));
                }
                const auto& cpuPool = cpuSys.GetPool();
                ok &= Check(cpuPool.GetActiveCount() == 1u, std::string(tag) + ": CPU curve parity emitter expected 1 particle");

                const uint64_t poolKey = 0x390001ull;
                auto runFrame = [&](uint64_t tickId, float dt, float simTime, uint32_t spawns, bool reset) {
                    RenderWorld world{};
                    VFXLutAtlas atlas(128u);
                    VFXEmitterHeader hdr{};
                    hdr.LocalToWorld = glm::mat4(1.0f);
                    world.VFX.EmitterHeaders.push_back(hdr);
                    world.VFX.Batches.push_back(MakeBasicBatch(poolKey, cfg.MaxParticles));
                    world.VFX.GpuEmitters.push_back(BuildGpuStepFromConfig(
                        poolKey, cfg, atlas, world.VFX.GpuForceFields, tickId, dt, simTime, spawns, 0u, reset));
                    uploadAtlas(world, atlas);
                    renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, reset);
                    return device.WaitIdle() && renderer.WasLastRenderSuccessful();
                };

                ok &= Check(runFrame(1ull, 0.0f, 0.0f, 1u, true), std::string(tag) + ": LUT parity spawn failed");
                for (int k = 1; k <= 9; ++k) {
                    ok &= Check(runFrame(static_cast<uint64_t>(k + 1), kDt, static_cast<float>(k) * kDt, 0u, false),
                                std::string(tag) + ": LUT parity update failed");
                }

                const uint64_t lutBytesNow =
                    MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXCurveLUTs).CurrentBytes;
                if (lutBytesNow > baselineLutBytes) sawLutAlloc = true;

                std::vector<VFXRenderParticle> gpuParticles;
                ok &= Check(renderer.InspectVFXRenderParticlesForTest(poolKey, gpuParticles) && !gpuParticles.empty(),
                            std::string(tag) + ": LUT parity readback failed");
                if (!gpuParticles.empty() && cpuPool.GetActiveCount() == 1u) {
                    const VFXRenderParticle& gp = gpuParticles[0];
                    const glm::vec3 cpuPos = cpuPool.GetPositions()[0];
                    const float cpuSize = cpuPool.GetSizes()[0];
                    const glm::vec4 cpuCol = cpuPool.GetColors()[0];
                    const glm::vec2 rg = glm::unpackHalf2x16(gp.ColorRG_Half);
                    const glm::vec2 ba = glm::unpackHalf2x16(gp.ColorBA_Half);
                    const glm::vec4 gpuCol(rg.x, rg.y, ba.x, ba.y);
                    ok &= Check(NearVec3(gp.Position, cpuPos, 2e-2f),
                                std::string(tag) + ": Curve LUT particle position parity mismatch");
                    ok &= Check(NearFloat(gp.ScaleX, cpuSize, 3e-2f),
                                std::string(tag) + ": Curve LUT particle size parity mismatch");
                    ok &= Check(NearVec4(gpuCol, cpuCol, 3e-2f),
                                std::string(tag) + ": Curve LUT particle color/alpha parity mismatch");
                }
            }

            // 1B. Custom Graph SampleCurve / SampleGradient via VFXCompileQueue
            {
                const ParticleEffectDefinition effect = MakeCurveGraphEffect();
                const auto& em = effect.Emitters[0];
                const uint64_t structHash = VFXEffectCompiler::ComputeStructuralHash(effect, em);

                VFXCompiledEmitterIR ir;
                std::vector<VFXGraphDiagnostic> irDiags;
                ok &= Check(VFXEffectCompiler::CompileEmitter(effect, em, 1ull, ir, irDiags),
                            std::string(tag) + ": Graph IR compile failed");

                VFXCompileQueue queue;
                VFXCompileRequest req{};
                req.AssetUUID = 0x3902ull;
                req.SemanticRevision = 1ull;
                req.DeviceEpoch = device.GetEpoch();
                req.SessionID = 1ull;
                req.EmitterId = em.Id;
                req.Target.Backend = backend;
                req.Target.Format = (backend == RHI::RHIType::Vulkan)
                    ? RHI::RHIShaderFormat::SPIRV
                    : RHI::RHIShaderFormat::DXIL;
                req.Target.Native = true;
                req.EffectSnapshot = effect;
                queue.Enqueue(req);
                queue.WaitForIdle();

                std::vector<VFXCompileResult> results;
                queue.PollCompleted(results);
                ok &= Check(results.size() == 1u && results[0].Success && results[0].UsesCustomShader,
                            std::string(tag) + ": Custom SampleCurve/Gradient compile failed");

                std::shared_ptr<const VFXReadyGeneration> gen;
                std::vector<VFXGraphDiagnostic> genDiags;
                if (!results.empty() && results[0].Success) {
                    ok &= Check(VFXCompileQueue::FinalizeGeneration(
                                    results[0], device.GetEpoch(), renderer.GetVFXSimulationPipelineLayout(), gen, &genDiags) &&
                                gen && gen->SpawnPipeline && gen->UpdateAndCompactPipeline,
                                std::string(tag) + ": FinalizeGeneration failed");
                }
                if (gen) {
                    renderer.RegisterVFXCustomGeneration(structHash, gen);

                    ParticleEmitterConfig gCfg = em.Config;
                    gCfg.MaxParticles = 64u;
                    gCfg.Lifetime = { 1.0f, 1.0f };
                    gCfg.StartSize = { 0.5f, 0.5f };
                    gCfg.EndSize = { 0.5f, 0.5f };
                    gCfg.StartColor = glm::vec4(1.0f);
                    gCfg.Modules.Size = false;
                    gCfg.Modules.Color = false;
                    gCfg.Modules.Alpha = false;
                    const uint64_t poolKey = 0x390002ull;

                    auto runGraphFrame = [&](uint64_t tickId, float dt, uint32_t spawns, bool reset) {
                        RenderWorld world{};
                        VFXLutAtlas atlas(128u);
                        VFXEmitterHeader hdr{};
                        hdr.LocalToWorld = glm::mat4(1.0f);
                        world.VFX.EmitterHeaders.push_back(hdr);
                        world.VFX.Batches.push_back(MakeBasicBatch(poolKey, gCfg.MaxParticles));
                        RenderVFXGpuEmitterStep step = BuildGpuStepFromConfig(
                            poolKey, gCfg, atlas, world.VFX.GpuForceFields, tickId, dt, 0.5f, spawns, 0u, reset);
                        step.CustomShaderKey = structHash;
                        uint32_t graphBase = 0u;
                        (void)VFXEffectCompiler::AppendGraphLutAtlas(effect, em.VisualGraph, atlas, &graphBase);
                        step.Params.CurveLutRows1.w = graphBase;
                        world.VFX.GpuEmitters.push_back(step);
                        uploadAtlas(world, atlas);
                        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
                        return device.WaitIdle() && renderer.WasLastRenderSuccessful();
                    };

                    ok &= Check(runGraphFrame(1ull, 0.0f, 1u, true), std::string(tag) + ": Custom graph spawn failed");
                    ok &= Check(runGraphFrame(2ull, 0.5f, 0u, false), std::string(tag) + ": Custom graph update failed");

                    std::vector<VFXRenderParticle> particles;
                    ok &= Check(renderer.InspectVFXRenderParticlesForTest(poolKey, particles) && !particles.empty(),
                                std::string(tag) + ": Custom graph readback failed");
                    if (!particles.empty()) {
                        const VFXRenderParticle& gp = particles[0];
                        // sizeScale at t=0.5 is ~2.0, StartSize is 0.5 -> ~1.0
                        ok &= Check(NearFloat(gp.ScaleX, 1.0f, 3e-2f),
                                    std::string(tag) + ": SampleCurve GPU sizeScale mismatch");
                        const glm::vec2 rg = glm::unpackHalf2x16(gp.ColorRG_Half);
                        const glm::vec2 ba = glm::unpackHalf2x16(gp.ColorBA_Half);
                        const glm::vec4 gpuCol(rg.x, rg.y, ba.x, ba.y);
                        ok &= Check(NearVec4(gpuCol, glm::vec4(0.55f, 0.5f, 0.25f, 0.6f), 4e-2f),
                                    std::string(tag) + ": SampleGradient GPU colorMultiply mismatch");
                    }
                    renderer.UnregisterVFXCustomGeneration(structHash);
                }
                queue.Shutdown();
            }

            // 2. CPU/GPU Parity: Animated CurlNoise, All 4 ForceFields, Buoyancy, Local Wind & OrbitalVelocity
            {
                ParticleEmitterConfig cfg;
                cfg.Name = "ForcesCurlParity";
                cfg.MaxParticles = 64u;
                cfg.EmissionRate = 0.0f;
                cfg.Lifetime = { 5.0f, 5.0f };
                cfg.InitialSpeed = { 0.0f, 0.0f };
                cfg.StartSize = { 0.2f, 0.2f };
                cfg.EndSize = { 0.2f, 0.2f };
                cfg.GravityModifier = 0.2f;
                cfg.Drag = 0.4f;
                cfg.Buoyancy = 1.5f;
                cfg.Wind = glm::vec3(1.2f, 0.0f, -0.6f);
                cfg.WindInfluence = 0.5f;
                cfg.OrbitalVelocityEnabled = true;
                cfg.OrbitalCenterOffset = glm::vec3(0.0f, 1.0f, 0.0f);
                cfg.OrbitalVelocity = glm::vec3(0.0f, 1.2f, 0.0f);
                cfg.OrbitalRadialVelocity = 0.3f;
                cfg.CurlNoise.Enabled = true;
                cfg.CurlNoise.Frequency = 0.45f;
                cfg.CurlNoise.Strength = 2.5f;
                cfg.CurlNoise.Octaves = 2u;
                cfg.CurlNoise.Lacunarity = 2.0f;
                cfg.CurlNoise.Persistence = 0.5f;
                cfg.CurlNoise.ScrollSpeed = glm::vec3(0.3f, -0.2f, 0.4f);
                cfg.ForceFields.push_back(ParticleForceField::CreateWind(glm::vec3(0.5f, 0.1f, 0.8f), 2.2f, 0.6f, 2.0f, 0.4f));
                cfg.ForceFields.push_back(ParticleForceField::CreateBuoyancy(0.75f));
                cfg.ForceFields.push_back(ParticleForceField::CreateAttractor(glm::vec3(2.0f, 3.0f, 0.0f), 3.0f, 15.0f, ForceFieldFalloff::Linear));
                cfg.ForceFields.push_back(ParticleForceField::CreateVortex(glm::vec3(1.0f, 2.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f), 10.0f, 2.0f, 0.8f, 0.5f));
                cfg.Shape.Type = ParticleEmitterShapeType::Point;
                cfg.Modules.Emission = true;
                cfg.Modules.Shape = true;
                cfg.Modules.Forces = true;
                cfg.Modules.Size = false;
                cfg.Modules.Speed = false;
                cfg.Modules.Color = false;
                cfg.Modules.Alpha = false;
                cfg.Bursts.push_back(ParticleBurst{ 0.0f, 1u, 1u, 1u, 0.0f });

                const glm::vec3 spawnOrigin(1.25f, 2.5f, -0.75f);
                const glm::quat idRot(1.0f, 0.0f, 0.0f, 0.0f);
                const glm::vec3 oneScale(1.0f);
                constexpr float kDt = 1.0f / 60.0f;

                ParticleSystem cpuSys(cfg);
                cpuSys.SetDeterministicIdentity(777u, 99u);
                for (int k = 1; k <= 10; ++k) {
                    cpuSys.Update(kDt, spawnOrigin, idRot, oneScale);
                }
                const auto& cpuPool = cpuSys.GetPool();
                ok &= Check(cpuPool.GetActiveCount() == 1u, std::string(tag) + ": CPU force parity expected 1 particle");

                const uint64_t poolKey = 0x390003ull;
                auto runStep = [&](uint64_t tickId, float dt, float simTime, uint32_t spawns, bool reset) {
                    RenderWorld world{};
                    VFXLutAtlas atlas(128u);
                    VFXEmitterHeader hdr{};
                    hdr.LocalToWorld = glm::translate(glm::mat4(1.0f), spawnOrigin);
                    world.VFX.EmitterHeaders.push_back(hdr);
                    world.VFX.Batches.push_back(MakeBasicBatch(poolKey, cfg.MaxParticles));
                    RenderVFXGpuEmitterStep step = BuildGpuStepFromConfig(
                        poolKey, cfg, atlas, world.VFX.GpuForceFields, tickId, dt, simTime, spawns, 0u, reset);
                    step.Params.LocalToWorld = hdr.LocalToWorld;
                    world.VFX.GpuEmitters.push_back(step);
                    uploadAtlas(world, atlas);
                    renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
                    return device.WaitIdle() && renderer.WasLastRenderSuccessful();
                };

                ok &= Check(runStep(1ull, 0.0f, 0.0f, 1u, true), std::string(tag) + ": Forces/Curl spawn failed");
                for (int k = 1; k <= 10; ++k) {
                    ok &= Check(runStep(static_cast<uint64_t>(k + 1), kDt, static_cast<float>(k) * kDt, 0u, false),
                                std::string(tag) + ": Forces/Curl step failed");
                }

                std::vector<VFXRenderParticle> particles;
                ok &= Check(renderer.InspectVFXRenderParticlesForTest(poolKey, particles) && !particles.empty(),
                            std::string(tag) + ": Forces/Curl readback failed");
                if (!particles.empty() && cpuPool.GetActiveCount() == 1u) {
                    const float err = glm::length(particles[0].Position - cpuPool.GetPositions()[0]);
                    std::cout << "[Metric] " << tag << " Curl+4ForceFields+Orbital pos error = " << err << " m\n";
                    ok &= Check(err <= 1e-2f,
                                std::string(tag) + ": CurlNoise/ForceFields/Orbital GPU position diverged from CPU by " + std::to_string(err));
                }
            }

            // 3A. RateOverDistance + TeleportThreshold via real Scene + VFXComponent
            {
                auto scene = std::make_shared<Scene>();
                auto e = scene->CreateEntity("RateOverDistVFX");
                auto& tc = e.GetComponent<TransformComponent>();
                tc.Translation = glm::vec3(0.0f, 0.0f, 0.0f);

                auto def = CreateDefaultParticleEffect("DistTest");
                def.Seed = 2026u;
                def.Emitters.resize(1);
                auto& em = def.Emitters[0];
                em.Id = "em-dist";
                em.RequestedRoute = VFXExecutionRoute::GPU;
                em.Config.MaxParticles = 128u;
                em.Config.EmissionRate = 0.0f;
                em.Config.RateOverDistance = 10.0f;
                em.Config.TeleportThreshold = 5.0f;
                em.Config.Lifetime = { 5.0f, 5.0f };
                em.Config.InitialSpeed = { 0.0f, 0.0f };
                em.Config.GravityModifier = 0.0f;
                em.Config.Shape.Type = ParticleEmitterShapeType::Point;

                auto& vfxComp = e.AddComponent<VFXComponent>();
                vfxComp.SetInlineDefinition(def);
                vfxComp.AutoPlay = true;
                vfxComp.Active = true;

                scene->OnRuntimeStart(nullptr);
                Kite::VFXSignificanceObserver obs{};
                obs.Valid = true;
                obs.CameraPosition = cam.GetPosition();
                scene->GetVFXSystem().SetSignificanceObserver(obs);

                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
                renderer.RenderScene(scene, cam, &col, &dep, settings, nullptr, viewTargets);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + ": RateOverDistance init render failed");

                tc.Translation = glm::vec3(1.0f, 0.0f, 0.0f);
                (void)e.RecomputeWorldTransform();
                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
                renderer.RenderScene(scene, cam, &col, &dep, settings, nullptr, viewTargets);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + ": RateOverDistance move render failed");

                const auto* inst = scene->GetVFXSystem().GetInstance(vfxComp.RuntimeHandle);
                uint64_t scenePoolKey = (inst && !inst->Emitters.empty()) ? inst->Emitters[0].GpuPoolKey : 0ull;
                ok &= Check(scenePoolKey != 0ull && inst->Emitters[0].ResolvedRoute == VFXExecutionRoute::GPU,
                            std::string(tag) + ": RateOverDistance entity must resolve to GPU route");

                VFXGpuPoolCountersReadback rb{};
                ok &= Check(renderer.InspectVFXGpuPoolCountersForTest(scenePoolKey, rb) && rb.Valid && rb.AliveCount == 10u,
                            std::string(tag) + ": Expected 10 interpolated particles along 1m travel, got " + std::to_string(rb.AliveCount));

                std::vector<VFXRenderParticle> distParticles;
                ok &= Check(renderer.InspectVFXRenderParticlesForTest(scenePoolKey, distParticles),
                            std::string(tag) + ": RateOverDistance particle readback failed");
                uint32_t strictMidCount = 0u;
                for (uint32_t pi = 0u; pi < std::min<uint32_t>(rb.AliveCount, static_cast<uint32_t>(distParticles.size())); ++pi) {
                    if (distParticles[pi].Position.x > 0.01f && distParticles[pi].Position.x < 0.99f) {
                        ++strictMidCount;
                    }
                }
                ok &= Check(strictMidCount == 10u,
                            std::string(tag) + ": RateOverDistance particles must interpolate smoothly between x=0 and x=1");

                // Teleport > TeleportThreshold (5m): jump to x=20m must emit 0 streak particles
                tc.Translation = glm::vec3(20.0f, 0.0f, 0.0f);
                (void)e.RecomputeWorldTransform();
                scene->ExecuteFixedTick(Timestep(1.0f / 60.0f), nullptr);
                renderer.RenderScene(scene, cam, &col, &dep, settings, nullptr, viewTargets);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + ": RateOverDistance teleport render failed");
                ok &= Check(renderer.InspectVFXGpuPoolCountersForTest(scenePoolKey, rb) && rb.Valid && rb.AliveCount == 10u,
                            std::string(tag) + ": TeleportThreshold cut must prevent streak spawns (expected AliveCount==10, got " +
                            std::to_string(rb.AliveCount) + ")");
                scene->OnRuntimeStop(nullptr);
            }

            // 3B. Bounded GPU Prewarm (30 ticks -> 60 particles; 900 requested ticks -> clamped to 600)
            {
                ParticleEmitterConfig cfg;
                cfg.MaxParticles = 1024u;
                cfg.EmissionRate = 120.0f;
                cfg.Lifetime = { 2.0f, 2.0f };
                cfg.Shape.Type = ParticleEmitterShapeType::Point;
                cfg.Modules.Emission = true;

                const uint64_t poolA = 0x390004ull;
                {
                    RenderWorld world{};
                    VFXLutAtlas atlas(128u);
                    VFXEmitterHeader hdr{};
                    world.VFX.EmitterHeaders.push_back(hdr);
                    world.VFX.Batches.push_back(MakeBasicBatch(poolA, 1024u));
                    auto step = BuildGpuStepFromConfig(poolA, cfg, atlas, world.VFX.GpuForceFields, 1ull, 0.0f, 0.5f, 0u, 0u, true);
                    step.PrewarmTickCount = 30u;
                    step.PrewarmStepDt = 1.0f / 60.0f;
                    world.VFX.GpuEmitters.push_back(step);
                    renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": Prewarm 30-tick render failed");
                    VFXGpuPoolCountersReadback rb{};
                    ok &= Check(renderer.InspectVFXGpuPoolCountersForTest(poolA, rb) && rb.Valid && rb.AliveCount == 60u,
                                std::string(tag) + ": Prewarm 30 ticks @120/s expected 60 alive, got " + std::to_string(rb.AliveCount));
                }

                const uint64_t poolB = 0x390005ull;
                {
                    ParticleEmitterConfig capCfg = cfg;
                    capCfg.EmissionRate = 60.0f;
                    capCfg.Lifetime = { 20.0f, 20.0f };
                    RenderWorld world{};
                    VFXLutAtlas atlas(128u);
                    VFXEmitterHeader hdr{};
                    world.VFX.EmitterHeaders.push_back(hdr);
                    world.VFX.Batches.push_back(MakeBasicBatch(poolB, 1024u));
                    auto step = BuildGpuStepFromConfig(poolB, capCfg, atlas, world.VFX.GpuForceFields, 1ull, 0.0f, 10.0f, 0u, 0u, true);
                    step.PrewarmTickCount = 900u; // Exceeds 600 cap
                    step.PrewarmStepDt = 1.0f / 60.0f;
                    world.VFX.GpuEmitters.push_back(step);
                    renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": Prewarm 900->600 cap render failed");
                    VFXGpuPoolCountersReadback rb{};
                    ok &= Check(renderer.InspectVFXGpuPoolCountersForTest(poolB, rb) && rb.Valid && rb.AliveCount == 600u,
                                std::string(tag) + ": Bounded Prewarm cap must clamp 900 ticks to 600 (expected 600 alive, got " +
                                std::to_string(rb.AliveCount) + ")");
                }
            }

            // 3C. LWC ViewOriginD Rebase in UpdateAndCompactCS
            {
                ParticleEmitterConfig cfg;
                cfg.MaxParticles = 64u;
                cfg.Lifetime = { 5.0f, 5.0f };
                cfg.InitialSpeed = { 0.0f, 0.0f };
                cfg.GravityModifier = 0.0f;
                cfg.Shape.Type = ParticleEmitterShapeType::Point;
                cfg.SimulationSpace = ParticleSimulationSpace::World;
                cfg.Modules.Forces = false;
                cfg.Modules.Size = false;
                cfg.Modules.Color = false;

                const uint64_t lwcPool = 0x390006ull;
                RenderWorld w1{};
                VFXLutAtlas atlas(128u);
                VFXEmitterHeader hdr{};
                hdr.LocalToWorld = glm::translate(glm::mat4(1.0f), glm::vec3(10.0f, 2.0f, -3.0f));
                w1.ViewOriginD = glm::dvec3(0.0, 0.0, 0.0);
                w1.HasViewOrigin = true;
                w1.VFX.ViewOriginD = w1.ViewOriginD;
                w1.VFX.HasViewOriginD = true;
                w1.VFX.EmitterHeaders.push_back(hdr);
                w1.VFX.Batches.push_back(MakeBasicBatch(lwcPool, 64u));
                auto step1 = BuildGpuStepFromConfig(lwcPool, cfg, atlas, w1.VFX.GpuForceFields, 1ull, 0.0f, 0.0f, 1u, 0u, true);
                step1.Params.LocalToWorld = hdr.LocalToWorld;
                w1.VFX.GpuEmitters.push_back(step1);
                renderer.RenderWorldView(w1, cam, &col, &dep, settings, nullptr, viewTargets, false);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(), std::string(tag) + ": LWC frame 1 failed");

                std::vector<VFXRenderParticle> p1;
                ok &= Check(renderer.InspectVFXRenderParticlesForTest(lwcPool, p1) && !p1.empty(),
                            std::string(tag) + ": LWC frame 1 readback failed");

                // Shift ViewOriginD across LWC tile boundary without advancing simulation tick
                RenderWorld w2 = w1;
                w2.ViewOriginD = glm::dvec3(10000.0, 0.0, -5000.0);
                w2.VFX.ViewOriginD = w2.ViewOriginD;
                w2.VFX.GpuEmitters[0].ResetPool = false;
                w2.VFX.GpuEmitters[0].Params.CountsAndSeed.y = 0u;
                w2.VFX.GpuEmitters[0].Params.FlagsAndBridge.w &= ~4u;
                renderer.RenderWorldView(w2, cam, &col, &dep, settings, nullptr, viewTargets, false);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(), std::string(tag) + ": LWC frame 2 failed");

                std::vector<VFXRenderParticle> p2;
                ok &= Check(renderer.InspectVFXRenderParticlesForTest(lwcPool, p2) && !p2.empty(),
                            std::string(tag) + ": LWC frame 2 readback failed");
                if (!p1.empty() && !p2.empty()) {
                    const glm::vec3 expected = p1[0].Position + glm::vec3(-10000.0f, 0.0f, 5000.0f);
                    ok &= Check(NearVec3(p2[0].Position, expected, 1e-3f),
                                std::string(tag) + ": LWC ViewOriginD particle rebase mismatch");
                }
            }
        }

        const uint64_t afterLutBytes =
            MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VFXCurveLUTs).CurrentBytes;
        ok &= Check(sawLutAlloc, std::string(tag) + ": MemoryDomain::VFXCurveLUTs never recorded > 0 bytes");
        ok &= Check(afterLutBytes == baselineLutBytes,
                    std::string(tag) + ": MemoryDomain::VFXCurveLUTs leaked bytes after shutdown");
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
