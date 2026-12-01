#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryCooker.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/GPUClusterDAGSelector.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderBackendPolicy.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderGraph.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/VisibilityBufferPass.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHILight.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHITransform.hpp>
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

#define MESH_CHECK(cond, msg)                                                                  \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    float HalfToFloat(uint16_t h) {
        const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16u;
        uint32_t exp = (h >> 10u) & 0x1Fu;
        uint32_t mant = h & 0x3FFu;
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) bits = sign;
            else {
                exp = 1u;
                while ((mant & 0x400u) == 0u) { mant <<= 1u; --exp; }
                mant &= 0x3FFu;
                bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
            }
        } else if (exp == 31u) {
            bits = sign | 0x7F800000u | (mant << 13u);
        } else {
            bits = sign | ((exp + 112u) << 23u) | (mant << 13u);
        }
        float out = 0.0f;
        std::memcpy(&out, &bits, sizeof(float));
        return out;
    }

    std::vector<glm::uvec2> ReadbackRG32UInt(RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
        auto& device = RHIDevice::Get();
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        if (!w || !h) return {};
        const uint32_t rawRow = w * 8u;
        const uint32_t align = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (rawRow + align - 1u) & ~(align - 1u);
        RHIBufferDesc desc{};
        desc.Size = static_cast<uint64_t>(rowPitch) * h;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(desc) || !cmd.Init() || !cmd.Begin()) return {};
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return {};
        std::vector<glm::uvec2> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint32_t*>(mapped + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                out[static_cast<size_t>(y) * w + x] = { row[x * 2u + 0u], row[x * 2u + 1u] };
            }
        }
        rb.Unmap();
        return out;
    }

    std::vector<glm::vec4> ReadbackRGBA16F(RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
        auto& device = RHIDevice::Get();
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        if (!w || !h) return {};
        const uint32_t rawRow = w * 8u;
        const uint32_t align = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (rawRow + align - 1u) & ~(align - 1u);
        RHIBufferDesc desc{};
        desc.Size = static_cast<uint64_t>(rowPitch) * h;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(desc) || !cmd.Init() || !cmd.Begin()) return {};
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return {};
        std::vector<glm::vec4> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint16_t*>(mapped + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0u; x < w; ++x) {
                out[static_cast<size_t>(y) * w + x] = glm::vec4(
                    HalfToFloat(row[x * 4u + 0u]),
                    HalfToFloat(row[x * 4u + 1u]),
                    HalfToFloat(row[x * 4u + 2u]),
                    HalfToFloat(row[x * 4u + 3u]));
            }
        }
        rb.Unmap();
        return out;
    }

    std::vector<glm::u8vec4> ReadbackRGBA8(RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
        auto& device = RHIDevice::Get();
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        if (!w || !h) return {};
        const uint32_t rawRow = w * 4u;
        const uint32_t align = std::max<uint32_t>(
            1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = (rawRow + align - 1u) & ~(align - 1u);
        RHIBufferDesc desc{};
        desc.Size = static_cast<uint64_t>(rowPitch) * h;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer rb;
        RHICommandBuffer cmd;
        if (!rb.Init(desc) || !cmd.Init() || !cmd.Begin()) return {};
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return {};
        std::vector<glm::u8vec4> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const auto* row = mapped + static_cast<size_t>(y) * rowPitch;
            std::memcpy(out.data() + static_cast<size_t>(y) * w, row, static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return out;
    }

    KiteMeshSource CreateSubdividedGridSource(const std::string& name,
                                              uint32_t segX,
                                              uint32_t segZ,
                                              float width,
                                              float depth,
                                              float waveHeight) {
        KiteMeshSource src{};
        src.Name = name;
        const uint32_t cols = segX + 1u;
        const uint32_t rows = segZ + 1u;
        src.Vertices.reserve(size_t(cols) * rows);
        src.Normals.reserve(size_t(cols) * rows);
        src.UVs.reserve(size_t(cols) * rows);
        for (uint32_t z = 0u; z < rows; ++z) {
            const float v = static_cast<float>(z) / static_cast<float>(segZ);
            for (uint32_t x = 0u; x < cols; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(segX);
                const float px = (u - 0.5f) * width;
                const float pz = (v - 0.5f) * depth;
                const float py = waveHeight * std::sin(u * 9.0f) * std::cos(v * 7.0f);
                src.Vertices.emplace_back(px, py, pz);
                src.Normals.emplace_back(0.0f, 1.0f, 0.0f);
                src.UVs.emplace_back(u * 2.0f, v * 2.0f);
            }
        }
        src.Indices.reserve(size_t(segX) * segZ * 6u);
        for (uint32_t z = 0u; z < segZ; ++z) {
            for (uint32_t x = 0u; x < segX; ++x) {
                const uint32_t i0 = z * cols + x;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = i0 + cols;
                const uint32_t i3 = i2 + 1u;
                src.Indices.insert(src.Indices.end(), { i0, i2, i1, i1, i2, i3 });
            }
        }
        src.HalfExtent = { width * 0.5f, std::max(0.25f, waveHeight), depth * 0.5f };
        src.BoundingSize = src.HalfExtent * 2.0f;
        return src;
    }

    GPUInstanceData MakeTestInstance(uint32_t entityId,
                                     const glm::mat4& world,
                                     const ArenaGeometryHandle& geo,
                                     const glm::vec3& bMin,
                                     const glm::vec3& bMax) {
        GPUInstanceData inst{};
        PackMatrixColumns(world, inst.WorldCol0, inst.WorldCol1, inst.WorldCol2, inst.WorldCol3);
        PackMatrixColumns(world, inst.PrevWorldCol0, inst.PrevWorldCol1, inst.PrevWorldCol2, inst.PrevWorldCol3);
        const glm::vec3 c = glm::vec3(world * glm::vec4(0.5f * (bMin + bMax), 1.0f));
        const float sx = glm::length(glm::vec3(world[0]));
        const float sy = glm::length(glm::vec3(world[1]));
        const float sz = glm::length(glm::vec3(world[2]));
        const float maxScale = std::max({ sx, sy, sz, 1e-6f });
        inst.WorldBoundsSphere = glm::vec4(c, 0.5f * glm::length(bMax - bMin) * maxScale);
        inst.LocalBoundsMinAndScale = glm::vec4(bMin, maxScale);
        inst.LocalBoundsMaxAndPad = glm::vec4(bMax, 0.0f);
        inst.IdentityAndGeneration = { entityId, entityId, 0u, static_cast<uint32_t>(geo.GeometryGeneration & 0xFFFFFFFFull) };
        inst.ArenaOffsets = {
            static_cast<uint32_t>(geo.VertexByteOffset),
            static_cast<uint32_t>(geo.IndexByteOffset),
            geo.HasMeshlets ? static_cast<uint32_t>(geo.MeshletDescByteOffset) : 0u,
            static_cast<uint32_t>(geo.LODRecordByteOffset)
        };
        uint32_t flags = kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident;
        if (geo.HasMeshlets) flags |= kGPUInstanceFlagHasMeshlets;
        if (geo.HierarchyByteSize > 0ull) flags |= kGPUInstanceFlagHasClusterDAG;
        inst.MaterialAndFlags = {
            0u,
            PackLODSurfaceCull(static_cast<uint8_t>(geo.LODCount), 0u, SurfaceType::Opaque, CullMode::Back),
            flags,
            kGPUPipelineBucketOpaqueCullBack
        };
        inst.PrimaryGeometryAndMatGen = {
            geo.BaseIndex, geo.IndexCount, static_cast<uint32_t>(geo.BaseVertex), 1u
        };
        inst.ClusterAndReserved = {
            geo.HasMeshlets ? geo.MeshletCount : 0u,
            geo.HierarchyByteSize > 0ull ? static_cast<uint32_t>(geo.HierarchyByteOffset) : 0u,
            geo.HierarchyByteSize > 0ull ? static_cast<uint32_t>(geo.HierarchyByteSize) : 0u,
            0u
        };
        return inst;
    }

    std::shared_ptr<RHIMesh> BuildRHIMeshFromSource(const KiteMeshSource& src,
                                                    const StaticMeshLODChain& lodChain,
                                                    const std::string& name) {
        std::vector<RHIRawMeshLODInput> rawLevels;
        if (!lodChain.Levels.empty()) {
            for (const auto& lv : lodChain.Levels) {
                RHIRawMeshLODInput inp{};
                inp.Positions = lv.Positions;
                inp.Normals = lv.Normals.empty() ? src.Normals : lv.Normals;
                inp.UVs = lv.UVs.empty() ? src.UVs : lv.UVs;
                inp.Indices = lv.Indices;
                inp.ObjectSpaceError = lv.ObjectSpaceError;
                inp.RelativeError = lv.RelativeError;
                rawLevels.push_back(std::move(inp));
            }
        } else {
            RHIRawMeshLODInput inp{};
            inp.Positions = src.Vertices;
            inp.Normals = src.Normals;
            inp.UVs = src.UVs;
            inp.Indices = src.Indices;
            rawLevels.push_back(std::move(inp));
        }
        return RHIMesh::CreateFromRawWithLODs(rawLevels, glm::vec4(0.85f, 0.85f, 0.85f, 1.0f), name);
    }

    bool RunCPUTests() {
        // 1. Policy gating: MeshShaders feature & VisibilityTaskMesh downgrade when interface absent
        {
            RHIDeviceCapabilities withMesh{};
            withMesh.ActiveBackend = RHIType::Direct3D12;
            withMesh.IsMeshShaderSupported = true;
            withMesh.SupportsMeshShaderInterface = true;
            withMesh.IsBindlessSupported = true;
            withMesh.BindlessTier = 2u;
            withMesh.SupportsDescriptorSets = true;
            withMesh.SupportsHDRFormats = true;
            withMesh.SupportsMSAATargets = true;
            withMesh.SupportsVisibilityBufferFormats = true;
            withMesh.SupportsDrawIndirectCount = true;
            withMesh.MaxDrawIndirectCount = 65536u;
            withMesh.SupportsComputeShaders = true;
            withMesh.SupportsStorageTextures = true;

            const auto policyOn = RenderBackendPolicy::FromDevice(withMesh);
            MESH_CHECK(policyOn.Supports(BackendFeature::MeshShaders),
                       "RenderBackendPolicy should enable MeshShaders when IsMeshShaderSupported && SupportsMeshShaderInterface");

            SceneRenderSettings reqMesh{};
            reqMesh.GeometryRouteMode = GeometryVisibilityMode::VisibilityMeshShader;
            ViewRoutePolicyInput routeIn{};
            routeIn.HasDepth = true;
            routeIn.EffectiveMSAASamples = 1u;
            routeIn.HasAdmittedMeshletProducts = true;

            const auto decOn = ResolveEffectiveViewRoute(policyOn, reqMesh, routeIn);
            MESH_CHECK(decOn.GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh &&
                       decOn.VisibilityBufferActive &&
                       decOn.Diagnostics.empty(),
                       "Expected VisibilityTaskMesh route when MeshShaders supported");

            RHIDeviceCapabilities noIface = withMesh;
            noIface.SupportsMeshShaderInterface = false;
            const auto policyOff = RenderBackendPolicy::FromDevice(noIface);
            MESH_CHECK(!policyOff.Supports(BackendFeature::MeshShaders) &&
                       policyOff.GetDecision(BackendFeature::MeshShaders).State == BackendFeatureState::Fallback,
                       "Expected Fallback state when SupportsMeshShaderInterface is false");

            const auto decOff = ResolveEffectiveViewRoute(policyOff, reqMesh, routeIn);
            MESH_CHECK(decOff.GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect &&
                       decOff.VisibilityBufferActive &&
                       !decOff.Diagnostics.empty(),
                       "Expected clean downgrade from VisibilityMeshShader to VisibilityIndexedIndirect");
        }

        // 2. Shader compilation & reflection for Task (as_6_5) + Mesh (ms_6_5) + Fragment (ps_6_5) on both DXIL & SPIR-V
        {
            auto& compiler = RHIShaderCompiler::Get();
            MESH_CHECK(compiler.Init(), "RHIShaderCompiler::Init failed");
            FileSystem::SetAssetDirectory(std::filesystem::path(KITE_TEST_WORKSPACE_DIR));

            const std::filesystem::path shaderPath = std::filesystem::path(KITE_SHADER_DIR) / "VisBufferMeshShader.hlsl";
            const std::string src = FileSystem::ReadTextFile(shaderPath);
            MESH_CHECK(!src.empty(), "Failed reading VisBufferMeshShader.hlsl from " + shaderPath.string());

            for (const auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                auto compileStage = [&](const char* entry, RHIShaderStage stage, RHIShaderCompileResult& out) -> bool {
                    RHIShaderCompileDesc cd{};
                    cd.Source = src;
                    cd.SourcePath = shaderPath.string();
                    cd.EntryPoint = entry;
                    cd.Stage = stage;
                    cd.Format = fmt;
                    cd.ShaderModel = "6_5";
                    cd.HLSLVersion = "2021";
                    out = compiler.Compile(cd);
                    return out.Success && out.Bytecode.IsValid();
                };

                RHIShaderCompileResult tsRes{}, msRes{}, psRes{};
                MESH_CHECK(compileStage("TSMain", RHIShaderStage::Task, tsRes),
                           std::string("Task compile failed (") + (fmt == RHIShaderFormat::SPIRV ? "SPIRV" : "DXIL") + "): " + tsRes.ErrorMessage);
                MESH_CHECK(compileStage("MSMain", RHIShaderStage::Mesh, msRes),
                           std::string("Mesh compile failed (") + (fmt == RHIShaderFormat::SPIRV ? "SPIRV" : "DXIL") + "): " + msRes.ErrorMessage);
                MESH_CHECK(compileStage("PSMain", RHIShaderStage::Fragment, psRes),
                           std::string("Pixel compile failed (") + (fmt == RHIShaderFormat::SPIRV ? "SPIRV" : "DXIL") + "): " + psRes.ErrorMessage);

                MESH_CHECK(tsRes.Reflection.ThreadGroupSizeX == 32u, "TSMain thread group size expected 32");
                MESH_CHECK(msRes.Reflection.ThreadGroupSizeX == 64u, "MSMain thread group size expected 64");

                const auto merged = RHIShaderReflection::Merge({ tsRes.Reflection, msRes.Reflection, psRes.Reflection });
                const uint32_t stageMask = static_cast<uint32_t>(merged.AdditionalStages);
                MESH_CHECK((stageMask & static_cast<uint32_t>(nri::StageBits::TASK_SHADER)) != 0u &&
                           (stageMask & static_cast<uint32_t>(nri::StageBits::MESH_SHADER)) != 0u &&
                           (stageMask & static_cast<uint32_t>(nri::StageBits::FRAGMENT_SHADER)) != 0u,
                           "Merged Task/Mesh/Fragment reflection missing shader stages");
                const auto autoLayout = merged.BuildPipelineLayoutDesc(0u);
                const auto rootVal = ValidateM23PipelineRootSignature(autoLayout, M23PipelineFamily::VisibilityRasterMeshShader);
                MESH_CHECK(rootVal.Valid && rootVal.RootDwords < 64u,
                           "VisBufferMeshShader root layout validation failed: " + rootVal.Diagnostic);
            }

            compiler.Shutdown();
        }

        std::cout << "[MeshShaderVisibility] CPU tests PASSED.\n";
        return true;
    }

    bool RunGPUTests(RHIType backend) {
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        auto& device = RHIDevice::Get();
        MESH_CHECK(device.Init(devDesc), "RHIDevice::Init failed");
        MESH_CHECK(RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed");
        MESH_CHECK(RHIBindlessRegistry::Get().InitWithDesc({}), "RHIBindlessRegistry init failed");
        struct RhiGuard {
            RHIDevice& dev;
            ~RhiGuard() {
                dev.WaitIdle();
                RHIBindlessRegistry::Get().Shutdown();
                RHIMaterial::ReleaseDefaultTextures();
                RHIShaderCompiler::Get().Shutdown();
                dev.Shutdown();
            }
        } guard{ device };

        const uint32_t initialErrCount = GetRHIValidationErrorCount();
        const auto& caps = device.GetCapabilities();
        MESH_CHECK(caps.IsMeshShaderSupported && caps.SupportsMeshShaderInterface,
                   "Expected hardware MeshShader support & acquired nri::MeshShaderInterface on test GPU");
        MESH_CHECK(caps.MaxTaskWorkGroupInvocations >= 32u &&
                   caps.MaxMeshWorkGroupInvocations >= 32u &&
                   caps.MaxMeshOutputVertices >= 64u &&
                   caps.MaxMeshOutputPrimitives >= 64u,
                   "Unexpectedly low Task/Mesh shader hardware limits");

        const auto fmt = (backend == RHIType::Vulkan) ? RHIShaderFormat::SPIRV : RHIShaderFormat::DXIL;

        // =====================================================================
        // Test 1 (C23-10.1): Standalone RHI Task+Mesh PSO, DrawMeshTasks & DrawMeshTasksIndirect + Validation Guards
        // =====================================================================
        {
            static constexpr const char* kMinimalTaskMeshHLSL = R"(
struct Payload { uint ColorTag; };
groupshared Payload s_P;

[numthreads(1, 1, 1)]
void TSMain(uint3 gid : SV_GroupID) {
    s_P.ColorTag = 100u + gid.x;
    DispatchMesh(1u, 1u, 1u, s_P);
}

struct MOut {
    float4 Pos : SV_Position;
    nointerpolation uint Tag : TEXCOORD0;
};

[outputtopology("triangle")]
[numthreads(3, 1, 1)]
void MSMain(in payload Payload p, uint gtid : SV_GroupThreadID, out vertices MOut v[3], out indices uint3 t[1]) {
    SetMeshOutputCounts(3u, 1u);
    float2 pts[3] = { float2(-0.8, -0.8), float2(0.8, -0.8), float2(0.0, 0.8) };
    v[gtid].Pos = float4(pts[gtid], 0.5, 1.0);
    v[gtid].Tag = p.ColorTag;
    if (gtid == 0u) t[0] = uint3(0u, 1u, 2u);
}

uint PSMain(MOut i) : SV_Target0 { return i.Tag; }
)";
            auto compileMin = [&](const char* ep, RHIShaderStage st) {
                RHIShaderCompileDesc cd{};
                cd.Source = kMinimalTaskMeshHLSL;
                cd.SourcePath = "MinimalMeshTest.hlsl";
                cd.EntryPoint = ep;
                cd.Stage = st;
                cd.Format = fmt;
                cd.ShaderModel = "6_5";
                cd.HLSLVersion = "2021";
                return RHIShaderCompiler::Get().Compile(cd);
            };
            const auto ts = compileMin("TSMain", RHIShaderStage::Task);
            const auto ms = compileMin("MSMain", RHIShaderStage::Mesh);
            const auto ps = compileMin("PSMain", RHIShaderStage::Fragment);
            MESH_CHECK(ts.Success && ms.Success && ps.Success, "Minimal Task/Mesh/PS compile failed");

            RHIPipelineLayout layout;
            nri::PipelineLayoutDesc pld{};
            pld.shaderStages = nri::StageBits::TASK_SHADER | nri::StageBits::MESH_SHADER | nri::StageBits::FRAGMENT_SHADER;
            MESH_CHECK(layout.Init(pld), "Minimal mesh pipeline layout init failed");

            // Negative guards: mixed VS+MS and Task without Mesh and non-empty VertexInput must be rejected cleanly
            {
                RHIGraphicsPipelineDesc bad{};
                bad.Layout = &layout;
                bad.Shaders = { ts.Bytecode, ps.Bytecode };
                bad.ColorAttachmentFormats = { nri::Format::R32_UINT };
                MESH_CHECK(RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(bad) == nullptr,
                           "Task shader without Mesh shader must be rejected");

                bad.Shaders = { ts.Bytecode, ms.Bytecode, ps.Bytecode };
                bad.VertexInput.Streams.push_back({ 0u, 16u, nri::VertexStreamStepRate::PER_VERTEX });
                MESH_CHECK(RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(bad) == nullptr,
                           "Task/Mesh pipeline with VertexInput streams must be rejected");
            }

            RHIGraphicsPipelineDesc good{};
            good.Layout = &layout;
            good.Shaders = { ts.Bytecode, ms.Bytecode, ps.Bytecode };
            good.InputAssembly.Topology = nri::Topology::TRIANGLE_LIST;
            good.Rasterizer.CullMode = nri::CullMode::NONE;
            good.ColorAttachments = { RHIBlendAttachmentDesc::Opaque() };
            good.ColorAttachmentFormats = { nri::Format::R32_UINT };
            nri::Pipeline* pso = RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(good);
            MESH_CHECK(pso != nullptr, "Task/Mesh PSO creation failed");

            RHITexture rt;
            MESH_CHECK(rt.Init(RHITextureDesc::RenderTarget2D(64u, 64u, RHITextureFormat::R32_UINT, "MeshUnitRT")), "Unit RT init failed");

            const nri::DrawMeshTasksDesc arg{ 1u, 1u, 1u };
            RHIBufferDesc argDesc{};
            argDesc.Size = sizeof(nri::DrawMeshTasksDesc);
            argDesc.Usage = RHIBufferUsage::Argument;
            argDesc.MemoryLocation = RHIMemoryLocation::HostUpload;
            argDesc.DebugName = "MeshUnitArg";
            RHIBuffer argBuf;
            MESH_CHECK(argBuf.Init(argDesc, &arg), "Mesh unit indirect arg init failed");

            RHICommandBuffer cmd;
            MESH_CHECK(cmd.Init() && cmd.Begin(), "Mesh unit cmd begin failed");

            RenderGraph unitGraph;
            const auto rtRes = unitGraph.Import("MeshUnitRT", rt.GetNative(), false);
            unitGraph.AddPass("MeshUnitPass", {
                { rtRes, RHIResourceLayout::ColorAttachment, RenderGraph::Access::Write, RenderGraph::Load::Clear, RenderGraph::Store::Preserve }
            });
            MESH_CHECK(unitGraph.DeclareBuffer("MeshUnitPass", argBuf.AcquireLease(), RHIAccess::ArgumentBuffer),
                       "Mesh unit DeclareBuffer failed");
            MESH_CHECK(unitGraph.Compile(true) && unitGraph.BeginPass("MeshUnitPass", cmd),
                       "Mesh unit graph compile/begin failed: " + unitGraph.GetError());

            nri::AttachmentDesc col{};
            col.descriptor = rt.GetRTV();
            col.loadOp = nri::LoadOp::CLEAR;
            col.storeOp = nri::StoreOp::STORE;
            col.clearValue.color.ui = { 0u, 0u, 0u, 0u };
            nri::RenderingDesc rd{};
            rd.colors = &col;
            rd.colorNum = 1u;
            cmd.BeginRendering(rd);
            cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, layout);
            cmd.SetPipeline(pso);
            cmd.SetViewport({ 0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f });
            cmd.SetScissor({ 0, 0, 64, 64 });
            MESH_CHECK(cmd.DrawMeshTasks(1u, 1u, 1u), "DrawMeshTasks failed");
            MESH_CHECK(cmd.DrawMeshTasksIndirect(argBuf, 0ull, 1u), "DrawMeshTasksIndirect failed");
            cmd.EndRendering();
            unitGraph.EndRecording();
            cmd.TransitionTexture(rt.GetNative(), RHIResourceLayout::ColorAttachment, RHIResourceLayout::CopySource);

            RHIBuffer rb;
            RHICommandBuffer rbDescCmd; // unused, read directly in same cmd
            const uint32_t rawRow = 64u * 4u;
            const uint32_t align = std::max<uint32_t>(
                1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
            const uint32_t pitch = (rawRow + align - 1u) & ~(align - 1u);
            RHIBufferDesc rbDesc{};
            rbDesc.Size = uint64_t(pitch) * 64u;
            rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
            MESH_CHECK(rb.Init(rbDesc), "Mesh unit readback init failed");
            nri::TextureDataLayoutDesc dl{};
            dl.rowPitch = pitch;
            dl.slicePitch = uint64_t(pitch) * 64u;
            nri::TextureRegionDesc rg{};
            rg.width = 64;
            rg.height = 64;
            rg.depth = 1;
            cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *rt.GetNative(), rg);
            MESH_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Mesh unit cmd submit failed");

            const auto* ptr = static_cast<const uint8_t*>(rb.Map());
            MESH_CHECK(ptr != nullptr, "Mesh unit map failed");
            const uint32_t centerVal = reinterpret_cast<const uint32_t*>(ptr + size_t(32u) * pitch)[32u];
            rb.Unmap();
            MESH_CHECK(centerVal == 100u, "Minimal Task/Mesh center pixel expected 100, got " + std::to_string(centerVal));
        }

        // =====================================================================
        // Test 2 (C23-10.2): Cluster DAG Cut Parity (Indexed Indirect vs Task/Mesh Indirect)
        // =====================================================================
        {
            const KiteMeshSource gridSrc = CreateSubdividedGridSource("MeshDAGGrid", 28u, 28u, 10.0f, 10.0f, 0.35f);
            GeometryCookRequest cookReq{};
            cookReq.ClusterDAGProfile.BaseMeshletProfile.MaxVertices = 64u;
            cookReq.ClusterDAGProfile.BaseMeshletProfile.MaxTriangles = 126u;
            cookReq.ClusterDAGProfile.TargetClustersPerGroup = 4u;
            cookReq.ClusterDAGProfile.SimplifyTargetRatio = 0.5f;

            std::vector<uint8_t> cookedBytes;
            std::string cookErr;
            StaticMeshLODChain lodChain;
            StaticMeshletData meshlets;
            StaticClusterDAGData cdag;
            MESH_CHECK(GeometryCooker::CookStaticMeshBinary(
                           gridSrc, {}, cookReq, true, cookedBytes, cookErr, &lodChain, true, &meshlets, true, &cdag),
                       "CookStaticMeshBinary failed: " + cookErr);
            std::vector<uint8_t> gpuHierBlob;
            std::string blobErr;
            MESH_CHECK(StaticClusterDAGBuilder::PackGPUHierarchyBlob(cdag, gpuHierBlob, &blobErr),
                       "PackGPUHierarchyBlob failed: " + blobErr);
            auto gridMesh = BuildRHIMeshFromSource(gridSrc, lodChain, "MeshDAGGridMesh");
            auto gridView = gridMesh ? gridMesh->CaptureView() : nullptr;
            MESH_CHECK(gridView && gridView->IsValid(), "Failed building RHIMesh");

            UnifiedGeometryArena arena;
            UnifiedGeometryArenaDesc aDesc{};
            aDesc.InitialCapacityBytes = 8ull * 1024ull * 1024ull;
            aDesc.MaxCapacityBytes = 32ull * 1024ull * 1024ull;
            MESH_CHECK(arena.Init(aDesc), "UnifiedGeometryArena init failed");

            AssetGeometryAdmissionRequest aReq{};
            aReq.AssetKey = 707ull;
            aReq.AssetName = "MeshDAGGrid";
            aReq.FallbackMeshView = gridView;
            aReq.OptionalMeshlets = &meshlets;
            aReq.OptionalHierarchyData = gpuHierBlob.data();
            aReq.OptionalHierarchyBytes = gpuHierBlob.size();
            const ArenaGeometryHandle hGrid = arena.AdmitAssetGeneration(aReq);
            MESH_CHECK(hGrid.Valid && hGrid.HasHierarchy && arena.GetStats().HierarchyUsedBytes > 0ull,
                       "Arena admission of CDAG fixture failed");

            GPUBindlessMaterialRecord matRec{};
            matRec.BaseColor = { 0.3f, 0.72f, 0.45f, 1.0f };
            matRec.SecondaryColor = { 0.2f, 0.5f, 0.3f, 1.0f };
            matRec.PBRParams = { 0.45f, 0.15f, 1.0f, 1.0f };
            matRec.UVAndCoat = { 2.0f, 2.0f, 0.0f, 0.0f };
            matRec.TextureIndices0 = {
                RHIBindlessRegistry::Get().GetFallbackWhiteIndex(),
                RHIBindlessRegistry::Get().GetFallbackFlatNormalIndex(),
                RHIBindlessRegistry::Get().GetFallbackHalfRoughnessIndex(),
                RHIBindlessRegistry::Get().GetFallbackBlackIndex()
            };
            matRec.TextureIndices1AndMeta = {
                RHIBindlessRegistry::Get().GetFallbackWhiteIndex(),
                RHIBindlessRegistry::Get().GetFallbackBlackIndex(),
                PackBindlessMaterialMeta(RHIBindlessRegistry::SamplerAniso16xIndex, 0u, kVisMaterialFlagBuiltInOpaque),
                1u
            };
            const BindlessResourceHandle matHandle = RHIBindlessRegistry::Get().RegisterMaterialRecord(matRec);
            MESH_CHECK(matHandle.IsValid() && RHIBindlessRegistry::Get().FlushMaterialHeap(), "Bindless material registration failed");

            GPUClusterDAGSelector selector;
            MESH_CHECK(selector.Init({ 16u, 512u, RHIIndirectCountMode::HardwareCountBuffer, 3u, "MeshParitySel" }),
                       "GPUClusterDAGSelector init failed: " + selector.GetDiagnostic());

            VisibilityBufferPass visPass;
            MESH_CHECK(visPass.Init({ 3u, 512u, "MeshParityVis" }), "VisibilityBufferPass init failed: " + visPass.GetDiagnostic());
            MESH_CHECK(visPass.HasMeshShaderPipeline(), "Expected active MeshRaster pipeline: " + visPass.GetMeshShaderDiagnostic());

            constexpr uint32_t kW = 160u;
            constexpr uint32_t kH = 120u;
            RHITexture visIdx, visMesh, depthIdx, depthMesh, hdrIdx, hdrMesh, nrmIdx, nrmMesh;
            MESH_CHECK(visIdx.Init(RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RG32_UINT, "VisIdx")) &&
                       visMesh.Init(RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RG32_UINT, "VisMesh")) &&
                       depthIdx.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "DepthIdx")) &&
                       depthMesh.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "DepthMesh")) &&
                       hdrIdx.Init(RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "HDRIdx")) &&
                       hdrMesh.Init(RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "HDRMesh")) &&
                       nrmIdx.Init(RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "NrmIdx")) &&
                       nrmMesh.Init(RHITextureDesc::StorageTexture2D(kW, kH, RHITextureFormat::RGBA16_FLOAT, "NrmMesh")),
                       "Parity targets init failed");

            RHIBuffer instBuf, sceneCB;
            GPUInstanceData instData = MakeTestInstance(
                11u,
                glm::translate(glm::mat4(1.0f), { -4.0f, 0.0f, 0.0f }),
                hGrid, gridSrc.HalfExtent * -1.0f, gridSrc.HalfExtent);
            MESH_CHECK(instBuf.Init(RHIBufferDesc::Structured(1u, sizeof(GPUInstanceData), false, RHIMemoryLocation::HostUpload, "MeshInstBuf"), &instData),
                       "Inst buffer init failed");

            RHISceneConstants sc{};
            const glm::vec3 eye(0.0f, 3.5f, 8.0f);
            const glm::mat4 proj = glm::perspectiveZO(glm::radians(55.0f), float(kW) / float(kH), 0.1f, 200.0f);
            const glm::mat4 view = glm::lookAt(eye, glm::vec3(-4.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::mat4 vp = proj * view;
            sc.ViewProjection = vp;
            sc.View = view;
            sc.Projection = proj;
            sc.CameraPosition = glm::vec4(eye, 1.0f);
            sc.AmbientLight = { 0.25f, 0.28f, 0.32f, 1.0f };
            sc.SunDirection = { 0.3f, -0.9f, -0.2f, 2.0f };
            sc.SunColor = { 1.0f, 0.96f, 0.92f, 1.0f };
            MESH_CHECK(sceneCB.Init(RHIBufferDesc::Constant(sizeof(RHISceneConstants), RHIMemoryLocation::HostUpload, "MeshSceneCB"), &sc),
                       "SceneCB init failed");

            const DAGInstanceInput dagIn[1] = {
                { 0u, matHandle.Index, kVisMaterialFlagBuiltInOpaque, 1u, 0u, 0u, 0u, 0u }
            };
            DAGCutConstants cutC{};
            cutC.CameraPosAndNear = glm::vec4(eye, 0.1f);
            cutC.ProjectionParams = { ComputeDAGProjectionScalePixels(proj, kH), 2.5f, float(kH), 1.0f };
            cutC.Budgets = { 1u, 512u, 512u, kClusterDAGMaxGPUNodesPerMesh };
            cutC.FlagsAndArena = { 0u, static_cast<uint32_t>(arena.GetBuffer()->GetSize()), 1u, 0u };

            auto renderRoute = [&](bool useMeshShader, RHITexture& visTex, RHITexture& depTex, RHITexture& hdrTex, RHITexture& nrmTex) -> bool {
                MESH_CHECK(selector.Prepare(cutC, dagIn, *arena.GetBuffer(), instBuf), "selector.Prepare failed");
                const auto* gpuDrawRecs = selector.GetVisDrawRecordsBuffer();
                const auto* gpuSelClusters = selector.GetSelectedClustersBuffer();
                const auto* gpuMeshArg = selector.GetMeshTaskArgBuffer();
                MESH_CHECK(gpuDrawRecs && gpuSelClusters && gpuMeshArg, "Selector output buffers null");

                if (useMeshShader) {
                    MESH_CHECK(visPass.PrepareMeshIndirectDrawData(vp, eye, arena.GetBuffer(), &instBuf, gpuSelClusters, gpuMeshArg),
                               "PrepareMeshIndirectDrawData failed: " + visPass.GetDiagnostic());
                } else {
                    MESH_CHECK(visPass.PrepareIndirectDrawData(vp, eye, &instBuf, gpuDrawRecs),
                               "PrepareIndirectDrawData failed: " + visPass.GetDiagnostic());
                }

                VisResolveDispatchInputs rIn{};
                rIn.ResolveConstants.ViewProjection = vp;
                rIn.ResolveConstants.PrevViewProjection = vp;
                rIn.ResolveConstants.Projection = proj;
                rIn.ResolveConstants.CameraPosAndHDR = glm::vec4(eye, 1.0f);
                rIn.ResolveConstants.ViewportParams = { float(kW), float(kH), 1.0f / float(kW), 1.0f / float(kH) };
                rIn.ResolveConstants.ConfigParams = { selector.GetMaxOutputClusters(), kVisResolveFlagWriteReceiverOutputs, 1u, useMeshShader ? 2u : 1u };
                rIn.VisBuffer = &visTex;
                rIn.SceneDepth = &depTex;
                rIn.GeometryArena = arena.GetBuffer();
                rIn.Instances = &instBuf;
                rIn.DrawRecords = gpuDrawRecs;
                rIn.OutHDRColor = &hdrTex;
                rIn.OutReceiverNormal = &nrmTex;
                rIn.SceneCBV = sceneCB.GetCBV();
                rIn.MultiLightCBV = nullptr;

                RenderGraph graph;
                MESH_CHECK(selector.DeclareSelectPass(graph, "ClusterDAGSelect", *arena.GetBuffer(), instBuf), "DeclareSelectPass failed");
                if (useMeshShader) {
                    MESH_CHECK(visPass.DeclareMeshRasterPass(graph, "VisBufferMeshRaster", visTex, depTex, true,
                                                             *arena.GetBuffer(), instBuf, gpuSelClusters, gpuMeshArg),
                               "DeclareMeshRasterPass failed");
                } else {
                    MESH_CHECK(visPass.DeclareIndirectRasterPass(graph, "VisBufferIdxRaster", visTex, depTex,
                                                                 *arena.GetBuffer(), instBuf, *gpuDrawRecs,
                                                                 selector.GetIndirectBatch(), selector.GetActiveSlotIndex(), true),
                               "DeclareIndirectRasterPass failed");
                }
                MESH_CHECK(visPass.DeclareResolvePass(graph, "VisBufferResolve", rIn), "DeclareResolvePass failed");
                MESH_CHECK(graph.Compile(true), "Parity graph compile failed: " + graph.GetError());

                RHICommandBuffer cmd;
                MESH_CHECK(cmd.Init() && cmd.Begin(), "Parity cmd begin failed");
                MESH_CHECK(graph.BeginPass("ClusterDAGSelect", cmd) && selector.RecordSelect(cmd), "ClusterDAGSelect failed");
                const char* rPass = useMeshShader ? "VisBufferMeshRaster" : "VisBufferIdxRaster";
                MESH_CHECK(graph.BeginPass(rPass, cmd), "Raster BeginPass failed: " + graph.GetError());
                {
                    nri::AttachmentDesc visCol{};
                    visCol.descriptor = visTex.GetRTV();
                    visCol.loadOp = nri::LoadOp::CLEAR;
                    visCol.storeOp = nri::StoreOp::STORE;
                    visCol.clearValue.color.ui = { 0u, 0u, 0u, 0u };
                    nri::AttachmentDesc visDep{};
                    visDep.descriptor = depTex.GetDSV();
                    visDep.loadOp = nri::LoadOp::CLEAR;
                    visDep.storeOp = nri::StoreOp::STORE;
                    visDep.clearValue.depthStencil.depth = 1.0f;
                    nri::RenderingDesc visRD{};
                    visRD.colors = &visCol;
                    visRD.colorNum = 1u;
                    visRD.depth = visDep;
                    cmd.BeginRendering(visRD);
                    if (useMeshShader) {
                        MESH_CHECK(visPass.RecordMeshShaderIndirect(cmd, nri::Format::D32_SFLOAT, *gpuMeshArg, 0ull,
                                                                    kW, kH, CullMode::Back, false),
                                   "RecordMeshShaderIndirect failed");
                    } else {
                        MESH_CHECK(arena.BindVertexAndIndexBuffers(cmd) &&
                                   visPass.RecordIndirectRaster(cmd, nri::Format::D32_SFLOAT,
                                                                selector.GetIndirectBatch(), selector.GetActiveSlotIndex(),
                                                                kW, kH, CullMode::Back, false),
                                   "RecordIndirectRaster failed");
                    }
                    cmd.EndRendering();
                }
                MESH_CHECK(graph.BeginPass("VisBufferResolve", cmd) &&
                           visPass.RecordResolve(cmd, rIn, RHIBindlessRegistry::Get()),
                           "VisBufferResolve failed: " + graph.GetError());
                graph.EndRecording();
                MESH_CHECK(cmd.End() && cmd.Submit() && device.WaitIdle(), "Parity submit failed");
                selector.StampCompletion(device.GetLastSubmittedToken());
                visPass.StampCompletion(device.GetLastSubmittedToken());
                return true;
            };

            MESH_CHECK(renderRoute(false, visIdx, depthIdx, hdrIdx, nrmIdx), "Indexed Indirect renderRoute failed");
            MESH_CHECK(renderRoute(true, visMesh, depthMesh, hdrMesh, nrmMesh), "Task/Mesh renderRoute failed");

            const auto pxIdx = ReadbackRG32UInt(visIdx, RHIResourceLayout::ShaderResource);
            const auto pxMesh = ReadbackRG32UInt(visMesh, RHIResourceLayout::ShaderResource);
            const auto hdrPxIdx = ReadbackRGBA16F(hdrIdx, RHIResourceLayout::ShaderResourceStorage);
            const auto hdrPxMesh = ReadbackRGBA16F(hdrMesh, RHIResourceLayout::ShaderResourceStorage);
            const auto nrmPxIdx = ReadbackRGBA16F(nrmIdx, RHIResourceLayout::ShaderResourceStorage);
            const auto nrmPxMesh = ReadbackRGBA16F(nrmMesh, RHIResourceLayout::ShaderResourceStorage);
            MESH_CHECK(pxIdx.size() == kW * kH && pxMesh.size() == kW * kH &&
                       hdrPxIdx.size() == kW * kH && hdrPxMesh.size() == kW * kH &&
                       nrmPxIdx.size() == kW * kH && nrmPxMesh.size() == kW * kH,
                       "Readback size mismatch in parity test");

            uint32_t covered = 0u;
            uint32_t visDiff = 0u;
            float maxHdrDiff = 0.0f;
            float maxNrmDiff = 0.0f;
            for (size_t i = 0u; i < size_t(kW) * kH; ++i) {
                if (pxIdx[i].x != 0u || pxMesh[i].x != 0u) ++covered;
                if (pxIdx[i] != pxMesh[i]) ++visDiff;
                for (int c = 0; c < 4; ++c) {
                    maxHdrDiff = std::max(maxHdrDiff, std::abs(hdrPxIdx[i][c] - hdrPxMesh[i][c]));
                    maxNrmDiff = std::max(maxNrmDiff, std::abs(nrmPxIdx[i][c] - nrmPxMesh[i][c]));
                }
            }
            MESH_CHECK(covered >= 500u, "Expected substantial foreground coverage in parity check, got " + std::to_string(covered));
            MESH_CHECK(visDiff == 0u, "Indexed Indirect vs Task/Mesh VisBuffer mismatch: " + std::to_string(visDiff) + " pixels differ");
            MESH_CHECK(maxNrmDiff < 1e-3f && maxHdrDiff < 1e-3f,
                       "Indexed Indirect vs Task/Mesh receiver/HDR mismatch (maxNrm=" + std::to_string(maxNrmDiff) +
                       ", maxHDR=" + std::to_string(maxHdrDiff) + ")");

            visPass.Shutdown();
            selector.Shutdown();
            arena.Shutdown();
        }

        // =====================================================================
        // Test 3 (C23-10.2): RHISceneRenderer Production Route Switching & End-to-End Parity
        // =====================================================================
        {
            RHISceneRenderer renderer;
            MESH_CHECK(renderer.Init(device), "RHISceneRenderer::Init failed");
            struct RendererGuard { RHISceneRenderer& r; ~RendererGuard() { r.Shutdown(); } } rGuard{ renderer };

            auto cube = RHIMesh::CreateCube(1.4f);
            MESH_CHECK(cube && cube->IsValid(), "Cube init failed");

            constexpr uint32_t kW = 192u;
            constexpr uint32_t kH = 128u;
            RHITexture colorIdx, colorMesh, depthTex;
            MESH_CHECK(colorIdx.Init(RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "SceneIdxColor")) &&
                       colorMesh.Init(RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "SceneMeshColor")) &&
                       depthTex.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "SceneDepth")),
                       "Scene target init failed");

            RenderWorld world;
            world.SceneRevision = 1u;
            world.DirectionalLight = RenderDirectionalLight{};
            world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.25f, 0.6f, 0.8f));
            world.DirectionalLight->Intensity = 2.0f;
            world.DirectionalLight->AmbientIntensity = 0.3f;
            world.DirectionalLight->CastsShadows = false;

            RenderMeshInstance inst{};
            inst.EntityID = 501u;
            inst.StableUUID = 501u;
            inst.NativeMesh = cube;
            inst.NativeView = cube->CaptureView();
            inst.WorldTransform = glm::rotate(glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -4.0f }), glm::radians(25.0f), { 0.4f, 1.0f, 0.0f });
            inst.Material.AlbedoColor = { 0.85f, 0.35f, 0.25f, 1.0f };
            inst.Material.Roughness = 0.35f;
            inst.CastsShadows = false;
            world.Meshes.push_back(inst);

            PerspectiveCamera cam(50.0f, float(kW) / float(kH), 0.1f, 100.0f);
            cam.SetPosition({ 0.0f, 0.4f, 1.2f });

            SceneRenderSettings sIdx{};
            sIdx.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            sIdx.EnableBindlessMaterials = true;
            sIdx.EnableSkybox = false;
            sIdx.EnableParticles = false;
            sIdx.EnableShadows = false;
            sIdx.EnableGTAO = false;
            sIdx.EnableSSR = false;
            sIdx.EnableBloom = false;
            sIdx.EnableToneMapping = false;
            sIdx.EnableFXAA = false;
            sIdx.ClearColor = { 0.04f, 0.05f, 0.07f, 1.0f };

            renderer.RenderWorldView(world, cam, &colorIdx, &depthTex, sIdx);
            MESH_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "RHISceneRenderer VisibilityIndexed failed");
            MESH_CHECK(renderer.GetLastEffectiveViewRoute().GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect,
                       "Expected EffectiveGeometryRoute::VisibilityIndexedIndirect");
            const auto* idxVisPtr = renderer.GetLastVisBufferTexture();
            MESH_CHECK(idxVisPtr && idxVisPtr->IsValid(), "Missing VisBuffer after Indexed route");
            const auto idxVis = ReadbackRG32UInt(*const_cast<RHITexture*>(idxVisPtr), RHIResourceLayout::ShaderResource);
            const auto idxImg = ReadbackRGBA8(colorIdx, RHIResourceLayout::ShaderResource);

            SceneRenderSettings sMesh = sIdx;
            sMesh.GeometryRouteMode = GeometryVisibilityMode::VisibilityMeshShader;
            renderer.RenderWorldView(world, cam, &colorMesh, &depthTex, sMesh);
            MESH_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "RHISceneRenderer VisibilityMeshShader failed");
            MESH_CHECK(renderer.GetLastEffectiveViewRoute().GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh,
                       "Expected EffectiveGeometryRoute::VisibilityTaskMesh");
            const auto* meshVisPtr = renderer.GetLastVisBufferTexture();
            MESH_CHECK(meshVisPtr && meshVisPtr->IsValid(), "Missing VisBuffer after MeshShader route");
            const auto meshVis = ReadbackRG32UInt(*const_cast<RHITexture*>(meshVisPtr), RHIResourceLayout::ShaderResource);
            const auto meshImg = ReadbackRGBA8(colorMesh, RHIResourceLayout::ShaderResource);

            MESH_CHECK(idxVis.size() == kW * kH && meshVis.size() == kW * kH &&
                       idxImg.size() == kW * kH && meshImg.size() == kW * kH,
                       "Scene route parity readback failed");

            uint32_t visDiff = 0u;
            uint32_t imgDiff = 0u;
            uint32_t covered = 0u;
            for (size_t i = 0u; i < size_t(kW) * kH; ++i) {
                if (idxVis[i].x != 0u) ++covered;
                if (idxVis[i] != meshVis[i]) ++visDiff;
                for (int c = 0; c < 4; ++c) {
                    if (std::abs(int(idxImg[i][c]) - int(meshImg[i][c])) > 2) {
                        ++imgDiff;
                        break;
                    }
                }
            }
            MESH_CHECK(covered >= 500u, "Scene route parity covered too few pixels: " + std::to_string(covered));
            MESH_CHECK(visDiff == 0u, "RHISceneRenderer Indexed vs TaskMesh VisBuffer pixel mismatch: " + std::to_string(visDiff));
            MESH_CHECK(imgDiff == 0u, "RHISceneRenderer Indexed vs TaskMesh RGBA8 color mismatch: " + std::to_string(imgDiff));
        }

        const uint32_t finalErrCount = GetRHIValidationErrorCount();
        MESH_CHECK(finalErrCount == initialErrCount,
                   "RHI validation errors detected during MeshShaderVisibility GPU tests: " +
                   std::to_string(finalErrCount - initialErrCount));

        std::cout << "[MeshShaderVisibility] GPU tests PASSED on backend "
                  << (backend == RHIType::Direct3D12 ? "dx12" : "vulkan")
                  << " (validation errors: 0)\n";
        return true;
    }
} // namespace

int main(int argc, char** argv) {
    const std::string mode = (argc > 1) ? argv[1] : "cpu";
    if (mode == "cpu") {
        return RunCPUTests() ? 0 : 1;
    }
    if (mode == "dx12") {
        return RunGPUTests(RHI::RHIType::Direct3D12) ? 0 : 1;
    }
    if (mode == "vulkan") {
        return RunGPUTests(RHI::RHIType::Vulkan) ? 0 : 1;
    }
    std::cerr << "Unknown mode '" << mode << "'. Expected cpu, dx12, or vulkan.\n";
    return 1;
}
