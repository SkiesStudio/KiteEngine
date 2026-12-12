#include "Test_MinimalRenderSettings.hpp"

#include <Kite/AssetSerializer.hpp>
#include <Kite/GPUIndirectCuller.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/GPUInstanceStream.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/PersistentGrassBendMap.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/WindRenderTypes.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace Kite;

bool Check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        return false;
    }
    return true;
}

struct ScopedTempFile {
    std::filesystem::path Path;
    ~ScopedTempFile() {
        std::error_code ec;
        if (!Path.empty()) {
            std::filesystem::remove(Path, ec);
            const auto cachePath = AssetSerializer::GetCachePathFor(Path);
            if (!cachePath.empty()) {
                std::filesystem::remove(cachePath, ec);
            }
        }
    }
};

std::filesystem::path CreateTempFoliageTriKite(const char* fileName) {
    const std::filesystem::path outPath = std::filesystem::temp_directory_path() / fileName;
    const std::vector<glm::vec3> verts = {
        { -2.0f, -1.0f, 0.0f },
        {  2.0f, -1.0f, 0.0f },
        {  0.0f,  3.0f, 0.0f }
    };
    const std::vector<u32> indices = { 0u, 1u, 2u, 0u, 2u, 1u };
    const std::vector<glm::vec3> normals = {
        { 0.0f, 0.0f, 1.0f },
        { 0.0f, 0.0f, 1.0f },
        { 0.0f, 0.0f, 1.0f }
    };
    const std::vector<glm::vec2> uvs = {
        { 0.0f, 0.0f },
        { 1.0f, 0.0f },
        { 0.5f, 1.0f }
    };
    if (!AssetSerializer::ExportMeshToKite(
            outPath,
            "M45C22FoliageTri",
            verts,
            indices,
            1,
            1.0f,
            glm::vec4(0.20f, 0.85f, 0.25f, 1.0f),
            glm::vec4(0.15f, 0.65f, 0.20f, 1.0f),
            normals,
            uvs)) {
        return {};
    }
    return outPath;
}

MaterialGraphDocument BuildFoliageBendGraph(const char* name) {
    const auto* surfaceDef = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
    const auto* folDef = MaterialNodeRegistry::Builtins().Find("FoliageWindBend");
    MaterialGraphDocument doc = MaterialGraph::Create(name);
    doc.CullMode = "None";

    if (surfaceDef) {
        const auto* chosenSig = &surfaceDef->Signatures.front();
        for (const auto& sig : surfaceDef->Signatures) {
            bool hasWpo = false;
            bool hasSub = false;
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
                pin.Default = MaterialValue{ MaterialValueType::Float, { 1.0f } };
            } else if (inPin.Name == "windStrength") {
                pin.Default = MaterialValue{ MaterialValueType::Float, { 0.85f } };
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

bool Test_FoliageMetaLayoutAndClusterPurity() {
    bool ok = true;
    ok &= Check(sizeof(GPUFoliageInstanceMeta) == 32u, "GPUFoliageInstanceMeta is exactly 32 bytes");
    ok &= Check(sizeof(GPUInstanceData) == 256u, "GPUInstanceData remains 256 bytes");
    ok &= Check(sizeof(RenderWindEnvironment) == 3664u, "RenderWindEnvironment is 3664 bytes with bend + MPC metadata");

    RenderWorld world{};
    RenderInstancedBatch batch{};
    batch.OwnerId = 77ull;
    batch.BatchId = 101ull;
    batch.ContentRevision = 1u;
    batch.Visible = true;
    batch.CullDistance = 140.0f;
    batch.ScaleToZeroStart = 110.0f;
    batch.DitherTransitionWidth = 10.0f;
    batch.ShadowPolicy = RenderFoliageShadowPolicy::NearOnly;

    auto insts = std::make_shared<std::vector<RenderFoliageInstancePOD>>(2);
    (*insts)[0].TransformRow0[3] = 3.0f;
    (*insts)[0].TransformRow2[3] = -12.0f;
    (*insts)[0].Seed = 0x12345678u;
    (*insts)[0].GroundColorTintRGBA8 = 0xFF33AA55u;
    (*insts)[1].TransformRow0[3] = -4.0f;
    (*insts)[1].TransformRow2[3] = -25.0f;
    (*insts)[1].Seed = 0x87654321u;
    (*insts)[1].GroundColorTintRGBA8 = 0xFF44BB66u;
    batch.Instances = insts;
    batch.VisibilityBitmask.assign(1u, ~0ull);
    world.InstancedBatches.push_back(std::move(batch));

    std::vector<GPUInstanceData> gpuInsts;
    std::vector<GPUFoliageInstanceMeta> gpuMeta;
    GPUInstanceStream::BuildInstancedBatchGPUData(world, gpuInsts, nullptr, nullptr, &gpuMeta);

    ok &= Check(gpuInsts.size() == 2u && gpuMeta.size() == 2u,
                "BuildInstancedBatchGPUData produces 1:1 GPUInstanceData and GPUFoliageInstanceMeta");
    for (size_t i = 0; i < gpuInsts.size(); ++i) {
        ok &= Check(gpuInsts[i].ClusterAndReserved.y == 0u &&
                    gpuInsts[i].ClusterAndReserved.z == 0u &&
                    gpuInsts[i].ClusterAndReserved.w == kDefaultGPUInstanceDecalReceiverMask,
                    "ClusterAndReserved.yz and .w stay reserved for Nanite CBVH and DecalReceiverMask");
        ok &= Check(std::abs(gpuMeta[i].ScaleToZeroStart - 110.0f) < 1e-4f &&
                    std::abs(gpuMeta[i].CullDistance - 140.0f) < 1e-4f &&
                    std::abs(gpuMeta[i].DitherTransitionWidth - 10.0f) < 1e-4f,
                    "GPUFoliageInstanceMeta stores exact fade parameters");
        ok &= Check(gpuMeta[i].GroundColorTintRGBA8 == (*insts)[i].GroundColorTintRGBA8 &&
                    gpuMeta[i].Seed == (*insts)[i].Seed,
                    "GPUFoliageInstanceMeta stores GroundColorTintRGBA8 and Seed");
    }
    return ok;
}

bool Test_InstancedBatchResourceResolutionCPU() {
    bool ok = true;
    ScopedTempFile tmp{};
    tmp.Path = CreateTempFoliageTriKite("kite_m45_c22_cpu_tri.kiteasset");
    ok &= Check(!tmp.Path.empty() && std::filesystem::exists(tmp.Path),
                "CreateTempFoliageTriKite writes valid temp .kiteasset mesh");

    RenderWorld world{};
    RenderInstancedBatch batch{};
    batch.OwnerId = 1ull;
    batch.BatchId = 2ull;
    batch.Visible = true;
    batch.LODCount = 2u;
    batch.MeshPaths[0] = tmp.Path.string();
    batch.MeshPaths[1] = tmp.Path.string();
    batch.MaterialPath = "Assets/Materials/TestNonExistent_M45.kiteasset";
    auto insts = std::make_shared<std::vector<RenderFoliageInstancePOD>>(1);
    batch.Instances = insts;
    world.InstancedBatches.push_back(std::move(batch));

    ok &= Check(ResolveRenderWorldResources(world),
                "ResolveRenderWorldResources succeeds gracefully when native RHI is offline");
    ok &= Check(world.InstancedBatches[0].Material.MaterialPath == "Assets/Materials/TestNonExistent_M45.kiteasset",
                "ResolveRenderWorldResources propagates Batch.MaterialPath to Material snapshot");
    return ok;
}

bool Test_ComputeBendAndFoliageShadersDXILAndSPIRV() {
    bool ok = true;
    const bool didInit = !RHI::RHIShaderCompiler::Get().IsInitialized();
    if (didInit && !RHI::RHIShaderCompiler::Get().Init()) {
        return Check(false, "RHIShaderCompiler::Init failed");
    }

    auto& compiler = RHI::RHIShaderCompiler::Get();
    auto& library = RHI::RHIShaderLibrary::Get();

    RHI::LoadedShaderSource bendCS{};
    RHI::LoadedShaderSource fwdPBR{};
    std::string loadErr;
    ok &= Check(library.LoadShader("GrassBendMapUpdateCS.hlsl", bendCS, &loadErr),
                "RHIShaderLibrary loads GrassBendMapUpdateCS.hlsl: " + loadErr);
    ok &= Check(library.LoadShader("ForwardPBR.hlsl", fwdPBR, &loadErr),
                "RHIShaderLibrary loads ForwardPBR.hlsl: " + loadErr);

    for (RHI::RHIShaderFormat fmt : { RHI::RHIShaderFormat::DXIL, RHI::RHIShaderFormat::SPIRV }) {
        const char* fmtName = (fmt == RHI::RHIShaderFormat::DXIL) ? "DXIL" : "SPIRV";

        {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = bendCS.Source;
            cd.SourcePath = bendCS.VirtualPath;
            cd.IncludeDirs = bendCS.IncludeDirs;
            cd.EntryPoint = "CSMain";
            cd.Stage = RHI::RHIShaderStage::Compute;
            cd.Format = fmt;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            const auto res = compiler.Compile(cd);
            ok &= Check(res.Success && res.Bytecode.IsValid(),
                        std::string("GrassBendMapUpdateCS compiles to ") + fmtName + ": " + res.ErrorMessage);
        }

        const std::vector<RHI::RHIShaderMacro> indirectMacros = {
            { "KITE_INDIRECT_ARENA_FORWARD", "1" },
            { "KITE_BINDLESS_CUBE_CAPACITY", "64" }
        };
        {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = fwdPBR.Source;
            cd.SourcePath = fwdPBR.VirtualPath;
            cd.IncludeDirs = fwdPBR.IncludeDirs;
            cd.EntryPoint = "VSMainIndirectArena";
            cd.Stage = RHI::RHIShaderStage::Vertex;
            cd.Format = fmt;
            cd.Macros = indirectMacros;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            const auto res = compiler.Compile(cd);
            ok &= Check(res.Success && res.Bytecode.IsValid(),
                        std::string("ForwardPBR VSMainIndirectArena compiles to ") + fmtName + ": " + res.ErrorMessage);
        }
        {
            RHI::RHIShaderCompileDesc cd{};
            cd.Source = fwdPBR.Source;
            cd.SourcePath = fwdPBR.VirtualPath;
            cd.IncludeDirs = fwdPBR.IncludeDirs;
            cd.EntryPoint = "PSMain";
            cd.Stage = RHI::RHIShaderStage::Fragment;
            cd.Format = fmt;
            cd.Macros = indirectMacros;
            cd.ShaderModel = "6_0";
            cd.HLSLVersion = "2021";
            const auto res = compiler.Compile(cd);
            ok &= Check(res.Success && res.Bytecode.IsValid(),
                        std::string("ForwardPBR PSMain (indirect) compiles to ") + fmtName + ": " + res.ErrorMessage);
        }

        const MaterialGraphDocument doc = BuildFoliageBendGraph("M45C22BendMat");
        CompiledMaterialGraphProgram prog;
        MaterialGraphDiagnostic diag;
        const bool compiled = MaterialGraphProgram::Compile(doc, fmt, prog, &diag);
        ok &= Check(compiled && prog.Vertex.IsValid() && prog.Fragment.IsValid(),
                    std::string("FoliageWindBend MaterialGraph compiles to ") + fmtName + ": " + diag.Message);
        ok &= Check(prog.Graph.WPOFunction.find("KiteSampleGrassBendTexture") != std::string::npos,
                    std::string("FoliageWindBend WPO emits KiteSampleGrassBendTexture (") + fmtName + ")");

        bool windCB1104 = false;
        for (const auto& cb : prog.Reflection.ConstantBuffers) {
            if (cb.Name == "EngineWind" && cb.Space == 0u && cb.BindPoint == 12u &&
                cb.Size == sizeof(RenderWindEnvironment)) {
                windCB1104 = true;
            }
        }
        ok &= Check(windCB1104,
                    std::string("FoliageWindBend reflects ") + std::to_string(sizeof(RenderWindEnvironment)) + "-byte EngineWind CB at b12 (" + fmtName + ")");
    }

    if (didInit) {
        compiler.Shutdown();
    }
    return ok;
}

bool Test_PersistentGrassBendMapCPUStepParity() {
    bool ok = true;
    PersistentGrassBendMap map;
    ok &= Check(map.Init({ 64u, 32.0f, 1.5f }), "PersistentGrassBendMap::Init succeeds (CPU)");

    RenderFoliageBendStamp stamp{};
    stamp.Position = { 0.5f, 0.0f, 0.5f };
    stamp.Radius = 3.0f;
    stamp.Velocity = { 2.0f, 0.0f, 0.0f };
    stamp.Strength = 1.0f;

    map.Step({ 0.0f, 0.0f }, 0.016f, std::span<const RenderFoliageBendStamp>(&stamp, 1u), false);
    const glm::vec2 b0 = map.SampleBilinear(1.25f, 0.5f);
    ok &= Check(glm::length(b0) > 0.25f && b0.x > 0.1f,
                "CPU PersistentGrassBendMap registers directional stamp deflection");

    map.Step({ 0.0f, 0.0f }, 0.6f, {}, false);
    const glm::vec2 b1 = map.SampleBilinear(1.25f, 0.5f);
    ok &= Check(glm::length(b1) > 0.05f && glm::length(b1) < glm::length(b0) * 0.6f,
                "CPU PersistentGrassBendMap decays deflection over dt");

    map.Step({ 4.0f, 0.0f }, 0.0f, {}, false);
    const glm::vec2 b2 = map.SampleBilinear(1.25f, 0.5f);
    ok &= Check(std::abs(glm::length(b2) - glm::length(b1)) < 0.08f,
                "CPU PersistentGrassBendMap preserves deflection across camera scroll");

    map.Shutdown();
    return ok;
}

RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
    using RHI::RHIResourceLayout;
    switch (layout) {
        case nri::Layout::COLOR_ATTACHMENT:         return RHIResourceLayout::ColorAttachment;
        case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
        case nri::Layout::DEPTH_STENCIL_READONLY:   return RHIResourceLayout::DepthStencilRead;
        case nri::Layout::SHADER_RESOURCE:          return RHIResourceLayout::ShaderResource;
        case nri::Layout::SHADER_RESOURCE_STORAGE:  return RHIResourceLayout::ShaderResourceStorage;
        case nri::Layout::COPY_SOURCE:              return RHIResourceLayout::CopySource;
        case nri::Layout::COPY_DESTINATION:         return RHIResourceLayout::CopyDest;
        case nri::Layout::PRESENT:                  return RHIResourceLayout::Present;
        default:                                    return RHIResourceLayout::ShaderResource;
    }
}

bool ReadbackRG16F(RHI::RHIDevice& device,
                    const RHI::RHITexture& tex,
                    std::vector<glm::vec2>& outTexels) {
    if (!tex.IsValid() || !device.WaitIdle()) return false;
    const uint32_t w = tex.GetWidth();
    const uint32_t h = tex.GetHeight();
    const uint64_t rawRowPitch = static_cast<uint64_t>(w) * 4ull;
    const uint64_t rowPitch = (rawRowPitch + 255ull) & ~255ull;
    const uint64_t bytes = rowPitch * h;

    RHI::RHIBuffer rb;
    RHI::RHIBufferDesc bd{};
    bd.Size = bytes;
    bd.Usage = RHI::RHIBufferUsage::None;
    bd.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
    bd.DebugName = "M45C22BendReadback";
    if (!rb.Init(bd)) return false;

    const auto lease = device.GetResources().AcquireNative(tex.GetNative());
    const auto state = lease
        ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
        : std::nullopt;
    const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;

    RHI::RHICommandBuffer cmd;
    if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
    cmd.KeepAlive(tex.AcquireLease());
    cmd.KeepAlive(rb.AcquireLease());
    if (curLayout != RHI::RHIResourceLayout::CopySource) {
        cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);
    }
    nri::TextureDataLayoutDesc dl{};
    dl.rowPitch = static_cast<uint32_t>(rowPitch);
    dl.slicePitch = static_cast<uint32_t>(bytes);
    nri::TextureRegionDesc region{};
    region.width = static_cast<nri::Dim_t>(w);
    region.height = static_cast<nri::Dim_t>(h);
    region.depth = 1u;
    cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
    if (curLayout != RHI::RHIResourceLayout::CopySource) {
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, curLayout);
    }
    if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

    const void* mapped = rb.Map();
    if (!mapped) return false;
    outTexels.resize(static_cast<size_t>(w) * h);
    const auto* srcBytes = static_cast<const uint8_t*>(mapped);
    for (uint32_t y = 0u; y < h; ++y) {
        const auto* row = reinterpret_cast<const uint16_t*>(srcBytes + static_cast<size_t>(y) * rowPitch);
        for (uint32_t x = 0u; x < w; ++x) {
            outTexels[static_cast<size_t>(y) * w + x] = glm::vec2(
                glm::unpackHalf1x16(row[static_cast<size_t>(x) * 2u + 0u]),
                glm::unpackHalf1x16(row[static_cast<size_t>(x) * 2u + 1u]));
        }
    }
    rb.Unmap();
    return true;
}

bool ReadbackRGBA8(RHI::RHIDevice& device,
                   const RHI::RHITexture& tex,
                   std::vector<glm::u8vec4>& outPixels) {
    if (!tex.IsValid() || !device.WaitIdle()) return false;
    const uint32_t w = tex.GetWidth();
    const uint32_t h = tex.GetHeight();
    const uint64_t rawRowPitch = static_cast<uint64_t>(w) * 4ull;
    const uint64_t rowPitch = (rawRowPitch + 255ull) & ~255ull;
    const uint64_t bytes = rowPitch * h;

    RHI::RHIBuffer rb;
    RHI::RHIBufferDesc bd{};
    bd.Size = bytes;
    bd.Usage = RHI::RHIBufferUsage::None;
    bd.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
    bd.DebugName = "M45C22ColorReadback";
    if (!rb.Init(bd)) return false;

    const auto lease = device.GetResources().AcquireNative(tex.GetNative());
    const auto state = lease
        ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
        : std::nullopt;
    const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;

    RHI::RHICommandBuffer cmd;
    if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
    cmd.KeepAlive(tex.AcquireLease());
    cmd.KeepAlive(rb.AcquireLease());
    if (curLayout != RHI::RHIResourceLayout::CopySource) {
        cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);
    }
    nri::TextureDataLayoutDesc dl{};
    dl.rowPitch = static_cast<uint32_t>(rowPitch);
    dl.slicePitch = static_cast<uint32_t>(bytes);
    nri::TextureRegionDesc region{};
    region.width = static_cast<nri::Dim_t>(w);
    region.height = static_cast<nri::Dim_t>(h);
    region.depth = 1u;
    cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
    if (curLayout != RHI::RHIResourceLayout::CopySource) {
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, curLayout);
    }
    if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

    const void* mapped = rb.Map();
    if (!mapped) return false;
    outPixels.resize(static_cast<size_t>(w) * h);
    const auto* srcBytes = static_cast<const uint8_t*>(mapped);
    for (uint32_t y = 0u; y < h; ++y) {
        std::memcpy(
            outPixels.data() + static_cast<size_t>(y) * w,
            srcBytes + static_cast<size_t>(y) * rowPitch,
            static_cast<size_t>(w) * 4u);
    }
    rb.Unmap();
    return true;
}

glm::vec2 SampleUnpackedBend(const std::vector<glm::vec2>& texels,
                             uint32_t res,
                             const glm::vec2& originXZ,
                             float coverageMeters,
                             float worldX,
                             float worldZ) {
    const float u = (worldX - originXZ.x) / coverageMeters;
    const float v = (worldZ - originXZ.y) / coverageMeters;
    if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) return glm::vec2(0.0f);
    const uint32_t x = std::min(res - 1u, static_cast<uint32_t>(u * static_cast<float>(res)));
    const uint32_t y = std::min(res - 1u, static_cast<uint32_t>(v * static_cast<float>(res)));
    return texels[static_cast<size_t>(y) * res + x];
}

bool RunGPUBackendSuite(RHI::RHIType backend) {
    using namespace Kite::RHI;
    bool ok = true;
    const char* tag = (backend == RHIType::Vulkan) ? "Vulkan" : "D3D12";

    RHIDeviceDesc devDesc{};
    devDesc.PreferredBackend = backend;
    devDesc.AllowFallback = false;
    devDesc.Headless = true;
    devDesc.EnableValidation = true;

    auto& device = RHIDevice::Get();
    if (!device.Init(devDesc)) {
        std::cerr << "[WARN] " << tag << " headless GPU unavailable; skipping backend\n";
        return false;
    }

    const bool didInitCompiler = !RHIShaderCompiler::Get().IsInitialized();
    if (didInitCompiler && !RHIShaderCompiler::Get().Init()) {
        device.Shutdown();
        return Check(false, std::string(tag) + ": RHIShaderCompiler::Init failed");
    }

    const bool didInitBindless = !RHIBindlessRegistry::Get().IsInitialized();
    if (didInitBindless && !RHIBindlessRegistry::Get().Init(2048u)) {
        if (didInitCompiler) RHIShaderCompiler::Get().Shutdown();
        device.Shutdown();
        return Check(false, std::string(tag) + ": RHIBindlessRegistry::Init failed");
    }

    {
        // 1. Live PersistentGrassBendMap::StepGPU Compute Readback Test
        PersistentGrassBendMap bendMap;
        ok &= Check(bendMap.Init({ 64u, 32.0f, 1.5f }), std::string(tag) + ": PersistentGrassBendMap::Init succeeds");

        auto dispatchStep = [&](const glm::vec2& center, float dt, std::span<const RenderFoliageBendStamp> stamps) -> bool {
            RHICommandBuffer cmd;
            if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
            if (!bendMap.StepGPU(cmd, center, dt, stamps)) return false;
            return cmd.End() && cmd.Submit() && device.WaitIdle();
        };

        RenderFoliageBendStamp stamp{};
        stamp.Position = { 0.5f, 0.0f, 0.5f };
        stamp.Radius = 3.0f;
        stamp.Velocity = { 2.0f, 0.0f, 0.0f };
        stamp.Strength = 1.0f;

        std::vector<glm::vec2> texels1, texels2, texels3;
        ok &= Check(dispatchStep({ 0.0f, 0.0f }, 0.016f, std::span<const RenderFoliageBendStamp>(&stamp, 1u)),
                    std::string(tag) + ": StepGPU initial stamp dispatch succeeds");
        ok &= Check(bendMap.GetTexture() && bendMap.GetTexture()->IsValid() &&
                    ReadbackRG16F(device, *bendMap.GetTexture(), texels1),
                    std::string(tag) + ": StepGPU initial RG16_FLOAT readback succeeds");
        const glm::vec2 v1 = SampleUnpackedBend(
            texels1, bendMap.GetResolution(), bendMap.GetWorldOriginXZ(), bendMap.GetCoverageMeters(), 1.25f, 0.5f);
        ok &= Check(glm::length(v1) > 0.25f && v1.x > 0.1f,
                    std::string(tag) + ": StepGPU produces directional radial+velocity bend vector");

        ok &= Check(dispatchStep({ 0.0f, 0.0f }, 0.6f, {}),
                    std::string(tag) + ": StepGPU exponential decay dispatch succeeds");
        ok &= Check(ReadbackRG16F(device, *bendMap.GetTexture(), texels2),
                    std::string(tag) + ": StepGPU decay readback succeeds");
        const glm::vec2 v2 = SampleUnpackedBend(
            texels2, bendMap.GetResolution(), bendMap.GetWorldOriginXZ(), bendMap.GetCoverageMeters(), 1.25f, 0.5f);
        ok &= Check(glm::length(v2) > 0.05f && glm::length(v2) < glm::length(v1) * 0.6f,
                    std::string(tag) + ": StepGPU decays deflection magnitude exponentially over dt");

        ok &= Check(dispatchStep({ 4.0f, 0.0f }, 0.0f, {}),
                    std::string(tag) + ": StepGPU camera scroll dispatch succeeds");
        ok &= Check(ReadbackRG16F(device, *bendMap.GetTexture(), texels3),
                    std::string(tag) + ": StepGPU scroll readback succeeds");
        const glm::vec2 v3 = SampleUnpackedBend(
            texels3, bendMap.GetResolution(), bendMap.GetWorldOriginXZ(), bendMap.GetCoverageMeters(), 1.25f, 0.5f);
        ok &= Check(glm::length(v3) > 0.05f && std::abs(glm::length(v3) - glm::length(v2)) < 0.08f,
                    std::string(tag) + ": StepGPU scrolls existing texels accurately across origin shift");

        // 2. Live ResolveRenderWorldResources + GPUIndirectCuller + RHISceneRenderer ForwardOpaquePass
        ScopedTempFile tmpMesh{};
        tmpMesh.Path = CreateTempFoliageTriKite(
            backend == RHIType::Vulkan ? "kite_m45_c22_vk_tri.kiteasset" : "kite_m45_c22_dx_tri.kiteasset");
        ok &= Check(!tmpMesh.Path.empty(), std::string(tag) + ": temp .kiteasset mesh created");

        RenderWorld world{};
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.0f, 0.8f, 0.6f));
        sun.Intensity = 3.5f;
        sun.AmbientIntensity = 0.35f;
        sun.CastsShadows = false;
        world.DirectionalLight = sun;

        world.GrassBendMap.WorldOriginXZ = bendMap.GetWorldOriginXZ();
        world.GrassBendMap.CoverageMeters = bendMap.GetCoverageMeters();
        world.GrassBendMap.Resolution = bendMap.GetResolution();
        world.GrassBendMap.RecoveryRate = bendMap.GetRecoveryRate();
        world.GrassBendMap.Texture = bendMap.GetTexture();
        world.GrassBendMap.ContentRevision = bendMap.GetContentRevision();

        auto instVec = std::make_shared<std::vector<RenderFoliageInstancePOD>>(2);
        // Near instance at (0, 0, -5): visible in camera and inside CullDistance=80m
        (*instVec)[0].TransformRow0[0] = 2.0f;
        (*instVec)[0].TransformRow1[1] = 2.0f;
        (*instVec)[0].TransformRow2[2] = 2.0f;
        (*instVec)[0].TransformRow2[3] = -5.0f;
        (*instVec)[0].GroundColorTintRGBA8 = 0xFF33DD44u;
        // Far instance at (0, 0, -120): culled by CullDistance=80m
        (*instVec)[1].TransformRow0[0] = 2.0f;
        (*instVec)[1].TransformRow1[1] = 2.0f;
        (*instVec)[1].TransformRow2[2] = 2.0f;
        (*instVec)[1].TransformRow2[3] = -120.0f;
        (*instVec)[1].GroundColorTintRGBA8 = 0xFF33DD44u;

        RenderInstancedBatch batch{};
        batch.OwnerId = 45ull;
        batch.BatchId = 22ull;
        batch.ContentRevision = 1u;
        batch.Visible = true;
        batch.CullDistance = 80.0f;
        batch.ScaleToZeroStart = 60.0f;
        batch.DitherTransitionWidth = 4.0f;
        batch.ShadowPolicy = RenderFoliageShadowPolicy::None;
        batch.LODCount = 1u;
        batch.MeshPaths[0] = tmpMesh.Path.string();
        batch.Material.AlbedoColor = glm::vec4(0.20f, 0.90f, 0.30f, 1.0f);
        batch.Material.Roughness = 0.45f;
        batch.Instances = instVec;
        batch.VisibilityBitmask.assign(1u, ~0ull);
        world.InstancedBatches.push_back(batch);

        ok &= Check(ResolveRenderWorldResources(world),
                    std::string(tag) + ": ResolveRenderWorldResources succeeds");
        ok &= Check(world.InstancedBatches[0].NativeView && world.InstancedBatches[0].NativeView->IsValid() &&
                    world.InstancedBatches[0].LODNativeViews[0] && world.InstancedBatches[0].LODNativeViews[0]->IsValid(),
                    std::string(tag) + ": ResolveRenderWorldResources loads MeshPaths[0] into NativeView & LODNativeViews[0]");

        // 2a. GPUIndirectCuller g_FoliageMeta CullDistance parity check
        {
            UnifiedGeometryArena arena;
            UnifiedGeometryArenaDesc arenaDesc{};
            arenaDesc.InitialCapacityBytes = 1024u * 1024u;
            ok &= Check(arena.Init(arenaDesc), std::string(tag) + ": UnifiedGeometryArena::Init succeeds");

            GPUInstanceStream stream;
            ok &= Check(stream.Init(GPUInstanceStreamDesc{}), std::string(tag) + ": GPUInstanceStream::Init succeeds");

            std::vector<GPUInstanceData> cpuInsts;
            std::vector<GPUFoliageInstanceMeta> cpuMeta;
            GPUInstanceStream::BuildInstancedBatchGPUData(world, cpuInsts, nullptr, nullptr, &cpuMeta);
            for (auto& ci : cpuInsts) ci.MaterialAndFlags.z |= kGPUInstanceFlagArenaResident;
            std::vector<GPUGeometryLODRecord> lodRecs(2);
            for (auto& r : lodRecs) r.LODSlices[0] = glm::uvec4(0u, 6u, 0u, 0u);

            RHICommandBuffer cmd;
            ok &= Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin(),
                        std::string(tag) + ": culler command buffer begin succeeds");
            const GPUInstanceStreamSlice slice = stream.BeginUploadSlice(world, &arena, nullptr, &cmd);
            ok &= Check(slice.Valid && slice.InstanceCount == 2u,
                        std::string(tag) + ": GPUInstanceStream uploads 2 foliage instances");

            const glm::mat4 camView = glm::lookAt(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, -10.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::mat4 camProj = glm::perspectiveZO(glm::radians(60.0f), 1.0f, 0.1f, 300.0f);
            const GPUCullViewDesc vCam = GPUIndirectCuller::BuildCameraCullView(
                camView, camProj, 0.1f, 128u, 128u, LODSelectionPolicy{},
                0u, 2u, 0u, 8u, 0u, 0u, 1u, 0u,
                kGPUPipelineBucketWildcard,
                kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident,
                0u,
                kGPUCullModeEnableFrustum);

            const std::array<GPUCullViewDesc, 1> views{ vCam };
            const auto cpuRef = GPUIndirectCuller::EvaluateReferenceCPU(cpuInsts, lodRecs, views, cpuMeta);
            ok &= Check(cpuRef[0].TotalVisibleCount == 1u,
                        std::string(tag) + ": EvaluateReferenceCPU keeps near foliage instance and culls z=-120 beyond CullDistance=80");

            GPUIndirectCuller culler;
            ok &= Check(culler.Init(GPUIndirectCullerDesc{}) && culler.Prepare(slice, arena, views),
                        std::string(tag) + ": GPUIndirectCuller::Init & Prepare succeed");

            RenderGraph graph;
            graph.AddPass("M45C22Cull", {});
            ok &= Check(culler.DeclareCullPass(graph, "M45C22Cull") && graph.Compile(false, false),
                        std::string(tag) + ": RenderGraph compiles M45C22Cull pass");
            ok &= Check(graph.BeginPass("M45C22Cull", cmd) && culler.RecordCull(cmd),
                        std::string(tag) + ": GPUIndirectCuller::RecordCull executes");
            graph.EndRecording();

            const RHIBuffer* cntBuf = culler.GetActiveCountBuffer();
            RHIBuffer readback;
            RHIBufferDesc rbDesc{};
            rbDesc.Size = 64u;
            rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            rbDesc.DebugName = "M45C22CullCountRB";
            ok &= Check(cntBuf != nullptr && readback.Init(rbDesc),
                        std::string(tag) + ": cull count readback buffer init");
            if (cntBuf && readback.IsValid()) {
                cmd.TransitionBuffer(cntBuf->GetNative(), RHIAccess::ShaderResourceStorage, RHIAccess::CopySource,
                                     RHIPipelineStage::ComputeShader, RHIPipelineStage::Copy);
                cmd.CopyBuffer(*readback.GetNative(), 0u, *cntBuf->GetNative(), 0u, 64u);
            }
            cmd.End();
            ok &= Check(cmd.Submit() && device.WaitIdle(),
                        std::string(tag) + ": GPUIndirectCuller compute submit & WaitIdle succeed");
            if (readback.IsValid()) {
                const auto* counts = static_cast<const uint32_t*>(readback.Map());
                ok &= Check(counts != nullptr && counts[1] == cpuRef[0].TotalVisibleCount,
                            std::string(tag) + ": GPU CullDistance culling matches EvaluateReferenceCPU (1 visible)");
                if (counts) readback.Unmap();
            }

            cmd.Shutdown();
            stream.AbandonSlice(slice, "Test done");
            culler.Shutdown();
            stream.Shutdown();
            arena.Shutdown();
        }

        // 2b. Full RHISceneRenderer ForwardOpaquePass GPUIndirectLOD rendering of RenderInstancedBatch
        {
            RHISceneRenderer ren;
            ok &= Check(ren.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init succeeds");

            constexpr uint32_t kW = 128u, kH = 128u;
            RHITexture col, dep;
            auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M45C22FwdCol");
            colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
            ok &= Check(col.Init(colDesc) && dep.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M45C22FwdDep")),
                        std::string(tag) + ": forward color & depth targets init");

            auto vt = std::make_shared<RHIViewTargets>();
            RHIViewTargetDesc vtd{};
            vtd.Width = kW;
            vtd.Height = kH;
            vtd.ColorFormat = RHITextureFormat::RGBA8_UNORM;
            vtd.DepthFormat = RHITextureFormat::D32_FLOAT;
            vtd.HistoryCount = 2u;
            vtd.OwnPrimary = false;
            ok &= Check(vt->Configure(vtd, &col, &dep), std::string(tag) + ": ViewTargets::Configure succeeds");

            PerspectiveCamera cam;
            cam.SetPerspective(55.0f, 1.0f, 0.1f, 200.0f);
            cam.SetViewMatrix(
                glm::lookAt(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, -5.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 1.0f, 0.0f));

            SceneRenderSettings st = TestSupport::MakeMinimalRenderSettings();
            st.GeometryRouteMode = GeometryVisibilityMode::GPUIndirectLOD;
            st.EnableBindlessMaterials = true;
            st.EnableShadows = false;
            st.EnableSkybox = false;

            ren.RenderWorldView(world, cam, &col, &dep, st, nullptr, vt, true);
            ok &= Check(device.WaitIdle() && ren.WasLastRenderSuccessful(),
                        std::string(tag) + ": RHISceneRenderer ForwardOpaquePass GPUIndirectLOD succeeds for RenderInstancedBatch");

            std::vector<glm::u8vec4> pixels;
            ok &= Check(ReadbackRGBA8(device, col, pixels), std::string(tag) + ": forward color target readback succeeds");
            if (!pixels.empty()) {
                const glm::u8vec4 center = pixels[(kH / 2u) * kW + (kW / 2u)];
                const glm::u8vec4 corner = pixels[0];
                const bool centerHasGreenMesh =
                    (center.g > center.r && center.g > 20u) || (center != corner);
                ok &= Check(centerHasGreenMesh,
                            std::string(tag) + ": rendered center pixel shows instanced foliage geometry (" +
                            std::to_string(center.r) + "," + std::to_string(center.g) + "," + std::to_string(center.b) + ")");
            }

            vt.reset();
            col.Shutdown();
            dep.Shutdown();
            ren.Shutdown();
        }

        world.InstancedBatches.clear();
        world.GrassBendMap.Texture.reset();
        bendMap.Shutdown();
    }

    if (didInitBindless) {
        RHIBindlessRegistry::Get().Shutdown();
    }
    if (didInitCompiler) {
        RHIShaderCompiler::Get().Shutdown();
    }
    device.Shutdown();
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    bool runGpu = false;
    std::string backendArg;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--gpu") {
            runGpu = true;
        } else if (arg == "--backend" && i + 1 < argc) {
            backendArg = argv[++i];
        }
    }

    JobSystem::Init(4);
    bool ok = true;

    if (!runGpu) {
        ok &= Test_FoliageMetaLayoutAndClusterPurity();
        ok &= Test_InstancedBatchResourceResolutionCPU();
        ok &= Test_ComputeBendAndFoliageShadersDXILAndSPIRV();
        ok &= Test_PersistentGrassBendMapCPUStepParity();
    } else {
        std::vector<RHI::RHIType> backends;
        if (backendArg == "d3d12") {
            backends.push_back(RHI::RHIType::Direct3D12);
        } else if (backendArg == "vulkan") {
            backends.push_back(RHI::RHIType::Vulkan);
        } else {
            backends.push_back(RHI::RHIType::Direct3D12);
            backends.push_back(RHI::RHIType::Vulkan);
        }

        uint32_t executed = 0u;
        for (RHI::RHIType b : backends) {
            ok &= RunGPUBackendSuite(b);
            ++executed;
        }
        ok &= Check(executed > 0u, "At least one GPU backend executed");
    }

    JobSystem::Shutdown();

    if (!ok) {
        std::cerr << "M45FoliageGPUInstancingTests FAILED\n";
        return 1;
    }
    std::cout << "M45FoliageGPUInstancingTests PASSED\n";
    return 0;
}
