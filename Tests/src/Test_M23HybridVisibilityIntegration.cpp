#include <Axle/AssetSerializer.hpp>
#include <Axle/ClusteredLightData.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/GeometryVisibilityPolicy.hpp>
#include <Axle/MaterialGraph.hpp>
#include <Axle/MaterialGraphHLSL.hpp>
#include <Axle/MaterialGraphProgram.hpp>
#include <Axle/MaterialSurfaceShader.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/RHISceneRenderer.hpp>
#include <Axle/RHIObjectPicker.hpp>
#include <Axle/RenderWorld.hpp>
#include <Axle/StaticClusterDAG.hpp>
#include <Axle/UnifiedGeometryArena.hpp>
#include <Axle/VisBufferBinningData.hpp>
#include <Axle/VisibilityBufferData.hpp>
#include <Axle/RHI/RHIBindless.hpp>
#include <Axle/RHI/RHIBuffer.hpp>
#include <Axle/RHI/RHICommandBuffer.hpp>
#include <Axle/RHI/RHIDevice.hpp>
#include <Axle/RHI/RHIDiagnostics.hpp>
#include <Axle/RHI/RHIMaterial.hpp>
#include <Axle/RHI/RHIMesh.hpp>
#include <Axle/RHI/RHISkinnedMesh.hpp>
#include <Axle/RHI/RHITexture.hpp>
#include <Axle/RHI/RHIViewTargets.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#define M23_CHECK(cond, msg)                                                                  \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";   \
            return false;                                                                     \
        }                                                                                     \
    } while (0)

namespace {
    using namespace Axle;
    using namespace Axle::RHI;

    float HalfToFloat(uint16_t h) {
        const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16u;
        uint32_t exp = (h >> 10u) & 0x1Fu;
        uint32_t mant = h & 0x3FFu;
        uint32_t bits = 0u;
        if (exp == 0u) {
            if (mant == 0u) {
                bits = sign;
            } else {
                exp = 1u;
                while ((mant & 0x400u) == 0u) {
                    mant <<= 1u;
                    --exp;
                }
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

    MaterialGraphDocument MakeMultiTextureGraphDoc(const std::string& name,
                                                   uint64_t identity,
                                                   uint32_t textureCount,
                                                   const std::string& surfaceType = "Opaque",
                                                   bool includeParticleNode = false) {
        MaterialGraphDocument doc = MaterialGraph::Create(name);
        doc.Identity = identity;
        doc.SurfaceType = surfaceType;
        doc.CullMode = "Back";
        doc.DepthWrite = (surfaceType == "Opaque" || surfaceType == "Cutout" || surfaceType == "AlphaCutout");

        // Ensure UV node (id 2)
        MaterialGraphNode uvNode;
        uvNode.ID = 2u;
        uvNode.Type = "InputUV";
        uvNode.Outputs.push_back({ "uv", MaterialValueType::Float2, {}, {} });
        doc.Nodes.push_back(std::move(uvNode));

        uint64_t nextID = 3u;
        MaterialGraphEndpoint accumColor{ 0u, "" };

        static constexpr const char* kAssetTextures[] = {
            "assets/materials/reference/textures/carbon_weave.tga",
            "assets/materials/reference/textures/coat.tga",
            "assets/materials/reference/textures/detail_mask.tga",
            "assets/materials/reference/textures/background.tga",
            "assets/materials/reference/textures/flow.tga",
            "assets/materials/reference/textures/carbon_weave.tga",
            "assets/materials/reference/textures/coat.tga",
            "assets/materials/reference/textures/detail_mask.tga",
            "assets/materials/reference/textures/background.tga",
            "assets/materials/reference/textures/flow.tga"
        };

        for (uint32_t i = 0u; i < textureCount; ++i) {
            MaterialGraphNode texNode;
            texNode.ID = nextID++;
            texNode.Type = "SampleTexture2D";
            texNode.Properties.push_back({ "texturePath", std::string(kAssetTextures[i % 10u]), {} });
            texNode.Properties.push_back({ "colorSpace", std::string("sRGB"), {} });
            texNode.Properties.push_back({ "sampler", std::string(i % 2u == 0u ? "LinearRepeat" : "PointClamp"), {} });
            texNode.Properties.push_back({ "fallback", std::string("White"), {} });
            MaterialGraphPin uvIn;
            uvIn.Name = "uv";
            uvIn.Type = MaterialValueType::Float2;
            uvIn.Default = MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } };
            texNode.Inputs.push_back(std::move(uvIn));
            texNode.Outputs.push_back({ "rgba", MaterialValueType::Float4, {}, {} });
            texNode.Outputs.push_back({ "rgb", MaterialValueType::Float3, {}, {} });
            texNode.Outputs.push_back({ "a", MaterialValueType::Float, {}, {} });
            const uint64_t texID = texNode.ID;
            doc.Nodes.push_back(std::move(texNode));
            doc.Connections.push_back({ { 2u, "uv" }, { texID, "uv" }, {} });

            if (accumColor.NodeID == 0u) {
                accumColor = { texID, "rgb" };
            } else {
                MaterialGraphNode lerpNode;
                lerpNode.ID = nextID++;
                lerpNode.Type = "Lerp";
                MaterialGraphPin inA, inB, inAlpha;
                inA.Name = "a";
                inA.Type = MaterialValueType::Float3;
                inA.Default = MaterialValue{ MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f } };
                inB.Name = "b";
                inB.Type = MaterialValueType::Float3;
                inB.Default = MaterialValue{ MaterialValueType::Float3, { 0.0f, 0.0f, 0.0f } };
                inAlpha.Name = "alpha";
                inAlpha.Type = MaterialValueType::Float;
                inAlpha.Default = MaterialValue{ MaterialValueType::Float, { 0.35f } };
                lerpNode.Inputs = { inA, inB, inAlpha };
                lerpNode.Outputs.push_back({ "result", MaterialValueType::Float3, {}, {} });
                const uint64_t lerpID = lerpNode.ID;
                doc.Nodes.push_back(std::move(lerpNode));
                doc.Connections.push_back({ accumColor, { lerpID, "a" }, {} });
                doc.Connections.push_back({ { texID, "rgb" }, { lerpID, "b" }, {} });
                accumColor = { lerpID, "result" };
            }
        }

        if (includeParticleNode) {
            MaterialGraphNode partNode;
            partNode.ID = nextID++;
            partNode.Type = "ParticleColor";
            partNode.Outputs.push_back({ "rgba", MaterialValueType::Float4, {}, {} });
            partNode.Outputs.push_back({ "rgb", MaterialValueType::Float3, {}, {} });
            partNode.Outputs.push_back({ "a", MaterialValueType::Float, {}, {} });
            const uint64_t pID = partNode.ID;
            doc.Nodes.push_back(std::move(partNode));
            if (accumColor.NodeID == 0u) {
                accumColor = { pID, "rgb" };
            }
        }

        if (accumColor.NodeID != 0u) {
            doc.Connections.push_back({ accumColor, { 1u, "BaseColor" }, {} });
        }
        return doc;
    }

    // -------------------------------------------------------------------------
    // CPU Tests: C23-09.3 Bindless MaterialGraph Lowering + C23-17.2 Pass Order
    // -------------------------------------------------------------------------
    bool RunCPUTests() {
        const std::filesystem::path assetRoot = std::filesystem::path(AXLE_TEST_WORKSPACE_DIR);
        M23_CHECK(std::filesystem::exists(assetRoot / "assets/materials/reference/textures/carbon_weave.tga"),
                  "Missing fixture texture in AXLE_TEST_WORKSPACE_DIR/assets");
        FileSystem::SetAssetDirectory(assetRoot);

        // C23-09.3 Tier 1 (2 textures) vs Tier 2 (5 textures) vs Ineligible (9 textures / Additive / ParticleColor)
        {
            const auto mg2 = MakeMultiTextureGraphDoc("BindlessMG2", 900101ull, 2u);
            MaterialGraphBindlessEligibility elig2{};
            MaterialGraphDiagnostic diag{};
            M23_CHECK(MaterialGraphHLSL::EvaluateBindlessEligibility(mg2, elig2, &diag),
                      "EvaluateBindlessEligibility failed for mg2: " + diag.Message);
            M23_CHECK(elig2.Eligible && elig2.TextureCount == 2u && elig2.MinRequiredTier == 1u,
                      "mg2 expected Eligible=true, Tex=2, Tier=1");

            MaterialHLSLSource src2{};
            M23_CHECK(MaterialGraphHLSL::LowerBindless(mg2, src2, &elig2, &diag),
                      "LowerBindless failed for mg2: " + diag.Message);
            M23_CHECK(src2.UsesBindlessSpace9, "LowerBindless must mark UsesBindlessSpace9");
            M23_CHECK(src2.Declarations.find("register(b3, space0)") != std::string::npos &&
                      src2.Declarations.find("register(t2048, space9)") != std::string::npos &&
                      src2.Declarations.find("register(s2600, space9)") != std::string::npos &&
                      src2.SurfaceFunction.find("NonUniformResourceIndex") != std::string::npos,
                      "LowerBindless must emit b3/space0 + t2048/s2600/space9 + NonUniformResourceIndex");

            for (const auto fmt : { RHIShaderFormat::DXIL, RHIShaderFormat::SPIRV }) {
                CompiledMaterialGraphProgram prog{};
                M23_CHECK(MaterialGraphProgram::Compile(mg2, fmt, prog, &diag),
                          "MaterialGraphProgram::Compile failed for mg2: " + diag.Message);
                M23_CHECK(prog.BindlessEligibility.Eligible && prog.BindlessEligibility.MinRequiredTier == 1u,
                          "Compiled mg2 must report Tier 1 bindless eligibility");
                M23_CHECK(prog.BindlessFragment.IsValid() && !prog.BindlessLayoutKey.empty(),
                          "Compiled mg2 must produce valid BindlessFragment and BindlessLayoutKey");
                uint32_t maxSpace = 0u;
                for (const auto& r : prog.BindlessReflection.Resources) maxSpace = std::max(maxSpace, r.Space + 1u);
                const auto autoLayout = prog.BindlessReflection.BuildPipelineLayoutDesc(maxSpace);
                const uint32_t dwords = ComputeAutoPipelineLayoutRootDwords(autoLayout);
                M23_CHECK(dwords < 64u, "Bindless MaterialGraph Root Signature must be < 64 DWORDs, got " + std::to_string(dwords));
            }
        }

        {
            const auto mg5 = MakeMultiTextureGraphDoc("BindlessMG5", 900102ull, 5u);
            MaterialGraphBindlessEligibility elig5{};
            MaterialGraphDiagnostic diag{};
            M23_CHECK(MaterialGraphHLSL::EvaluateBindlessEligibility(mg5, elig5, &diag),
                      "EvaluateBindlessEligibility failed for mg5: " + diag.Message);
            M23_CHECK(elig5.Eligible && elig5.TextureCount == 5u && elig5.MinRequiredTier == 2u,
                      "mg5 expected Eligible=true, Tex=5, Tier=2");

            CompiledMaterialGraphProgram prog5{};
            M23_CHECK(MaterialGraphProgram::Compile(mg5, RHIShaderFormat::DXIL, prog5, &diag),
                      "Compile failed for mg5: " + diag.Message);
            M23_CHECK(prog5.BindlessEligibility.Eligible && prog5.BindlessEligibility.MinRequiredTier == 2u &&
                      prog5.BindlessFragment.IsValid(),
                      "Compiled mg5 must expose Tier 2 bindless fragment");
        }

        {
            const auto mg9 = MakeMultiTextureGraphDoc("BindlessMG9", 900103ull, 9u);
            MaterialGraphBindlessEligibility elig9{};
            MaterialGraphDiagnostic diag{};
            M23_CHECK(!MaterialGraphHLSL::EvaluateBindlessEligibility(mg9, elig9, &diag),
                      "Expected mg9 (>8 textures) to be ineligible for space9 bindless: " + diag.Message);
            M23_CHECK(!elig9.Eligible && !elig9.Reason.empty(),
                      "mg9 (>8 textures) must be rejected cleanly with non-empty reason");

            const auto mgAdd = MakeMultiTextureGraphDoc("BindlessAdditive", 900104ull, 2u, "Additive");
            MaterialGraphBindlessEligibility eligAdd{};
            M23_CHECK(!MaterialGraphHLSL::EvaluateBindlessEligibility(mgAdd, eligAdd, &diag),
                      "Expected Additive graph to be ineligible for space9 bindless: " + diag.Message);
            M23_CHECK(!eligAdd.Eligible && !eligAdd.Reason.empty(),
                      "Additive MaterialGraph must stay on fixed-slot Forward path");

            const auto mgPart = MakeMultiTextureGraphDoc("BindlessParticle", 900105ull, 0u, "Opaque", true);
            MaterialGraphBindlessEligibility eligPart{};
            M23_CHECK(!MaterialGraphHLSL::EvaluateBindlessEligibility(mgPart, eligPart, &diag),
                      "Expected ParticleColor graph to be ineligible for space9 bindless: " + diag.Message);
            M23_CHECK(!eligPart.Eligible && !eligPart.Reason.empty(),
                      "Particle node MaterialGraph must stay on particle/fixed-slot path");
        }

        // C23-17.2 Hybrid Pass Order Validation
        {
            EffectiveViewRouteDecision route{};
            route.GeometryRoute = EffectiveGeometryRoute::VisibilityIndexedIndirect;
            route.LightingRoute = EffectiveClusterLightingRoute::ClusteredForwardPlus;
            route.VisibilityBufferActive = true;
            route.ReceiverSurfacePrepRequired = true;

            using P = M23GraphContract::M23PassKind;
            std::string err;
            M23_CHECK(M23GraphContract::ValidateHybridPassOrder({
                P::InstanceUploadAndAdmission,
                P::ClusterLightCulling,
                P::Phase1VisibilityRaster,
                P::ForwardFallbackAndSkeletalCoverage,
                P::ReceiverSurfacePrep,
                P::VisibilityResolve,
                P::SharedIndirectSpecularResolve,
                P::TransparentForward,
                P::PostProcess
            }, route, err), "Expected canonical hybrid pass order to validate: " + err);

            M23_CHECK(!M23GraphContract::ValidateHybridPassOrder({
                P::InstanceUploadAndAdmission,
                P::ClusterLightCulling,
                P::VisibilityResolve,
                P::Phase1VisibilityRaster,
                P::ForwardFallbackAndSkeletalCoverage,
                P::ReceiverSurfacePrep
            }, route, err), "Expected inverted VisibilityResolve before Phase1VisibilityRaster to fail");

            M23_CHECK(!M23GraphContract::ValidateHybridPassOrder({
                P::InstanceUploadAndAdmission,
                P::Phase1VisibilityRaster,
                P::VisibilityResolve
            }, route, err), "Expected missing ReceiverSurfacePrep/ForwardFallback to fail");
        }

        std::cout << "PASS M23HybridVisibilityIntegration CPU (C23-09.3, C23-17.2)\n";
        return true;
    }

    // -------------------------------------------------------------------------
    // GPU Readback & Geometry Helpers
    // -------------------------------------------------------------------------
    std::vector<glm::vec4> ReadbackRGBA8(RHITexture& tex) {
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
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::ShaderResource, RHIResourceLayout::CopySource);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* ptr = static_cast<const uint8_t*>(rb.Map());
        if (!ptr) return {};
        std::vector<glm::vec4> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* row = ptr + static_cast<size_t>(y) * rowPitch;
            for (uint32_t x = 0; x < w; ++x) {
                const uint8_t* p = row + x * 4u;
                out[static_cast<size_t>(y) * w + x] = {
                    p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f, p[3] / 255.0f
                };
            }
        }
        rb.Unmap();
        return out;
    }

    std::vector<glm::vec4> ReadbackRGBA16F(const RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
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
        const auto* ptr = static_cast<const uint8_t*>(rb.Map());
        if (!ptr) return {};
        std::vector<glm::vec4> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint16_t*>(ptr + static_cast<size_t>(y) * rowPitch);
            for (uint32_t x = 0; x < w; ++x) {
                const uint16_t* p = row + x * 4u;
                out[static_cast<size_t>(y) * w + x] = {
                    HalfToFloat(p[0]), HalfToFloat(p[1]), HalfToFloat(p[2]), HalfToFloat(p[3])
                };
            }
        }
        rb.Unmap();
        return out;
    }

    std::vector<uint32_t> ReadbackR32UInt(const RHITexture& tex, RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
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
        const auto* ptr = static_cast<const uint8_t*>(rb.Map());
        if (!ptr) return {};
        std::vector<uint32_t> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0; y < h; ++y) {
            const auto* row = reinterpret_cast<const uint32_t*>(ptr + static_cast<size_t>(y) * rowPitch);
            std::memcpy(out.data() + static_cast<size_t>(y) * w, row, rawRow);
        }
        rb.Unmap();
        return out;
    }

    float MeanRGBDiff(const std::vector<glm::vec4>& a, const std::vector<glm::vec4>& b) {
        if (a.size() != b.size() || a.empty()) return 999.0f;
        double sum = 0.0;
        for (size_t i = 0; i < a.size(); ++i) {
            sum += std::abs(a[i].r - b[i].r) + std::abs(a[i].g - b[i].g) + std::abs(a[i].b - b[i].b);
        }
        return static_cast<float>(sum / (3.0 * static_cast<double>(a.size())));
    }

    std::shared_ptr<RHIViewTargets> BuildTargetsForSettings(const RHIDevice& device,
                                                            const SceneRenderSettings& reqSettings,
                                                            uint32_t width,
                                                            uint32_t height,
                                                            RHITextureFormat colorFmt = RHITextureFormat::RGBA8_UNORM) {
        const auto backendPolicy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
        const auto effective = ViewTargetContract::ResolveEffectiveSettings(
            backendPolicy.ResolveSettings(reqSettings), false, true, nullptr);
        ViewTargetContract::ViewTargetPolicyInput ti{};
        ti.Width = width;
        ti.Height = height;
        ti.ColorFormat = colorFmt;
        ti.DepthFormat = RHITextureFormat::D32_FLOAT;
        ti.EnableDepth = true;
        ti.OwnPrimary = false;
        ti.IsSubCapture = false;
        ti.WantsSubsurface = false;
        const RHIViewTargetDesc desc = ViewTargetContract::BuildViewTargetDesc(effective, ti);
        auto vt = std::make_shared<RHIViewTargets>();
        if (!vt->Configure(desc, nullptr, nullptr, FroxelHistoryPolicy::AllowStaticFog)) {
            return nullptr;
        }
        return vt;
    }

    bool ProjectWorldPoint(const PerspectiveCamera& cam, uint32_t w, uint32_t h, const glm::vec3& wp, uint32_t& outX, uint32_t& outY) {
        const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(wp, 1.0f);
        if (clip.w <= 1e-5f) return false;
        const float u = (clip.x / clip.w) * 0.5f + 0.5f;
        const float v = 0.5f - (clip.y / clip.w) * 0.5f;
        if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f) return false;
        outX = std::min(w - 1u, static_cast<uint32_t>(u * static_cast<float>(w)));
        outY = std::min(h - 1u, static_cast<uint32_t>(v * static_cast<float>(h)));
        return true;
    }

    std::shared_ptr<RHISkinnedMesh> MakeSkinnedCube(float halfExtent) {
        std::vector<RHISkinnedVertex3D> verts;
        std::vector<uint32_t> indices;
        struct FaceSpec { glm::vec3 n, t, u, v; };
        const std::array<FaceSpec, 6> faces = {{
            { { 0, 0, 1}, { 1, 0, 0}, { 1, 0, 0}, { 0, 1, 0} },
            { { 0, 0,-1}, {-1, 0, 0}, {-1, 0, 0}, { 0, 1, 0} },
            { { 1, 0, 0}, { 0, 0,-1}, { 0, 0,-1}, { 0, 1, 0} },
            { {-1, 0, 0}, { 0, 0, 1}, { 0, 0, 1}, { 0, 1, 0} },
            { { 0, 1, 0}, { 1, 0, 0}, { 1, 0, 0}, { 0, 0,-1} },
            { { 0,-1, 0}, { 1, 0, 0}, { 1, 0, 0}, { 0, 0, 1} },
        }};
        for (const auto& f : faces) {
            const uint32_t base = static_cast<uint32_t>(verts.size());
            const std::array<glm::vec2, 4> corners = {{ {-1,-1}, {1,-1}, {1,1}, {-1,1} }};
            const std::array<glm::vec2, 4> uvs = {{ {0,0}, {1,0}, {1,1}, {0,1} }};
            for (int c = 0; c < 4; ++c) {
                RHISkinnedVertex3D v{};
                v.Position = (f.n + f.u * corners[c].x + f.v * corners[c].y) * halfExtent;
                v.Normal = f.n;
                v.Tangent = glm::vec4(f.t, 1.0f);
                v.TexCoord = uvs[c];
                v.Color = glm::vec4(1.0f);
                v.JointIndices = glm::uvec4(0u);
                v.JointWeights = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                verts.push_back(v);
            }
            indices.insert(indices.end(), { base + 0u, base + 1u, base + 2u, base + 0u, base + 2u, base + 3u });
        }
        const std::vector<RHISkinnedSubmesh> submeshes = {{
            "Body", "slot_0", 0u, 0u, static_cast<uint32_t>(indices.size()),
            0u, static_cast<uint32_t>(verts.size()),
            glm::vec3(-halfExtent), glm::vec3(halfExtent)
        }};
        auto mesh = std::make_shared<RHISkinnedMesh>();
        if (!mesh->Init(verts, indices, submeshes, "HybridSkinnedCube")) return nullptr;
        return mesh;
    }

    std::shared_ptr<RHIMesh> MakeTwoLODBoxMesh(float halfExtent) {
        auto buildBoxRaw = [&](int gridDiv) -> RHIRawMeshLODInput {
            RHIRawMeshLODInput in{};
            in.RelativeError = (gridDiv > 1) ? 0.001f : 0.05f;
            struct Face { glm::vec3 n, u, v; };
            const std::array<Face, 6> faces = {{
                { { 0, 0, 1}, { 1, 0, 0}, { 0, 1, 0} },
                { { 0, 0,-1}, {-1, 0, 0}, { 0, 1, 0} },
                { { 1, 0, 0}, { 0, 0,-1}, { 0, 1, 0} },
                { {-1, 0, 0}, { 0, 0, 1}, { 0, 1, 0} },
                { { 0, 1, 0}, { 1, 0, 0}, { 0, 0,-1} },
                { { 0,-1, 0}, { 1, 0, 0}, { 0, 0, 1} },
            }};
            for (const auto& f : faces) {
                const uint32_t base = static_cast<uint32_t>(in.Positions.size());
                for (int y = 0; y <= gridDiv; ++y) {
                    for (int x = 0; x <= gridDiv; ++x) {
                        const float fx = static_cast<float>(x) / static_cast<float>(gridDiv);
                        const float fy = static_cast<float>(y) / static_cast<float>(gridDiv);
                        const float sx = fx * 2.0f - 1.0f;
                        const float sy = fy * 2.0f - 1.0f;
                        in.Positions.push_back((f.n + f.u * sx + f.v * sy) * halfExtent);
                        in.Normals.push_back(f.n);
                        in.UVs.emplace_back(fx, fy);
                    }
                }
                const int stride = gridDiv + 1;
                for (int y = 0; y < gridDiv; ++y) {
                    for (int x = 0; x < gridDiv; ++x) {
                        const uint32_t i0 = base + static_cast<uint32_t>(y * stride + x);
                        const uint32_t i1 = i0 + 1u;
                        const uint32_t i2 = i0 + static_cast<uint32_t>(stride);
                        const uint32_t i3 = i2 + 1u;
                        in.Indices.insert(in.Indices.end(), { i0, i1, i3, i0, i3, i2 });
                    }
                }
            }
            return in;
        };
        std::vector<RHIRawMeshLODInput> lods = { buildBoxRaw(4), buildBoxRaw(1) };
        return RHIMesh::CreateFromRawWithLODs(lods, glm::vec4(1.0f), "TwoLODBox");
    }

    // -------------------------------------------------------------------------
    // GPU Subtests (DX12 & Vulkan)
    // -------------------------------------------------------------------------
    bool RunSubtestA_BindlessMaterialGraphs(RHIType backend, RHISceneRenderer& renderer, const std::filesystem::path& tempDir) {
        auto& device = RHIDevice::Get();
        std::filesystem::create_directories(tempDir);

        const std::string tag = (backend == RHIType::Vulkan) ? "vk" : "dx12";
        const auto mg2Path = tempDir / ("m23_mg2_" + tag + ".axleasset");
        const auto mg5Path = tempDir / ("m23_mg5_" + tag + ".axleasset");
        const auto mg9Path = tempDir / ("m23_mg9_" + tag + ".axleasset");

        M23_CHECK(MaterialGraph::Save(mg2Path, MakeMultiTextureGraphDoc("M23MG2_" + tag, 910201ull, 2u)), "Save mg2");
        M23_CHECK(MaterialGraph::Save(mg5Path, MakeMultiTextureGraphDoc("M23MG5_" + tag, 910202ull, 5u)), "Save mg5");
        M23_CHECK(MaterialGraph::Save(mg9Path, MakeMultiTextureGraphDoc("M23MG9_" + tag, 910203ull, 9u)), "Save mg9");

        auto cube = RHIMesh::CreateCube(1.2f);
        M23_CHECK(cube && cube->IsValid(), "Cube creation failed");

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 128u;
        RHITexture colorTex, depthTex;
        M23_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubA_Color")) &&
                  depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubA_Depth")),
                  "Target init failed");

        RenderWorld world;
        world.SceneRevision = 1u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.2f, 0.5f, 1.0f));
        world.DirectionalLight->Intensity = 1.8f;
        world.DirectionalLight->AmbientIntensity = 0.35f;
        world.DirectionalLight->CastsShadows = false;

        auto makeGraphInst = [&](uint32_t id, const glm::vec3& pos, const std::filesystem::path& path) {
            RenderMeshInstance inst{};
            inst.EntityID = id;
            inst.StableUUID = id;
            inst.NativeMesh = cube;
            inst.NativeView = cube->CaptureView();
            inst.WorldTransform = glm::translate(glm::mat4(1.0f), pos);
            inst.Material.UseMaterialGraph = true;
            inst.Material.MaterialPath = path.string();
            inst.CastsShadows = false;
            return inst;
        };
        world.Meshes.push_back(makeGraphInst(101u, { -2.0f, 0.0f, -5.0f }, mg2Path));
        world.Meshes.push_back(makeGraphInst(102u, {  0.0f, 0.0f, -5.0f }, mg5Path));
        world.Meshes.push_back(makeGraphInst(103u, {  2.0f, 0.0f, -5.0f }, mg9Path));

        PerspectiveCamera cam(50.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        SceneRenderSettings settings{};
        settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        settings.EnableSkybox = false;
        settings.EnableParticles = false;
        settings.EnableShadows = false;
        settings.EnableStudioLightLobes = false;
        settings.EnableGTAO = false;
        settings.EnableSSR = false;
        settings.EnableBloom = false;
        settings.EnableToneMapping = false;
        settings.EnableFXAA = false;
        settings.ClearColor = { 0.05f, 0.06f, 0.08f, 1.0f };

        // 1. Fixed-slot reference
        settings.EnableBindlessMaterials = false;
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, settings);
        M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubA reference render failed");
        const auto refImg = ReadbackRGBA8(colorTex);
        M23_CHECK(refImg.size() == size_t(W) * H, "SubA ref readback failed");

        // 2. Active hardware bindless tier: Tier 2 runs mg2+mg5 bindless; Tier 1 (Vulkan) downgrades mg5 to fixed-slot
        RHIBindlessRegistry::Get().Shutdown();
        M23_CHECK(RHIBindlessRegistry::Get().InitWithDesc({}), "Init active-tier RHIBindlessRegistry failed");
        const uint32_t activeHwTier = RHIBindlessRegistry::Get().GetTierBudget().Tier;
        const uint32_t expectedBindlessHW = (activeHwTier >= 2u) ? 2u : 1u;
        const uint32_t expectedFallbackHW = 3u - expectedBindlessHW;
        settings.EnableBindlessMaterials = true;
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, settings);
        M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubA bindless render failed");
        const auto statsT2 = renderer.GetLastReceiverSurfaceStats();
        M23_CHECK(statsT2.MaterialGraphBindlessDrawCount >= expectedBindlessHW &&
                  statsT2.MaterialGraphFixedFallbackCount >= expectedFallbackHW,
                  "SubA expected >=" + std::to_string(expectedBindlessHW) + " bindless and >=" +
                  std::to_string(expectedFallbackHW) + " fixed-fallback MaterialGraphs (tier=" +
                  std::to_string(activeHwTier) + "), got " +
                  std::to_string(statsT2.MaterialGraphBindlessDrawCount) + "/" +
                  std::to_string(statsT2.MaterialGraphFixedFallbackCount));
        const auto blImg = ReadbackRGBA8(colorTex);
        const float diffT2 = MeanRGBDiff(blImg, refImg);
        M23_CHECK(diffT2 < 0.025f, "SubA Tier 2 bindless vs fixed-slot image diff too high: " + std::to_string(diffT2));

        // 3. Forced Tier 1 downgrade: mg2 stays bindless, mg5 + mg9 downgrade cleanly to fixed-slot
        RHIBindlessRegistry::Get().Shutdown();
        RHIBindlessDesc t1Desc{};
        t1Desc.ForceTier1Downgrade = true;
        M23_CHECK(RHIBindlessRegistry::Get().InitWithDesc(t1Desc), "Init Tier 1 RHIBindlessRegistry failed");
        M23_CHECK(RHIBindlessRegistry::Get().GetTierBudget().Tier == 1u, "Expected forced Tier 1 budget");

        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, settings);
        M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubA Tier 1 render failed");
        const auto statsT1 = renderer.GetLastReceiverSurfaceStats();
        M23_CHECK(statsT1.MaterialGraphBindlessDrawCount >= 1u && statsT1.MaterialGraphFixedFallbackCount >= 2u,
                  "SubA Tier 1 expected >=1 bindless and >=2 fixed-fallback, got " +
                  std::to_string(statsT1.MaterialGraphBindlessDrawCount) + "/" +
                  std::to_string(statsT1.MaterialGraphFixedFallbackCount));
        const auto t1Img = ReadbackRGBA8(colorTex);
        const float diffT1 = MeanRGBDiff(t1Img, refImg);
        M23_CHECK(diffT1 < 0.025f, "SubA Tier 1 vs fixed-slot image diff too high: " + std::to_string(diffT1));

        // Restore full default bindless registry
        RHIBindlessRegistry::Get().Shutdown();
        M23_CHECK(RHIBindlessRegistry::Get().InitWithDesc({}), "Restore RHIBindlessRegistry failed");
        std::cout << "  PASS SubtestA Bindless MaterialGraph parity + Tier-1 downgrade (diffT2=" << diffT2
                  << ", diffT1=" << diffT1 << ")\n";
        return true;
    }

    bool RunSubtestB_HybridVisBufferAndPicking(RHISceneRenderer& renderer) {
        auto& device = RHIDevice::Get();

        auto cube = RHIMesh::CreateCube(1.2f);
        auto quad = RHIMesh::CreatePlane(1.1f, 1.1f, 1u, 1u);
        auto skel = MakeSkinnedCube(0.55f);
        M23_CHECK(cube && cube->IsValid() && quad && quad->IsValid() && skel && skel->IsValid(),
                  "SubB meshes invalid");

        // Half-discard alpha cutout texture
        auto cutoutTex = std::make_shared<RHITexture>();
        auto alphaDesc = RHITextureDesc::RenderTarget2D(16, 16, RHITextureFormat::RGBA8_UNORM, "SubB_CutoutAlpha");
        alphaDesc.Usage = RHITextureUsage::ShaderResource;
        M23_CHECK(cutoutTex->Init(alphaDesc), "SubB cutout texture init failed");
        {
            std::vector<uint8_t> bytes(16u * 16u * 4u, 255u);
            for (size_t i = 0; i < 16u * 16u; ++i) {
                const uint32_t y = static_cast<uint32_t>(i / 16u);
                const uint32_t x = static_cast<uint32_t>(i % 16u);
                bytes[i * 4u + 0u] = 40u;
                bytes[i * 4u + 1u] = 190u;
                bytes[i * 4u + 2u] = 70u;
                bytes[i * 4u + 3u] = (x + y) % 2u == 0u ? 255u : 0u;
            }
            nri::TextureSubresourceUploadDesc sub{ bytes.data(), 1u, 16u * 4u, 16u * 16u * 4u };
            nri::TextureUploadDesc up{};
            up.texture = cutoutTex->GetNative();
            up.subresources = &sub;
            up.planes = nri::PlaneBits::COLOR;
            up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER };
            M23_CHECK(device.UploadData(&up, 1, nullptr, 0) == nri::Result::SUCCESS, "SubB cutout upload failed");
        }

        RHIMaterialDesc matOpaqueDescA{};
        matOpaqueDescA.ShadingModel = RHIShadingModel::SolidColor;
        matOpaqueDescA.SurfaceType = SurfaceType::Opaque;
        matOpaqueDescA.BaseColor = { 0.85f, 0.25f, 0.20f, 1.0f };
        matOpaqueDescA.Roughness = 0.45f;
        auto matRed = std::make_shared<RHIMaterial>(matOpaqueDescA);

        RHIMaterialDesc matOpaqueDescB{};
        matOpaqueDescB.ShadingModel = RHIShadingModel::SolidColor;
        matOpaqueDescB.SurfaceType = SurfaceType::Opaque;
        matOpaqueDescB.BaseColor = { 0.20f, 0.45f, 0.88f, 1.0f };
        matOpaqueDescB.Roughness = 0.40f;
        auto matBlue = std::make_shared<RHIMaterial>(matOpaqueDescB);

        RHIMaterialDesc matCutoutDesc{};
        matCutoutDesc.ShadingModel = RHIShadingModel::TexturedPBR;
        matCutoutDesc.SurfaceType = SurfaceType::Cutout;
        matCutoutDesc.AlphaCutoff = 0.5f;
        matCutoutDesc.Roughness = 0.5f;
        auto matCutout = std::make_shared<RHIMaterial>(matCutoutDesc);
        matCutout->SetTexture(RHITextureSlot::Albedo, cutoutTex);

        RHIMaterialDesc matSkelDesc{};
        matSkelDesc.ShadingModel = RHIShadingModel::SolidColor;
        matSkelDesc.SurfaceType = SurfaceType::Opaque;
        matSkelDesc.BaseColor = { 0.92f, 0.78f, 0.22f, 1.0f };
        matSkelDesc.Roughness = 0.35f;
        auto matGold = std::make_shared<RHIMaterial>(matSkelDesc);

        RenderWorld world;
        world.SceneRevision = 1u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.3f, 0.7f, 0.8f));
        world.DirectionalLight->Intensity = 1.4f;
        world.DirectionalLight->AmbientIntensity = 0.3f;
        world.DirectionalLight->CastsShadows = false;
        world.Skybox.Enabled = true;

        RenderPointLight pt{};
        pt.EntityID = 501u;
        pt.Position = { 0.0f, 1.2f, -2.5f };
        pt.Color = { 1.0f, 0.85f, 0.65f };
        pt.Intensity = 3.0f;
        pt.Radius = 10.0f;
        world.PointLights.push_back(pt);

        // VisBuffer Cube 201 on left (z = -5.5), Skeleton A (204) IN FRONT at z = -4.2 covering center-left
        RenderMeshInstance visA{};
        visA.EntityID = 201u;
        visA.StableUUID = 201u;
        visA.NativeMesh = cube;
        visA.NativeView = cube->CaptureView();
        visA.WorldTransform = glm::translate(glm::mat4(1.0f), { -1.6f, 0.0f, -5.5f });
        visA.Material.RHIMaterialAsset = matRed;
        visA.Material.AlbedoColor = matOpaqueDescA.BaseColor;
        visA.CastsShadows = false;
        world.Meshes.push_back(visA);

        // VisBuffer Cube 202 on right (z = -4.5), Skeleton B (205) BEHIND at z = -6.0 (occluded by 202)
        RenderMeshInstance visB{};
        visB.EntityID = 202u;
        visB.StableUUID = 202u;
        visB.NativeMesh = cube;
        visB.NativeView = cube->CaptureView();
        visB.WorldTransform = glm::translate(glm::mat4(1.0f), { 1.5f, 0.0f, -4.5f });
        visB.Material.RHIMaterialAsset = matBlue;
        visB.Material.AlbedoColor = matOpaqueDescB.BaseColor;
        visB.CastsShadows = false;
        world.Meshes.push_back(visB);

        // Cutout mesh 203 top-center
        RenderMeshInstance cut{};
        cut.EntityID = 203u;
        cut.StableUUID = 203u;
        cut.NativeMesh = quad;
        cut.NativeView = quad->CaptureView();
        cut.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.85f, -5.2f }) *
                             glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), { 1.0f, 0.0f, 0.0f });
        cut.Material.RHIMaterialAsset = matCutout;
        cut.CastsShadows = false;
        world.Meshes.push_back(cut);

        auto addSkel = [&](uint32_t id, const glm::vec3& pos) {
            RenderSkinInstance s{};
            s.EntityID = id;
            s.StableUUID = id;
            s.NativeMesh = skel;
            s.NativeView = skel->CaptureView();
            s.WorldTransform = glm::translate(glm::mat4(1.0f), pos);
            s.WorldBoundsMin = pos - glm::vec3(0.75f);
            s.WorldBoundsMax = pos + glm::vec3(0.75f);
            s.HasValidBounds = true;
            s.CastsShadows = false;
            RenderPackedBoneMatrix3x4 idMat{};
            s.CurrPalette = { idMat };
            s.PrevPalette = { idMat };
            RenderMaterialData sm{};
            sm.RHIMaterialAsset = matGold;
            sm.AlbedoColor = matSkelDesc.BaseColor;
            s.SubmeshMaterials = { sm };
            world.Skins.push_back(s);
        };
        addSkel(204u, { -1.2f, 0.0f, -3.9f }); // Front of Cube 201 -> wins depth ownership!
        addSkel(205u, {  1.5f, 0.0f, -6.2f }); // Behind Cube 202 -> occluded by VisBuffer!

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 128u;
        RHITexture colorTex, depthTex;
        M23_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubB_Color")) &&
                  depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubB_Depth")),
                  "SubB target init failed");

        PerspectiveCamera cam(52.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        // 1. In-place HDR resolve mode (ToneMap ON with canonical ViewTargets)
        {
            SceneRenderSettings hdrSet{};
            hdrSet.EnableClusteredLighting = true;
            hdrSet.EnableBindlessMaterials = true;
            hdrSet.EnableSkybox = true;
            hdrSet.EnableParticles = false;
            hdrSet.EnableShadows = false;
            hdrSet.EnableStudioLightLobes = false;
            hdrSet.EnableGTAO = false;
            hdrSet.EnableSSR = false;
            hdrSet.EnableBloom = false;
            hdrSet.EnableFXAA = false;
            hdrSet.EnableToneMapping = true;

            auto vtHdr = BuildTargetsForSettings(device, hdrSet, W, H, RHITextureFormat::RGBA8_UNORM);
            M23_CHECK(vtHdr != nullptr, "SubB ViewTargets failed");

            hdrSet.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, hdrSet, nullptr, vtHdr);
            M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubB HDR CPUForward failed");
            const auto fwdHdrImg = ReadbackRGBA8(colorTex);

            hdrSet.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, hdrSet, nullptr, vtHdr);
            M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubB HDR VisibilityIndexed failed");
            const auto& route = renderer.GetLastEffectiveViewRoute();
            const auto& stats = renderer.GetLastReceiverSurfaceStats();
            M23_CHECK(route.VisibilityBufferActive && stats.EligibleVisDrawCount >= 2u &&
                      stats.SkeletalForwardDrawCount >= 2u && stats.UsedInPlaceResolve,
                      "SubB expected active in-place VisBuffer + skeletal forward draws");
            const auto visHdrImg = ReadbackRGBA8(colorTex);
            const float diffHdr = MeanRGBDiff(visHdrImg, fwdHdrImg);
            M23_CHECK(diffHdr < 0.035f, "SubB HDR VisBuffer vs CPUForward diff too high: " + std::to_string(diffHdr));
            std::cout << "  PASS SubtestB HDR InPlace Resolve vs CPUForward (meanDiff=" << diffHdr << ")\n";
        }

        // 2. LDR scratch composite mode (ToneMap OFF, direct RGBA8_UNORM target -> UsedInPlaceResolve == false)
        {
            SceneRenderSettings ldrSet{};
            ldrSet.EnableClusteredLighting = true;
            ldrSet.EnableBindlessMaterials = true;
            ldrSet.EnableSkybox = true;
            ldrSet.EnableParticles = false;
            ldrSet.EnableShadows = false;
            ldrSet.EnableStudioLightLobes = false;
            ldrSet.EnableGTAO = false;
            ldrSet.EnableSSR = false;
            ldrSet.EnableBloom = false;
            ldrSet.EnableFXAA = false;
            ldrSet.EnableToneMapping = false;

            ldrSet.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, ldrSet);
            M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubB LDR CPUForward failed");
            const auto fwdLdrImg = ReadbackRGBA8(colorTex);

            ldrSet.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            renderer.RenderWorldView(world, cam, &colorTex, &depthTex, ldrSet);
            M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubB LDR VisibilityIndexed failed");
            const auto& stats = renderer.GetLastReceiverSurfaceStats();
            M23_CHECK(stats.Valid && !stats.UsedInPlaceResolve && stats.EligibleVisDrawCount >= 2u,
                      "SubB LDR expected Scratch Composite path (UsedInPlaceResolve == false)");
            const auto visLdrImg = ReadbackRGBA8(colorTex);
            const float diffLdr = MeanRGBDiff(visLdrImg, fwdLdrImg);
            M23_CHECK(diffLdr < 0.035f, "SubB LDR VisBuffer vs CPUForward diff too high: " + std::to_string(diffLdr));
            std::cout << "  PASS SubtestB LDR Scratch Composite vs CPUForward (meanDiff=" << diffLdr << ")\n";
        }

        // 3. Entity Picking across VisBuffer and Skeletal space6 owners
        uint32_t pxVis = 0u, pyVis = 0u, pxSkel = 0u, pySkel = 0u;
        M23_CHECK(ProjectWorldPoint(cam, W, H, { 1.5f, 0.0f, -3.9f }, pxVis, pyVis), "Project VisBuffer entity failed");
        M23_CHECK(ProjectWorldPoint(cam, W, H, { -1.2f, 0.0f, -3.35f }, pxSkel, pySkel), "Project Skel entity failed");
        const uint32_t pickedVis = renderer.PickEntity(world, cam, W, H, pxVis, pyVis);
        const uint32_t pickedSkel = renderer.PickEntity(world, cam, W, H, pxSkel, pySkel);
        M23_CHECK(pickedVis == 202u && pickedSkel == 204u,
                  "PickEntity expected (202, 204), got (" + std::to_string(pickedVis) + ", " + std::to_string(pickedSkel) + ")");

        return true;
    }

    bool RunSubtestC_ReceiverContractsAndLODHistory(RHISceneRenderer& renderer) {
        auto& device = RHIDevice::Get();

        auto multiLodMesh = MakeTwoLODBoxMesh(0.75f);
        auto staticCube = RHIMesh::CreateCube(1.5f);
        M23_CHECK(multiLodMesh && multiLodMesh->IsValid() && multiLodMesh->GetLODCount() == 2u &&
                  staticCube && staticCube->IsValid(),
                  "SubC mesh creation failed");

        RHIMaterialDesc matDesc{};
        matDesc.ShadingModel = RHIShadingModel::SolidColor;
        matDesc.SurfaceType = SurfaceType::Opaque;
        matDesc.Roughness = 0.25f;
        matDesc.BaseColor = { 0.8f, 0.82f, 0.85f, 1.0f };
        auto mat = std::make_shared<RHIMaterial>(matDesc);

        RenderWorld world;
        world.SceneRevision = 1u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->CastsShadows = false;
        world.DirectionalLight->AmbientIntensity = 0.35f;

        RenderMeshInstance leftMesh{};
        leftMesh.EntityID = 301u;
        leftMesh.StableUUID = 301u;
        leftMesh.NativeMesh = multiLodMesh;
        leftMesh.NativeView = multiLodMesh->CaptureView();
        leftMesh.WorldTransform = glm::translate(glm::mat4(1.0f), { -1.5f, 0.0f, -4.5f });
        leftMesh.Material.RHIMaterialAsset = mat;
        leftMesh.Material.AlbedoColor = matDesc.BaseColor;
        leftMesh.CastsShadows = false;
        world.Meshes.push_back(leftMesh);

        RenderMeshInstance rightMesh{};
        rightMesh.EntityID = 302u;
        rightMesh.StableUUID = 302u;
        rightMesh.NativeMesh = staticCube;
        rightMesh.NativeView = staticCube->CaptureView();
        rightMesh.WorldTransform = glm::translate(glm::mat4(1.0f), { 1.5f, 0.0f, -4.5f });
        rightMesh.Material.RHIMaterialAsset = mat;
        rightMesh.Material.AlbedoColor = matDesc.BaseColor;
        rightMesh.CastsShadows = false;
        world.Meshes.push_back(rightMesh);

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 128u;
        RHITexture colorTex, depthTex;
        M23_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubC_Color")) &&
                  depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubC_Depth")),
                  "SubC targets init failed");

        PerspectiveCamera cam(50.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        // Frame 1: RT Off + SSR/Planar/TAA Off, LODBias = -10 (left mesh at LOD 0, right mesh at LOD 0)
        SceneRenderSettings settings{};
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.EnableBindlessMaterials = true;
        settings.EnableSSR = false;
        settings.EnablePlanarReflections = false;
        settings.EnableTAA = false;
        settings.EnableRayTracing = false;
        settings.EnableSkybox = false;
        settings.EnableShadows = false;
        settings.EnableParticles = false;
        settings.EnableStudioLightLobes = false;
        settings.EnableGTAO = false;
        settings.EnableMeshLOD = true;
        settings.EnableLODTemporalDither = false;
        settings.LODBias = -10.0f;

        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, settings);
        M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubC Frame 1 failed");

        const auto stats1 = renderer.GetLastReceiverSurfaceStats();
        M23_CHECK(stats1.Valid && stats1.VisBufferBytes == uint64_t(W) * H * 8ull && stats1.ReceiverTargetBytes > 0ull,
                  "SubC expected valid receiver bandwidth stats under RT Off");
        const auto* recNrm = renderer.GetLastReceiverNormalTexture();
        const auto* recMat = renderer.GetLastReceiverMaterialTexture();
        const auto* recMot = renderer.GetLastReceiverMotionValidityTexture();
        const auto* recCorr = renderer.GetLastCorrespondenceTexture();
        M23_CHECK(recNrm && recNrm->IsValid() && recMat && recMat->IsValid() &&
                  recMot && recMot->IsValid() && recCorr && recCorr->IsValid(),
                  "SubC receiver outputs must be allocated and ready under RT/SSR/Planar/TAA Off");

        uint32_t lx = 0u, ly = 0u, rx = 0u, ry = 0u;
        M23_CHECK(ProjectWorldPoint(cam, W, H, { -1.5f, 0.0f, -3.75f }, lx, ly) &&
                  ProjectWorldPoint(cam, W, H, {  1.5f, 0.0f, -3.75f }, rx, ry),
                  "SubC projection failed");

        const auto nrmData = ReadbackRGBA16F(*recNrm, RHIResourceLayout::ShaderResourceStorage);
        const auto corrData1 = ReadbackR32UInt(*recCorr, RHIResourceLayout::ShaderResourceStorage);
        M23_CHECK(nrmData.size() == size_t(W) * H && corrData1.size() == size_t(W) * H, "SubC Frame 1 readbacks failed");
        const size_t lIdx = size_t(ly) * W + lx;
        const size_t rIdx = size_t(ry) * W + rx;
        M23_CHECK(nrmData[lIdx].w > 0.5f && corrData1[lIdx] != 0u && corrData1[rIdx] != 0u,
                  "SubC Frame 1 expected valid receiver normal and correspondence on both meshes");

        // Frame 2: LODBias = +10 -> Left 2-LOD mesh switches LOD 0->1; Right 1-LOD mesh stays LOD 0
        settings.LODBias = 10.0f;
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, settings);
        M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubC Frame 2 failed");
        const auto* recMot2 = renderer.GetLastReceiverMotionValidityTexture();
        M23_CHECK(recMot2 && recMot2->IsValid(), "SubC Frame 2 motion validity missing");
        const auto mot2 = ReadbackRGBA16F(*recMot2, RHIResourceLayout::ShaderResourceStorage);
        M23_CHECK(mot2.size() == size_t(W) * H, "SubC Frame 2 readback failed");
        M23_CHECK(mot2[lIdx].z < 0.5f && mot2[rIdx].z > 0.5f,
                  "SubC expected LOD-changed left mesh validity (.z) <0.5 (" + std::to_string(mot2[lIdx].z) +
                  ") and unchanged right mesh validity (.z) >0.5 (" + std::to_string(mot2[rIdx].z) + ")");

        // Frame 3: With EnableSSR = true + canonical ViewTargets to verify consumer integration
        SceneRenderSettings ssrSettings = settings;
        ssrSettings.EnableSSR = true;
        ssrSettings.EnableToneMapping = true;
        auto vtSSR = BuildTargetsForSettings(device, ssrSettings, W, H, RHITextureFormat::RGBA8_UNORM);
        M23_CHECK(vtSSR != nullptr, "SubC SSR ViewTargets failed");
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, ssrSettings, nullptr, vtSSR);
        M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubC SSR integration frame failed");

        std::cout << "  PASS SubtestC Receiver Surface Prep + LOD Transition History Validity + SSR (visBytes="
                  << stats1.VisBufferBytes << ", recBytes=" << stats1.ReceiverTargetBytes << ")\n";
        return true;
    }

    bool RunSubtestD_LifecycleIsolationAndDeviceReset(RHIType backend, RHISceneRenderer& initialRenderer) {
        auto& device = RHIDevice::Get();

        auto cube = RHIMesh::CreateCube(1.2f);
        M23_CHECK(cube && cube->IsValid(), "SubD cube invalid");
        RHIMaterialDesc md{};
        md.BaseColor = { 0.3f, 0.7f, 0.9f, 1.0f };
        auto mat = std::make_shared<RHIMaterial>(md);

        RenderWorld world;
        world.SceneRevision = 1u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->CastsShadows = false;
        RenderMeshInstance mi{};
        mi.EntityID = 401u;
        mi.StableUUID = 401u;
        mi.NativeMesh = cube;
        mi.NativeView = cube->CaptureView();
        mi.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -4.5f });
        mi.Material.RHIMaterialAsset = mat;
        mi.Material.AlbedoColor = md.BaseColor;
        mi.CastsShadows = false;
        world.Meshes.push_back(mi);

        auto renderCycle = [&](RHISceneRenderer& renderer, uint32_t w, uint32_t h) -> bool {
            RHITexture mainCol, mainDep, secCol, secDep, oddCol, oddDep;
            M23_CHECK(mainCol.Init(RHITextureDesc::RenderTarget2D(w, h, RHITextureFormat::RGBA8_UNORM, "SubD_MainC")) &&
                      mainDep.Init(RHITextureDesc::DepthStencil2D(w, h, RHITextureFormat::D32_FLOAT, "SubD_MainD")) &&
                      secCol.Init(RHITextureDesc::RenderTarget2D(w, h, RHITextureFormat::RGBA8_UNORM, "SubD_SecC")) &&
                      secDep.Init(RHITextureDesc::DepthStencil2D(w, h, RHITextureFormat::D32_FLOAT, "SubD_SecD")) &&
                      oddCol.Init(RHITextureDesc::RenderTarget2D(193u, 127u, RHITextureFormat::RGBA8_UNORM, "SubD_OddC")) &&
                      oddDep.Init(RHITextureDesc::DepthStencil2D(193u, 127u, RHITextureFormat::D32_FLOAT, "SubD_OddD")),
                      "SubD targets init failed");

            PerspectiveCamera cam(50.0f, static_cast<float>(w) / static_cast<float>(h), 0.1f, 100.0f);
            cam.SetPosition({ 0.0f, 0.0f, 1.5f });

            SceneRenderSettings visSet{};
            visSet.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            visSet.EnableBindlessMaterials = true;
            visSet.EnableClusteredLighting = true;
            visSet.EnableSkybox = false;
            visSet.EnableShadows = false;
            visSet.EnableParticles = false;
            visSet.EnableStudioLightLobes = false;
            visSet.EnableGTAO = false;
            visSet.EnableSSR = false;
            visSet.EnableToneMapping = false;

            // Main view + SecondaryCamera view at same size (isolated per-view resources)
            renderer.RenderWorldView(world, cam, &mainCol, &mainDep, visSet, nullptr, {}, false, RenderViewKind::Main);
            M23_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetLastEffectiveViewRoute().VisibilityBufferActive,
                      "SubD Main VisBuffer render failed");
            renderer.RenderWorldView(world, cam, &secCol, &secDep, visSet, nullptr, {}, false, RenderViewKind::SecondaryCamera);
            M23_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetLastEffectiveViewRoute().VisibilityBufferActive,
                      "SubD SecondaryCamera VisBuffer render failed");

            // Route toggle VisibilityIndexed -> CPUForward -> VisibilityIndexed
            SceneRenderSettings fwdSet = visSet;
            fwdSet.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            renderer.RenderWorldView(world, cam, &mainCol, &mainDep, fwdSet, nullptr, {}, false, RenderViewKind::Main);
            M23_CHECK(renderer.WasLastRenderSuccessful() && !renderer.GetLastEffectiveViewRoute().VisibilityBufferActive,
                      "SubD CPUForward toggle failed");

            renderer.RenderWorldView(world, cam, &mainCol, &mainDep, visSet, nullptr, {}, false, RenderViewKind::Main);
            M23_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetLastEffectiveViewRoute().VisibilityBufferActive,
                      "SubD restore VisibilityIndexed failed");

            // Odd resize
            PerspectiveCamera oddCam(50.0f, 193.0f / 127.0f, 0.1f, 100.0f);
            oddCam.SetPosition({ 0.0f, 0.0f, 1.5f });
            renderer.RenderWorldView(world, oddCam, &oddCol, &oddDep, visSet, nullptr, {}, false, RenderViewKind::Main);
            M23_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetLastReceiverSurfaceStats().Width == 193u &&
                      renderer.GetLastReceiverSurfaceStats().Height == 127u && device.WaitIdle(),
                      "SubD odd resize failed");

            return true;
        };

        M23_CHECK(renderCycle(initialRenderer, 128u, 128u), "SubD initial lifecycle cycle failed");
        initialRenderer.Shutdown();

        // Device Reset + Recovery
        cube.reset();
        mat.reset();
        world.Clear();
        RHIBindlessRegistry::Get().Shutdown();
        device.Shutdown();

        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        M23_CHECK(device.Init(devDesc), "SubD RHIDevice re-init after reset failed");
        M23_CHECK(RHIBindlessRegistry::Get().InitWithDesc({}), "SubD bindless re-init failed");

        cube = RHIMesh::CreateCube(1.2f);
        mat = std::make_shared<RHIMaterial>(md);
        mi.NativeMesh = cube;
        mi.NativeView = cube->CaptureView();
        mi.Material.RHIMaterialAsset = mat;
        world.Meshes.push_back(mi);
        RHISceneRenderer postResetRenderer;
        M23_CHECK(postResetRenderer.Init(device), "SubD post-reset renderer init failed");
        M23_CHECK(renderCycle(postResetRenderer, 128u, 128u), "SubD post-device-reset lifecycle cycle failed");
        postResetRenderer.Shutdown();

        std::cout << "  PASS SubtestD Dual Views + Route Toggle + Odd Resize + Device Reset\n";
        return true;
    }

    bool RunSubtestE_MainPathGPUDrivenParity(RHIType backend, RHISceneRenderer& renderer) {
        auto& device = RHIDevice::Get();

        // Build a dense 20x20 grid facing +Z for multi-level ClusterDAG baking
        AxleMeshSource gridSrc{};
        gridSrc.Name = "SubE_DAGGrid20x20";
        constexpr uint32_t kSeg = 20u;
        constexpr uint32_t kVx = kSeg + 1u;
        gridSrc.Vertices.resize(size_t(kVx) * kVx);
        gridSrc.Normals.resize(size_t(kVx) * kVx);
        gridSrc.UVs.resize(size_t(kVx) * kVx);
        for (uint32_t y = 0u; y < kVx; ++y) {
            const float ty = static_cast<float>(y) / static_cast<float>(kSeg);
            const float py = (ty - 0.5f) * 1.4f;
            for (uint32_t x = 0u; x < kVx; ++x) {
                const float tx = static_cast<float>(x) / static_cast<float>(kSeg);
                const float px = (tx - 0.5f) * 1.4f;
                const float pz = 0.08f * std::sin(tx * 6.28318f) * std::cos(ty * 6.28318f);
                const size_t idx = size_t(y) * kVx + x;
                gridSrc.Vertices[idx] = { px, py, pz };
                gridSrc.Normals[idx] = { 0.0f, 0.0f, 1.0f };
                gridSrc.UVs[idx] = { tx * 2.0f, ty * 2.0f };
            }
        }
        for (uint32_t y = 0u; y < kSeg; ++y) {
            for (uint32_t x = 0u; x < kSeg; ++x) {
                const uint32_t i00 = y * kVx + x;
                const uint32_t i10 = y * kVx + (x + 1u);
                const uint32_t i01 = (y + 1u) * kVx + x;
                const uint32_t i11 = (y + 1u) * kVx + (x + 1u);
                gridSrc.Indices.push_back(i00);
                gridSrc.Indices.push_back(i10);
                gridSrc.Indices.push_back(i11);
                gridSrc.Indices.push_back(i00);
                gridSrc.Indices.push_back(i11);
                gridSrc.Indices.push_back(i01);
            }
        }

        StaticClusterDAGProfile dagProfile{};
        dagProfile.BaseMeshletProfile.MaxVertices = 64u;
        dagProfile.BaseMeshletProfile.MaxTriangles = 126u;
        dagProfile.TargetClustersPerGroup = 4u;
        dagProfile.SimplifyTargetRatio = 0.5f;
        const StaticClusterDAGBuildResult dagBuild = StaticClusterDAGBuilder::Build(gridSrc, dagProfile);
        M23_CHECK(dagBuild.Success && !dagBuild.Data.Nodes.empty(),
                  "SubE StaticClusterDAGBuilder::Build failed: " + dagBuild.ErrorMessage);
        std::vector<uint8_t> gpuBlob;
        std::string blobErr;
        M23_CHECK(StaticClusterDAGBuilder::PackGPUHierarchyBlob(dagBuild.Data, gpuBlob, &blobErr),
                  "SubE PackGPUHierarchyBlob failed: " + blobErr);

        auto dagMesh = RHIMesh::CreateFromRaw(
            gridSrc.Vertices, gridSrc.Indices, gridSrc.Normals, gridSrc.UVs, glm::vec4(1.0f), "SubE_DAGGrid");
        auto cubeMesh = RHIMesh::CreateCube(0.65f);
        M23_CHECK(dagMesh && dagMesh->IsValid() && cubeMesh && cubeMesh->IsValid(), "SubE meshes invalid");
        auto dagView = dagMesh->CaptureView();
        auto cubeView = cubeMesh->CaptureView();

        auto* arena = renderer.GetGeometryArena();
        M23_CHECK(arena && arena->IsValid(), "SubE geometry arena invalid");
        AssetGeometryAdmissionRequest admReq{};
        admReq.AssetKey = 980101ull;
        admReq.AssetName = "SubE_DAGGrid";
        admReq.FallbackMeshView = dagView;
        admReq.OptionalHierarchyData = gpuBlob.data();
        admReq.OptionalHierarchyBytes = gpuBlob.size();
        AssetAdmissionReport admReport{};
        const ArenaGeometryHandle admHandle = arena->AdmitAssetGeneration(admReq, nullptr, &admReport);
        M23_CHECK(admHandle.Valid && admHandle.HasHierarchy && admReport.HierarchyResident,
                  "SubE failed admitting CDAG hierarchy into renderer geometry arena: " + admReport.Reason);

        // Two distinct materials (SolidColor + TexturedPBR) to exercise material-family binning & indirect bucketing
        auto texAlbedo = std::make_shared<RHITexture>();
        auto texDesc = RHITextureDesc::RenderTarget2D(16u, 16u, RHITextureFormat::RGBA8_UNORM, "SubE_GridTex");
        texDesc.Usage = RHITextureUsage::ShaderResource;
        M23_CHECK(texAlbedo->Init(texDesc), "SubE albedo texture init failed");
        {
            std::vector<uint8_t> bytes(16u * 16u * 4u, 255u);
            for (uint32_t i = 0u; i < 16u * 16u; ++i) {
                const uint32_t x = i % 16u;
                const uint32_t y = i / 16u;
                const bool chk = ((x / 4u + y / 4u) % 2u) == 0u;
                bytes[i * 4u + 0u] = chk ? 55u : 205u;
                bytes[i * 4u + 1u] = chk ? 165u : 95u;
                bytes[i * 4u + 2u] = 220u;
                bytes[i * 4u + 3u] = 255u;
            }
            nri::TextureSubresourceUploadDesc sub{ bytes.data(), 1u, 16u * 4u, 16u * 16u * 4u };
            nri::TextureUploadDesc up{};
            up.texture = texAlbedo->GetNative();
            up.subresources = &sub;
            up.planes = nri::PlaneBits::COLOR;
            up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER };
            M23_CHECK(device.UploadData(&up, 1, nullptr, 0) == nri::Result::SUCCESS, "SubE texture upload failed");
        }

        RHIMaterialDesc mdSolid{};
        mdSolid.ShadingModel = RHIShadingModel::SolidColor;
        mdSolid.SurfaceType = SurfaceType::Opaque;
        mdSolid.CullMode = CullMode::Back;
        mdSolid.BaseColor = { 0.88f, 0.42f, 0.18f, 1.0f };
        mdSolid.Roughness = 0.42f;
        auto matSolid = std::make_shared<RHIMaterial>(mdSolid);

        RHIMaterialDesc mdTex{};
        mdTex.ShadingModel = RHIShadingModel::TexturedPBR;
        mdTex.SurfaceType = SurfaceType::Opaque;
        mdTex.CullMode = CullMode::Back;
        mdTex.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
        mdTex.Roughness = 0.38f;
        auto matTex = std::make_shared<RHIMaterial>(mdTex);
        matTex->SetTexture(RHITextureSlot::Albedo, texAlbedo);

        RenderWorld world{};
        world.SceneRevision = 1u;
        world.DirectionalLight = RenderDirectionalLight{};
        world.DirectionalLight->Direction = glm::normalize(glm::vec3(0.25f, 0.55f, 0.80f));
        world.DirectionalLight->Intensity = 1.35f;
        world.DirectionalLight->AmbientIntensity = 0.30f;
        world.DirectionalLight->CastsShadows = false;
        world.Skybox.Enabled = false;

        // 12 entities sharing 2 materials across 4x3 grid (plus CDAG panels & occluded rear cubes)
        uint32_t nextID = 800u;
        for (uint32_t row = 0u; row < 3u; ++row) {
            for (uint32_t col = 0u; col < 4u; ++col) {
                RenderMeshInstance inst{};
                inst.EntityID = nextID;
                inst.StableUUID = UUID(static_cast<uint64_t>(nextID));
                const bool useDag = (row == 1u);
                const bool useTex = ((row + col) % 2u) == 0u;
                inst.NativeMesh = useDag ? dagMesh : cubeMesh;
                inst.NativeView = useDag ? dagView : cubeView;
                const float x = (static_cast<float>(col) - 1.5f) * 1.35f;
                const float y = (static_cast<float>(row) - 1.0f) * 1.15f;
                const float z = -4.2f - 0.15f * static_cast<float>(col);
                inst.WorldTransform = glm::translate(glm::mat4(1.0f), { x, y, z });
                inst.PrevWorldTransform = inst.WorldTransform;
                inst.Material.RHIMaterialAsset = useTex ? matTex : matSolid;
                inst.Material.AlbedoColor = useTex ? mdTex.BaseColor : mdSolid.BaseColor;
                inst.CastsShadows = false;
                world.Meshes.push_back(std::move(inst));
                ++nextID;
            }
        }

        constexpr uint32_t W = 256u;
        constexpr uint32_t H = 192u;
        RHITexture colorTex, depthTex;
        M23_CHECK(colorTex.Init(RHITextureDesc::RenderTarget2D(W, H, RHITextureFormat::RGBA8_UNORM, "SubE_Color")) &&
                  depthTex.Init(RHITextureDesc::DepthStencil2D(W, H, RHITextureFormat::D32_FLOAT, "SubE_Depth")),
                  "SubE render targets init failed");

        PerspectiveCamera cam(52.0f, static_cast<float>(W) / static_cast<float>(H), 0.1f, 100.0f);
        cam.SetPosition({ 0.0f, 0.0f, 1.5f });

        auto makeSettings = [&](GeometryVisibilityMode mode) {
            SceneRenderSettings s{};
            s.GeometryRouteMode = mode;
            s.EnableBindlessMaterials = true;
            s.EnableClusteredLighting = false;
            s.EnableShadows = false;
            s.EnableSkybox = false;
            s.EnableGTAO = false;
            s.EnableSSR = false;
            s.EnablePlanarReflections = false;
            s.EnableTAA = false;
            s.EnableParticles = false;
            s.EnableStudioLightLobes = false;
            s.EnableToneMapping = false;
            s.EnableMeshLOD = true;
            s.EnableLODTemporalDither = false;
            s.LODBias = 3.0f;
            return s;
        };

        // 1. CPUForward reference
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, makeSettings(GeometryVisibilityMode::CPUForward));
        M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubE CPUForward baseline failed");
        const auto cpuImg = ReadbackRGBA8(colorTex);

        // 2. GPUIndirectLOD camera indirect culler in ForwardOpaquePass
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, makeSettings(GeometryVisibilityMode::GPUIndirectLOD));
        M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubE GPUIndirectLOD render failed");
        M23_CHECK(renderer.GetLastEffectiveViewRoute().GeometryRoute == EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD,
                  "SubE expected effective GPUCulledIndexedIndirectLOD route");
        const uint32_t camBatches = renderer.GetLastCameraGPUIndirectBatchCount();
        const uint32_t camCands = renderer.GetLastCameraGPUIndirectCandidateCount();
        M23_CHECK(camBatches >= 1u && camBatches <= 2u && camCands >= 12u,
                  "SubE expected 12 candidates compacted into <=2 camera indirect batches, got batches=" +
                  std::to_string(camBatches) + " cands=" + std::to_string(camCands));
        const auto gpuIndImg = ReadbackRGBA8(colorTex);
        const float diffInd = MeanRGBDiff(gpuIndImg, cpuImg);
        M23_CHECK(diffInd < 0.025f, "SubE GPUIndirectLOD vs CPUForward diff too high: " + std::to_string(diffInd));

        // 3. VisibilityIndexed (2 frames to prime + test Two-Phase History Hi-Z + Current-Max Hi-Z + Binned/Wave resolve)
        const auto visIdxSettings = makeSettings(GeometryVisibilityMode::VisibilityIndexed);
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, visIdxSettings);
        M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubE VisibilityIndexed frame 1 failed");
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, visIdxSettings);
        M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubE VisibilityIndexed frame 2 failed");
        M23_CHECK(renderer.GetLastEffectiveViewRoute().GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect,
                  "SubE expected effective VisibilityIndexedIndirect route");
        const uint32_t dagCands = renderer.GetLastVisibilityDAGCandidateCount();
        M23_CHECK(dagCands >= 12u && renderer.WasLastVisibilityTwoPhaseHiZUsed() && renderer.WasLastVisibilityBinnedResolveUsed(),
                  "SubE expected DAG>=12 + TwoPhaseHiZ + BinnedResolve active, got dagCands=" +
                  std::to_string(dagCands) +
                  " twoPhase=" + std::to_string(renderer.WasLastVisibilityTwoPhaseHiZUsed() ? 1 : 0) +
                  " binned=" + std::to_string(renderer.WasLastVisibilityBinnedResolveUsed() ? 1 : 0));

        VisBinTelemetry binTel{};
        std::array<uint32_t, 4> waveTel{};
        M23_CHECK(renderer.ReadbackLastVisibilityBinnedTelemetry(binTel) &&
                  binTel.TotalTiles > 0u && binTel.ActiveForegroundTiles > 0u,
                  "SubE expected non-empty binned tile telemetry on VisibilityIndexed");
        M23_CHECK(renderer.ReadbackLastVisibilityWaveTelemetry(waveTel) &&
                  (waveTel[0] + waveTel[1]) > 0u,
                  "SubE expected non-zero wave/fallback resolve telemetry on VisibilityIndexed");

        const auto visIdxImg = ReadbackRGBA8(colorTex);
        const float diffVisIdx = MeanRGBDiff(visIdxImg, cpuImg);
        M23_CHECK(diffVisIdx < 0.03f,
                  "SubE VisibilityIndexed vs CPUForward diff too high: " + std::to_string(diffVisIdx));

        // 4. VisibilityMeshShader (VisibilityTaskMesh with indirect list from Two-Phase ClusterCuller)
        const auto visMeshSettings = makeSettings(GeometryVisibilityMode::VisibilityMeshShader);
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, visMeshSettings);
        M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubE VisibilityMeshShader frame 1 failed");
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, visMeshSettings);
        M23_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubE VisibilityMeshShader frame 2 failed");
        if (device.GetCapabilities().IsMeshShaderSupported && device.GetCapabilities().SupportsMeshShaderInterface) {
            M23_CHECK(renderer.GetLastEffectiveViewRoute().GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh,
                      "SubE expected effective VisibilityTaskMesh route on mesh-shader-capable GPU");
        }
        M23_CHECK(renderer.GetLastVisibilityDAGCandidateCount() >= 12u &&
                  renderer.WasLastVisibilityTwoPhaseHiZUsed() &&
                  renderer.WasLastVisibilityBinnedResolveUsed(),
                  "SubE expected DAG + TwoPhaseHiZ + BinnedResolve on VisibilityMeshShader");

        VisBinTelemetry meshBinTel{};
        std::array<uint32_t, 4> meshWaveTel{};
        M23_CHECK(renderer.ReadbackLastVisibilityBinnedTelemetry(meshBinTel) &&
                  meshBinTel.TotalTiles > 0u && meshBinTel.ActiveForegroundTiles > 0u &&
                  renderer.ReadbackLastVisibilityWaveTelemetry(meshWaveTel) &&
                  (meshWaveTel[0] + meshWaveTel[1]) > 0u,
                  "SubE expected binned + wave telemetry on VisibilityMeshShader");

        const auto visMeshImg = ReadbackRGBA8(colorTex);
        const float diffVisMesh = MeanRGBDiff(visMeshImg, cpuImg);
        M23_CHECK(diffVisMesh < 0.03f,
                  "SubE VisibilityMeshShader vs CPUForward diff too high: " + std::to_string(diffVisMesh));

        std::cout << "  PASS SubtestE Main-Path GPU Parity (" << (backend == RHIType::Vulkan ? "vulkan" : "dx12")
                  << ": camBatches=" << camBatches << "/12 diffInd=" << diffInd
                  << " dagCands=" << dagCands << " binTiles=" << binTel.ActiveForegroundTiles
                  << " wave=(" << waveTel[0] << "," << waveTel[1] << ")"
                  << " diffVisIdx=" << diffVisIdx << " diffVisMesh=" << diffVisMesh << ")\n";
        return true;
    }

    bool RunGPUTests(RHIType backend) {
        const std::filesystem::path assetRoot = std::filesystem::path(AXLE_TEST_WORKSPACE_DIR);
        M23_CHECK(std::filesystem::exists(assetRoot / "assets/materials/reference/textures/carbon_weave.tga"),
                  "Missing fixture texture in AXLE_TEST_WORKSPACE_DIR/assets");
        FileSystem::SetAssetDirectory(assetRoot);
        const std::filesystem::path tempDir = std::filesystem::path(AXLE_TEST_WORKSPACE_DIR) / "m23_hybrid_temp";

        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        auto& device = RHIDevice::Get();
        M23_CHECK(device.Init(devDesc), "RHIDevice::Init failed");

        RHISceneRenderer renderer;
        bool ok = renderer.Init(device) &&
                  RunSubtestA_BindlessMaterialGraphs(backend, renderer, tempDir) &&
                  RunSubtestB_HybridVisBufferAndPicking(renderer) &&
                  RunSubtestC_ReceiverContractsAndLODHistory(renderer) &&
                  RunSubtestE_MainPathGPUDrivenParity(backend, renderer) &&
                  RunSubtestD_LifecycleIsolationAndDeviceReset(backend, renderer);
        renderer.Shutdown();

        RHIBindlessRegistry::Get().Shutdown();
        const uint32_t valErrors = GetRHIValidationErrorCount();
        device.Shutdown();

        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);

        M23_CHECK(valErrors == 0u, "Expected 0 RHI validation errors, saw " + std::to_string(valErrors));
        M23_CHECK(ok, "M23HybridVisibilityIntegration GPU subtests failed");
        std::cout << "PASS M23HybridVisibilityIntegration GPU ("
                  << (backend == RHIType::Vulkan ? "vulkan" : "dx12")
                  << ") (C23-08.2, C23-09.3, C23-15.2, C23-15.3, C23-17.1, C23-17.2, C23-18.3)\n";
        return true;
    }

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: AxleM23HybridVisibilityIntegrationTests <cpu|dx12|vulkan>\n";
        return 2;
    }
    const std::string mode = argv[1];
    try {
        if (mode == "cpu") {
            return RunCPUTests() ? 0 : 1;
        }
        if (mode == "dx12") {
            return RunGPUTests(RHIType::Direct3D12) ? 0 : 1;
        }
        if (mode == "vulkan") {
            return RunGPUTests(RHIType::Vulkan) ? 0 : 1;
        }
        std::cerr << "Unknown test mode: " << mode << "\n";
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << "\n";
        return 1;
    }
}
