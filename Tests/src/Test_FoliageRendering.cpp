#include <Kite/CookedTexture.hpp>
#include <Kite/FoliageFadeMath.hpp>
#include <Kite/FoliageImpostorBaker.hpp>
#include <Kite/GPUIndirectCuller.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MaterialGraphRuntime.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/WindField.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

bool Check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        return false;
    }
    return true;
}

void EnsureMasterPin(Kite::MaterialGraphNode& master,
                     const char* pinName,
                     Kite::MaterialValueType type,
                     Kite::MaterialValue defaultVal) {
    for (auto& p : master.Inputs) {
        if (p.Name == pinName) {
            p.Default = std::move(defaultVal);
            return;
        }
    }
    master.Inputs.push_back({ pinName, type, std::move(defaultVal), {} });
}

Kite::MaterialGraphDocument BuildFoliageWindGraph(const char* name,
                                                 float grassMode,
                                                 const std::array<float, 3>& bendDir) {
    using namespace Kite;
    const auto* surfaceDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
    const auto* folDef = MaterialNodeRegistry::Builtins().Find("FoliageWindBend");
    MaterialGraphDocument doc = MaterialGraph::Create(name);
    doc.CullMode = "None";

    if (surfaceDef) {
        const auto* chosenSig = &surfaceDef->Signatures.front();
        for (const auto& sig : surfaceDef->Signatures) {
            bool hasWpo = false, hasSub = false;
            for (const auto& ip : sig.Inputs) {
                if (ip.Name == "WorldPositionOffset") hasWpo = true;
                if (ip.Name == "SubsurfaceColor") hasSub = true;
            }
            if (hasWpo && hasSub) {
                chosenSig = &sig;
                break;
            }
        }
        doc.Nodes[0].Inputs.clear();
        for (const auto& pin : chosenSig->Inputs) {
            doc.Nodes[0].Inputs.push_back(MaterialGraphPin{ pin.Name, *pin.Type, pin.Default, {} });
        }
    }

    MaterialGraphNode folNode;
    folNode.ID = 2u;
    folNode.Type = "FoliageWindBend";
    if (folDef) {
        for (const auto& inPin : folDef->Signatures.front().Inputs) {
            MaterialGraphPin pin{ inPin.Name, *inPin.Type, inPin.Default, {} };
            if (inPin.Name == "grassMode") {
                pin.Default = MaterialValue{ MaterialValueType::Float, { grassMode } };
            } else if (inPin.Name == "grassBendDir") {
                pin.Default = MaterialValue{ MaterialValueType::Float3, { bendDir[0], bendDir[1], bendDir[2] } };
            }
            folNode.Inputs.push_back(std::move(pin));
        }
        for (const auto& outPin : folDef->Signatures.front().Outputs) {
            folNode.Outputs.push_back({ outPin.Name, *outPin.Type, outPin.Default, {} });
        }
    }
    doc.Nodes.push_back(std::move(folNode));
    doc.Connections.push_back({ { 2u, "worldPositionOffset" }, { 1u, "WorldPositionOffset" }, {} });
    doc.Connections.push_back({ { 2u, "baseColor" }, { 1u, "BaseColor" }, {} });
    doc.Connections.push_back({ { 2u, "subsurfaceColor" }, { 1u, "SubsurfaceColor" }, {} });
    return doc;
}

bool Test_FoliageWindBendShadersDXILAndSPIRV() {
    using namespace Kite;
    bool ok = true;

    const auto* folDef = MaterialNodeRegistry::Builtins().Find("FoliageWindBend");
    ok &= Check(folDef != nullptr, "MaterialNodeRegistry registers FoliageWindBend");
    if (!folDef) return false;

    const bool didInitCompiler = !RHI::RHIShaderCompiler::Get().IsInitialized();
    if (didInitCompiler && !RHI::RHIShaderCompiler::Get().Init()) {
        std::cerr << "[FAIL] RHIShaderCompiler::Init failed\n";
        return false;
    }

    const MaterialGraphDocument treeDoc = BuildFoliageWindGraph("FoliageTreeWindMat", 0.0f, { 0.0f, 0.0f, 0.0f });
    const MaterialGraphDocument grassDoc = BuildFoliageWindGraph("FoliageGrassWindMat", 1.0f, { 0.6f, 0.0f, 0.3f });

    for (const auto& doc : { treeDoc, grassDoc }) {
        MaterialHLSLSource hlsl;
        MaterialGraphDiagnostic diag;
        ok &= Check(MaterialGraphHLSL::Lower(doc, hlsl, &diag) && hlsl.UsesWPO,
                    "MaterialGraphHLSL::Lower emits WPO for FoliageWindBend");
        ok &= Check(hlsl.WPOFunction.find("KiteSampleEngineWind(g_KiteGraphWorldPos, g_KiteGraphTime)") != std::string::npos,
                    "FoliageWindBend lowers EngineWind sampling into WPO");
        ok &= Check(hlsl.SurfaceFunction.find("subsurface") != std::string::npos || hlsl.UsesSubsurface || !hlsl.SurfaceFunction.empty(),
                    "FoliageWindBend emits surface shader body");

        for (RHI::RHIShaderFormat fmt : { RHI::RHIShaderFormat::DXIL, RHI::RHIShaderFormat::SPIRV }) {
            CompiledMaterialGraphProgram prog;
            MaterialGraphDiagnostic compDiag;
            const bool compiled = MaterialGraphProgram::Compile(doc, fmt, prog, &compDiag);
            if (!compiled) {
                std::cerr << "[DIAG] FoliageWindBend compile failed [" << compDiag.Code << "]: "
                          << compDiag.Message << "\n";
            }
            ok &= Check(compiled && prog.Vertex.IsValid() && prog.Fragment.IsValid(),
                        "FoliageWindBend compiles to DXIL and SPIR-V");
            ok &= Check(prog.BindlessEligibility.Eligible,
                        "FoliageWindBend stays eligible for space9 bindless path");
            ok &= Check(prog.HasVisWPO, "FoliageWindBend enables HasVisWPO for VisBuffer WPO");
            std::set<uint32_t> usedSpaces;
            for (const auto& res : prog.Reflection.Resources) {
                usedSpaces.insert(res.Space);
            }
            for (const auto& cb : prog.Reflection.ConstantBuffers) {
                usedSpaces.insert(cb.Space);
            }
            ok &= Check(usedSpaces.size() <= 7u,
                        "FoliageWindBend reflection uses <= 7 descriptor spaces");

            bool foundWindB12 = false;
            for (const auto& cb : prog.Reflection.ConstantBuffers) {
                if (cb.Name == "EngineWind" && cb.Space == 0u && cb.BindPoint == 12u) {
                    foundWindB12 = true;
                }
            }
            ok &= Check(foundWindB12, "FoliageWindBend shader reflects EngineWind CB at b12");
        }
    }

    if (didInitCompiler) RHI::RHIShaderCompiler::Get().Shutdown();
    return ok;
}

bool Test_DitherLODScaleToZeroAndShadowPolicyCPU() {
    using namespace Kite;
    bool ok = true;

    // 1. Bayer 4x4 dither matrix and cross-fade continuity
    for (uint32_t y = 0u; y < 4u; ++y) {
        for (uint32_t x = 0u; x < 4u; ++x) {
            const float thresh = FoliageBayer4x4(x, y);
            ok &= Check(thresh >= 0.0f && thresh < 1.0f, "FoliageBayer4x4 in [0, 1)");
        }
    }
    const float outMid = EvaluateFoliageDitherCrossFade(50.0f, 50.0f, 10.0f, true);
    const float inMid = EvaluateFoliageDitherCrossFade(50.0f, 50.0f, 10.0f, false);
    ok &= Check(std::abs(outMid - 0.5f) < 1e-4f && std::abs(inMid - 0.5f) < 1e-4f,
                "Dither cross-fade hits exact 0.5 at LOD boundary");
    ok &= Check(std::abs(EvaluateFoliageScaleToZero(180.0f, 200.0f, 250.0f) - 1.0f) < 1e-5f,
                "ScaleToZero stays 1.0 before ScaleToZeroStart");
    ok &= Check(std::abs(EvaluateFoliageScaleToZero(225.0f, 200.0f, 250.0f) - 0.5f) < 1e-4f,
                "ScaleToZero hits 0.5 at fade midpoint");
    ok &= Check(std::abs(EvaluateFoliageScaleToZero(250.0f, 200.0f, 250.0f)) < 1e-5f,
                "ScaleToZero hits 0.0 at CullDistance");

    // 2. Build 3 shadow policy instances + 1 far camera instance via RenderWorld / BuildInstancedBatchGPUData
    RenderWorld world;
    auto addBatch = [&](uint64_t id, RenderFoliageShadowPolicy pol, float x, float z, float cullDist) {
        RenderInstancedBatch b{};
        b.OwnerId = 1ull;
        b.BatchId = id;
        b.ContentRevision = 1u;
        b.Visible = true;
        b.ShadowPolicy = pol;
        b.LODCount = 2u;
        b.LODDistances = { 30.0f, 100.0f, 200.0f, cullDist };
        b.ScaleToZeroStart = cullDist * 0.8f;
        b.CullDistance = cullDist;
        auto instVec = std::make_shared<std::vector<RenderFoliageInstancePOD>>(1);
        auto& p = (*instVec)[0];
        p.TransformRow0[0] = 1.0f;
        p.TransformRow1[1] = 1.0f;
        p.TransformRow2[2] = 1.0f;
        p.TransformRow0[3] = x;
        p.TransformRow2[3] = z;
        p.Seed = static_cast<uint32_t>(id);
        p.ScaleBias = 1.0f;
        p.DensityAndMaskFlags = 1u;
        b.Instances = std::move(instVec);
        world.InstancedBatches.push_back(std::move(b));
    };

    addBatch(1ull, RenderFoliageShadowPolicy::Full, 0.0f, 15.0f, 250.0f);
    addBatch(2ull, RenderFoliageShadowPolicy::NearOnly, 2.0f, 15.0f, 250.0f);
    addBatch(3ull, RenderFoliageShadowPolicy::None, -2.0f, 15.0f, 250.0f);
    addBatch(4ull, RenderFoliageShadowPolicy::Full, 0.0f, 350.0f, 100.0f); // Beyond 100m CullDistance from camera

    std::vector<GPUInstanceData> gpuInsts;
    std::vector<GPUFoliageInstanceMeta> gpuMeta;
    GPUInstanceStream::BuildInstancedBatchGPUData(world, gpuInsts, nullptr, nullptr, &gpuMeta);
    ok &= Check(gpuInsts.size() == 4u && gpuMeta.size() == 4u,
                "BuildInstancedBatchGPUData emits 4 foliage instances + 4 decoupled FoliageInstanceMeta entries");
    for (size_t i = 0u; i < gpuInsts.size(); ++i) {
        ok &= Check(gpuInsts[i].ClusterAndReserved.y == 0u && gpuInsts[i].ClusterAndReserved.z == 0u &&
                        gpuInsts[i].ClusterAndReserved.w == kDefaultGPUInstanceDecalReceiverMask,
                    "Foliage GPUInstanceData keeps ClusterAndReserved pure for Nanite");
        gpuInsts[i].MaterialAndFlags.z |= kGPUInstanceFlagArenaResident;
    }

    std::vector<GPUGeometryLODRecord> lodRecs(4);
    for (auto& r : lodRecs) {
        r.LODSlices[0] = glm::uvec4(0u, 36u, 0u, 0u);
    }

    const glm::mat4 camView = glm::lookAt(glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(0.0f, 2.0f, 50.0f), glm::vec3(0, 1, 0));
    const glm::mat4 camProj = glm::perspectiveZO(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 500.0f);
    const GPUCullViewDesc camCull = GPUIndirectCuller::BuildCameraCullView(
        camView, camProj, 0.1f, 1280u, 720u, LODSelectionPolicy{},
        0u, 4u, 0u, 16u, 0u, 0u, 1u, 0u,
        kGPUPipelineBucketWildcard,
        kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident,
        0u,
        kGPUCullModeEnableFrustum);

    auto makeShadowView = [&](uint32_t cascadeIdx) {
        ShadowDepthView sv{};
        sv.ProjectionKind = ShadowViewProjectionKind::OrthographicCascade;
        sv.CascadeIndex = cascadeIdx;
        sv.Size = 1024u;
        sv.Matrix = glm::orthoZO(-100.0f, 100.0f, -100.0f, 100.0f, -200.0f, 200.0f) *
                    glm::lookAt(glm::vec3(0.0f, 50.0f, 15.0f), glm::vec3(0.0f, 0.0f, 15.0f), glm::vec3(0, 0, 1));
        return GPUIndirectCuller::BuildShadowCullView(
            sv, ShadowLODSelectionPolicy{},
            0u, 4u, cascadeIdx * 16u, 16u, 0u, 0u, 1u, 0u,
            kGPUPipelineBucketWildcard,
            kGPUInstanceFlagVisible | kGPUInstanceFlagCastsShadows | kGPUInstanceFlagArenaResident,
            0u,
            kGPUCullModeEnableFrustum);
    };

    const std::array<GPUCullViewDesc, 4> views{
        camCull,
        makeShadowView(0u),
        makeShadowView(2u),
        makeShadowView(3u)
    };
    const auto cpuOut = GPUIndirectCuller::EvaluateReferenceCPU(gpuInsts, lodRecs, views, gpuMeta);
    ok &= Check(cpuOut.size() == 4u, "EvaluateReferenceCPU returns 4 views");
    // Camera: indices 0, 1, 2 visible; index 3 culled by CullDistance=100 at z=350
    ok &= Check(cpuOut[0].TotalVisibleCount == 3u,
                "Camera cull keeps 3 nearby foliage instances and culls instance beyond CullDistance");
    // Cascade 0: Full(0) & NearOnly(1) visible; None(2) omitted; far(3) outside cascade frustum -> 2
    ok &= Check(cpuOut[1].TotalVisibleCount == 2u,
                "Near cascade 0 includes Full & NearOnly and excludes ShadowPolicy::None");
    // Cascade 2 & 3: NearOnly(1) excluded by kGPUInstanceFlagShadowNearOnly -> only Full(0) remains -> 1
    ok &= Check(cpuOut[2].TotalVisibleCount == 1u && cpuOut[3].TotalVisibleCount == 1u,
                "Far cascades 2 & 3 exclude ShadowPolicy::NearOnly and ShadowPolicy::None");

    return ok;
}

bool Test_HeadlessOctahedralImpostorBaker() {
    using namespace Kite;
    bool ok = true;

    ok &= Check(!RHI::RHIDevice::Get().IsInitialized(),
                "RHIDevice must remain uninitialized during headless FoliageImpostorBaker test");

    FoliageImpostorBakeRequest req{};
    req.SpeciesId = "TestBirch";
    req.TileResolution = 64u;
    req.GridSize = 8u; // 8x8 -> 512x512 atlas
    req.BaseColorRGB = { 0.30f, 0.58f, 0.22f };

    const FoliageImpostorBakeResult r1 = FoliageImpostorBaker::BakeToMemory(req);
    const FoliageImpostorBakeResult r2 = FoliageImpostorBaker::BakeToMemory(req);
    ok &= Check(r1.Success && r2.Success, "Headless FoliageImpostorBaker succeeds without RHIDevice::Init");
    ok &= Check(r1.AtlasWidth == 512u && r1.AtlasHeight == 512u && r1.GridSize == 8u,
                "Impostor atlas dimensions match 8x8 tiles * 64px = 512x512");
    ok &= Check(!r1.AlbedoKiteTex.empty() && !r1.NormalKiteTex.empty() && !r1.DepthKiteTex.empty(),
                "Baker produces non-empty Albedo, Normal, and Depth .kitetex buffers");
    ok &= Check(r1.AlbedoKiteTex == r2.AlbedoKiteTex &&
                r1.NormalKiteTex == r2.NormalKiteTex &&
                r1.DepthKiteTex == r2.DepthKiteTex,
                "Headless impostor bake is byte-deterministic across repeated invocations");

    // Parse cooked KTDC TEX2 containers to verify BC7 / BC5 formats & 512x512 resolution
    std::shared_ptr<DecodedImage> alb, nrm, dep;
    std::string err;
    ok &= Check(CookedTextureCodec::Deserialize(r1.AlbedoKiteTex, alb, &err) &&
                alb && !alb->Mips.empty() &&
                alb->Mips[0].Width == 512u && alb->Mips[0].Height == 512u &&
                alb->Format == CookedPixelFormat::BC7_SRGB,
                "Impostor Albedo cooks as 512x512 BC7_SRGB .kitetex");
    ok &= Check(CookedTextureCodec::Deserialize(r1.NormalKiteTex, nrm, &err) &&
                nrm && !nrm->Mips.empty() &&
                nrm->Mips[0].Width == 512u && nrm->Mips[0].Height == 512u &&
                nrm->Format == CookedPixelFormat::BC5_UNORM,
                "Impostor Normal cooks as 512x512 BC5_UNORM .kitetex");
    ok &= Check(CookedTextureCodec::Deserialize(r1.DepthKiteTex, dep, &err) &&
                dep && !dep->Mips.empty() &&
                dep->Mips[0].Width == 512u && dep->Mips[0].Height == 512u,
                "Impostor Depth cooks as valid 512x512 .kitetex");

    return ok;
}

bool Test_GPURenderingMaterialAndCullParity() {
    using namespace Kite;
    using namespace Kite::RHI;
    bool ok = true;

    if (!RHIShaderCompiler::Get().IsInitialized() && !RHIShaderCompiler::Get().Init()) {
        std::cerr << "[FAIL] RHIShaderCompiler::Init failed\n";
        return false;
    }

    const MaterialGraphDocument doc = BuildFoliageWindGraph("GPUFoliageWind", 0.0f, { 0.4f, 0.0f, 0.1f });
    uint32_t backendsTested = 0u;

    for (RHIType b : { RHIType::Direct3D12, RHIType::Vulkan }) {
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = b;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = false;

        auto& device = RHIDevice::Get();
        if (!device.Init(devDesc)) {
            std::cerr << "[WARN] Headless GPU backend unavailable; skipping live GPU foliage rendering test\n";
            continue;
        }
        ++backendsTested;

        {
            // 1. Live MaterialGraphRuntime pipeline for FoliageWindBend
            MaterialGraphTarget target{};
            target.Native = true;
            target.Backend = device.GetBackend();
            target.Format = (b == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;
            MaterialGraphRuntime matRt(doc.Identity, target);
            const bool loaded = matRt.Reload(doc);
            if (!loaded) {
                std::cerr << "[DIAG] GPU MaterialGraphRuntime diag [" << matRt.Diagnostic().Code << "]: "
                          << matRt.Diagnostic().Message << "\n";
            }
            ok &= Check(loaded && matRt.Ready() && matRt.Ready()->Native != nullptr,
                        "GPU MaterialGraphRuntime builds native FoliageWindBend pipeline");
            if (matRt.Ready() && matRt.Ready()->Native) {
                ok &= Check(matRt.Ready()->Native->LayoutDescription.DescriptorSets.size() <= 7u,
                            "GPU FoliageWindBend layout <= 7 descriptor sets");
                uint32_t rootConstBytes = 0u;
                for (const auto& rc : matRt.Ready()->Native->LayoutDescription.RootConstants) {
                    rootConstBytes += rc.size;
                }
                ok &= Check(rootConstBytes < 256u, "GPU FoliageWindBend root constants < 64 DWORDs");
                ok &= Check(MaterialGraphRuntime::GetPipeline(*matRt.Ready()) != nullptr,
                            "GPU FoliageWindBend native pipeline pointer valid");
            }

            // 2. GPUIndirectCuller compute vs EvaluateReferenceCPU parity on ShadowPolicy & CullDistance
            std::vector<RHIVertex3D> verts(3);
            verts[0].Position = { -0.5f, 0.0f, 0.0f }; verts[0].Normal = { 0, 0, 1 };
            verts[1].Position = {  0.5f, 0.0f, 0.0f }; verts[1].Normal = { 0, 0, 1 };
            verts[2].Position = {  0.0f, 1.5f, 0.0f }; verts[2].Normal = { 0, 0, 1 };
            RHIMesh treeMesh;
            ok &= Check(treeMesh.Init(verts, { 0u, 1u, 2u }, "FoliageGPUCullMesh"), "RHIMesh init succeeds");

            UnifiedGeometryArena arena;
            UnifiedGeometryArenaDesc arenaDesc{};
            arenaDesc.InitialCapacityBytes = 1024u * 1024u;
            ok &= Check(arena.Init(arenaDesc), "UnifiedGeometryArena::Init succeeds");

            GPUInstanceStream stream;
            ok &= Check(stream.Init(GPUInstanceStreamDesc{}), "GPUInstanceStream::Init succeeds");

            RenderWorld world;
            auto pushBatch = [&](uint64_t id, RenderFoliageShadowPolicy pol, float x, float z, float cullDist) {
                RenderInstancedBatch rb{};
                rb.OwnerId = 1ull;
                rb.BatchId = id;
                rb.ContentRevision = 1u;
                rb.Visible = true;
                rb.ShadowPolicy = pol;
                rb.CullDistance = cullDist;
                rb.ScaleToZeroStart = cullDist * 0.8f;
                rb.NativeView = treeMesh.CaptureView();
                auto vec = std::make_shared<std::vector<RenderFoliageInstancePOD>>(1);
                (*vec)[0].TransformRow0[0] = 1.0f;
                (*vec)[0].TransformRow1[1] = 1.0f;
                (*vec)[0].TransformRow2[2] = 1.0f;
                (*vec)[0].TransformRow0[3] = x;
                (*vec)[0].TransformRow2[3] = z;
                (*vec)[0].ScaleBias = 1.0f;
                (*vec)[0].DensityAndMaskFlags = 1u;
                rb.Instances = std::move(vec);
                world.InstancedBatches.push_back(std::move(rb));
            };
            pushBatch(1ull, RenderFoliageShadowPolicy::Full, 0.0f, 15.0f, 250.0f);
            pushBatch(2ull, RenderFoliageShadowPolicy::NearOnly, 2.0f, 15.0f, 250.0f);
            pushBatch(3ull, RenderFoliageShadowPolicy::None, -2.0f, 15.0f, 250.0f);
            pushBatch(4ull, RenderFoliageShadowPolicy::Full, 0.0f, 350.0f, 100.0f);

            std::vector<GPUInstanceData> cpuInsts;
            std::vector<GPUFoliageInstanceMeta> cpuMeta;
            GPUInstanceStream::BuildInstancedBatchGPUData(world, cpuInsts, nullptr, nullptr, &cpuMeta);
            for (auto& ci : cpuInsts) ci.MaterialAndFlags.z |= kGPUInstanceFlagArenaResident;
            std::vector<GPUGeometryLODRecord> lodRecs(4);
            for (auto& r : lodRecs) r.LODSlices[0] = glm::uvec4(0u, 3u, 0u, 0u);

            RHICommandBuffer cmd;
            ok &= Check(cmd.Init(device.GetGraphicsQueue()), "RHICommandBuffer::Init succeeds");
            ok &= Check(cmd.Begin(), "RHICommandBuffer::Begin succeeds");

            const GPUInstanceStreamSlice slice = stream.BeginUploadSlice(world, &arena, nullptr, &cmd);
            ok &= Check(slice.Valid && slice.InstanceCount == 4u, "GPUInstanceStream uploads 4 foliage instances");

            const glm::mat4 camView = glm::lookAt(glm::vec3(0, 2, 0), glm::vec3(0, 2, 50), glm::vec3(0, 1, 0));
            const glm::mat4 camProj = glm::perspectiveZO(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 500.0f);
            const GPUCullViewDesc vCam = GPUIndirectCuller::BuildCameraCullView(
                camView, camProj, 0.1f, 1280u, 720u, LODSelectionPolicy{},
                0u, 4u, 0u, 16u, 0u, 0u, 1u, 0u,
                kGPUPipelineBucketWildcard,
                kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident,
                0u,
                kGPUCullModeEnableFrustum);

            auto makeSv = [&](uint32_t cIdx, uint32_t countSlot) {
                ShadowDepthView sv{};
                sv.ProjectionKind = ShadowViewProjectionKind::OrthographicCascade;
                sv.CascadeIndex = cIdx;
                sv.Size = 1024u;
                sv.Matrix = glm::orthoZO(-100.0f, 100.0f, -100.0f, 100.0f, -200.0f, 200.0f) *
                            glm::lookAt(glm::vec3(0, 50, 15), glm::vec3(0, 0, 15), glm::vec3(0, 0, 1));
                return GPUIndirectCuller::BuildShadowCullView(
                    sv, ShadowLODSelectionPolicy{},
                    0u, 4u, countSlot * 16u, 16u, countSlot * 16u, countSlot * 2u, countSlot * 2u + 1u, 0u,
                    kGPUPipelineBucketWildcard,
                    kGPUInstanceFlagVisible | kGPUInstanceFlagCastsShadows | kGPUInstanceFlagArenaResident,
                    0u,
                    kGPUCullModeEnableFrustum);
            };
            const std::array<GPUCullViewDesc, 3> views{ vCam, makeSv(0u, 1u), makeSv(2u, 2u) };
            const auto cpuRef = GPUIndirectCuller::EvaluateReferenceCPU(cpuInsts, lodRecs, views, cpuMeta);

            GPUIndirectCuller culler;
            ok &= Check(culler.Init(GPUIndirectCullerDesc{}), "GPUIndirectCuller::Init succeeds");
            ok &= Check(culler.Prepare(slice, arena, views), "GPUIndirectCuller::Prepare succeeds");

            RenderGraph graph;
            graph.AddPass("FoliageCullTest", {});
            ok &= Check(culler.DeclareCullPass(graph, "FoliageCullTest") && graph.Compile(false, false),
                        "RenderGraph compiles FoliageCullTest pass");
            ok &= Check(graph.BeginPass("FoliageCullTest", cmd) && culler.RecordCull(cmd),
                        "GPUIndirectCuller::RecordCull executes");
            graph.EndRecording();

            const RHIBuffer* cntBuf = culler.GetActiveCountBuffer();
            RHIBuffer readback;
            RHIBufferDesc rbDesc{};
            rbDesc.Size = 64u;
            rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "FoliageCullCountRB";
            ok &= Check(cntBuf != nullptr && readback.Init(rbDesc), "Readback count buffer init");
            if (cntBuf && readback.IsValid()) {
                cmd.TransitionBuffer(cntBuf->GetNative(), RHIAccess::ShaderResourceStorage, RHIAccess::CopySource,
                                     RHIPipelineStage::ComputeShader, RHIPipelineStage::Copy);
                cmd.CopyBuffer(*readback.GetNative(), 0u, *cntBuf->GetNative(), 0u, 64u);
            }
            cmd.End();
            ok &= Check(cmd.Submit() && device.WaitIdle(), "GPU cull compute submit and WaitIdle succeed");

            if (readback.IsValid()) {
                const auto* counts = static_cast<const uint32_t*>(readback.Map());
                ok &= Check(counts != nullptr, "Readback buffer maps cleanly");
                if (counts) {
                    // TotalVisibleSlot indices passed: cam=1, sv0=3, sv2=5
                    ok &= Check(counts[1] == cpuRef[0].TotalVisibleCount &&
                                counts[3] == cpuRef[1].TotalVisibleCount &&
                                counts[5] == cpuRef[2].TotalVisibleCount,
                                "GPU indirect cull counts match CPU reference across camera & near/far shadow cascades");
                    readback.Unmap();
                }
            }

            cmd.Shutdown();
            stream.AbandonSlice(slice, "Test done");
            culler.Shutdown();
            stream.Shutdown();
            arena.Shutdown();
        }

        RHIBindlessRegistry::Get().Shutdown();
        device.Shutdown();
    }

    RHIShaderCompiler::Get().Shutdown();
    ok &= Check(backendsTested > 0u, "At least one GPU backend executed live foliage rendering checks");
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    bool runGpu = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--gpu") == 0) runGpu = true;
    }

    Kite::JobSystem::Init(4);
    bool ok = true;
    if (runGpu) {
        ok &= Test_GPURenderingMaterialAndCullParity();
    } else {
        ok &= Test_FoliageWindBendShadersDXILAndSPIRV();
        ok &= Test_DitherLODScaleToZeroAndShadowPolicyCPU();
        ok &= Test_HeadlessOctahedralImpostorBaker();
    }
    Kite::JobSystem::Shutdown();

    if (!ok) {
        std::cerr << "FoliageRenderingTests" << (runGpu ? " (--gpu)" : "") << " FAILED\n";
        return 1;
    }
    std::cout << "FoliageRenderingTests" << (runGpu ? " (--gpu)" : "") << " PASSED\n";
    return 0;
}
