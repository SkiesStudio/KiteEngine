#include <Kite/AssetSerializer.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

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

    using namespace Kite;

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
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
            case nri::Layout::UNDEFINED:
            default:                                    return RHIResourceLayout::Undefined;
        }
    }

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device,
                              RHI::RHITexture& tex,
                              RHI::RHIResourceLayout currentLayout,
                              std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid()) return false;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t rowAlign = std::max(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        const uint64_t bufSize = static_cast<uint64_t>(rowPitch) * h;

        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = bufSize;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "ReversedZReadback";
        if (!rb.Init(rbDesc)) return false;

        RHI::RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), currentLayout, RHI::RHIResourceLayout::CopySource);

        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{};
        dstLayout.rowPitch = rowPitch;
        dstLayout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        srcBytes + static_cast<size_t>(y) * rowPitch,
                        static_cast<size_t>(w) * 4u);
        }
        rb.Unmap();
        return true;
    }

    float ProjectViewZToNDC(const glm::mat4& projZO, float viewZ) {
        const glm::vec4 clip = projZO * glm::vec4(0.0f, 0.0f, viewZ, 1.0f);
        return clip.z / clip.w;
    }

    uint32_t FloatToOrderedBits(float f) {
        uint32_t u = 0u;
        std::memcpy(&u, &f, sizeof(float));
        if ((u & 0x80000000u) != 0u) return ~u;
        return u | 0x80000000u;
    }

    uint32_t FloatULPDiff(float a, float b) {
        const uint32_t oa = FloatToOrderedBits(a);
        const uint32_t ob = FloatToOrderedBits(b);
        return (oa >= ob) ? (oa - ob) : (ob - oa);
    }

    bool VerifyCPUMathContracts() {
        bool ok = true;

        float nearZ = -1.0f, farZ = -1.0f;
        DepthClipContract::GetDepthRange(RendererBackendType::ModernRHI_D3D12, nearZ, farZ);
        ok &= Check(nearZ == 1.0f && farZ == 0.0f,
                    "DepthClipContract::GetDepthRange(D3D12) must return (1.0, 0.0)");
        DepthClipContract::GetDepthRange(RendererBackendType::ModernRHI_Vulkan, nearZ, farZ);
        ok &= Check(nearZ == 1.0f && farZ == 0.0f,
                    "DepthClipContract::GetDepthRange(Vulkan) must return (1.0, 0.0)");
        ok &= Check(DepthClipContract::GetDefaultDepthCompareOp() == nri::CompareOp::GREATER,
                    "DepthClipContract::GetDefaultDepthCompareOp must be GREATER");

        PerspectiveCamera cam;
        cam.SetPerspective(60.0f, 1.0f, 0.1f, 16000.0f);
        const glm::mat4 proj = cam.GetProjectionMatrixZO();
        const float zNearNDC = ProjectViewZToNDC(proj, -0.1f);
        const float zFarNDC = ProjectViewZToNDC(proj, -16000.0f);
        ok &= Check(std::abs(zNearNDC - 1.0f) < 1e-5f && std::abs(zFarNDC - 0.0f) < 1e-5f,
                    "16km Reversed-Z camera must map near=-0.1 -> 1.0 and far=-16000 -> 0.0");

        const float d12kmA = ProjectViewZToNDC(proj, -12000.00f);
        const float d12kmB = ProjectViewZToNDC(proj, -12000.02f);
        const uint32_t ulps12km = FloatULPDiff(d12kmA, d12kmB);
        ok &= Check(d12kmA > d12kmB && ulps12km > 10u,
                    "2cm separation at 12km must stay strictly ordered with > 10 float32 ULPs (got ulps=" +
                    std::to_string(ulps12km) + ")");

        // Planar reflection oblique near plane contract under Reversed-Z
        glm::mat4 identityView(1.0f);
        // Horizontal floor mirror at y = 0, normal +Y (plane: 0*x + 1*y + 0*z + 0 = 0), camera looking from (0, 2, 5)
        identityView = glm::lookAtRH(glm::vec3(0.0f, 2.0f, 5.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        bool applied = false;
        const glm::mat4 obliqueZO = PlanarReflectionContract::BuildObliqueClipProjectionZO(
            proj, identityView, glm::vec4(0.0f, 1.0f, 0.0f, 0.0f), nullptr, &applied);
        ok &= Check(applied, "BuildObliqueClipProjectionZO must succeed on mirror plane in front of camera");

        // Point on mirror plane (0, 0, -10) must map to z_ndc = 1.0 (near plane)
        const glm::vec4 mirrorPtClip = obliqueZO * (identityView * glm::vec4(0.0f, 0.0f, -10.0f, 1.0f));
        const float mirrorPtNDC = mirrorPtClip.z / mirrorPtClip.w;
        ok &= Check(std::abs(mirrorPtNDC - 1.0f) < 1e-4f,
                    "Reversed-Z oblique projection must map mirror plane points to z_ndc = 1.0 (got " +
                    std::to_string(mirrorPtNDC) + ")");

        // Point behind mirror (0, -2, -10) must map to z_ndc > 1.0 (clipped by near plane)
        const glm::vec4 behindPtClip = obliqueZO * (identityView * glm::vec4(0.0f, -2.0f, -10.0f, 1.0f));
        const float behindPtNDC = behindPtClip.z / behindPtClip.w;
        ok &= Check(behindPtNDC > 1.0f,
                    "Reversed-Z oblique projection must clip points behind mirror to z_ndc > 1.0 (got " +
                    std::to_string(behindPtNDC) + ")");

        std::cout << "[CPU] Reversed-Z math & 12km ULP separation (" << ulps12km << " ULPs) verified.\n";
        return ok;
    }

    struct CookedQuadAsset {
        KiteMeshSource Source;
        StaticMeshLODChain LODChain;
        StaticMeshletData Meshlets;
        StaticClusterDAGData ClusterDAG;
        std::vector<uint8_t> CBVHBlob;
    };

    bool BuildTessellatedQuad(uint32_t gridN, CookedQuadAsset& outAsset) {
        KiteMeshSource src{};
        src.Name = "ReversedZQuad";
        const uint32_t stride = gridN + 1u;
        src.Vertices.resize(static_cast<size_t>(stride) * stride);
        src.Normals.resize(static_cast<size_t>(stride) * stride);
        src.UVs.resize(static_cast<size_t>(stride) * stride);
        for (uint32_t y = 0u; y <= gridN; ++y) {
            const float fy = static_cast<float>(y) / static_cast<float>(gridN);
            const float py = (fy - 0.5f) * 2.0f;
            for (uint32_t x = 0u; x <= gridN; ++x) {
                const float fx = static_cast<float>(x) / static_cast<float>(gridN);
                const float px = (fx - 0.5f) * 2.0f;
                const size_t idx = static_cast<size_t>(y) * stride + x;
                src.Vertices[idx] = { px, py, 0.0f };
                src.Normals[idx] = { 0.0f, 0.0f, 1.0f };
                src.UVs[idx] = { fx, fy };
            }
        }
        src.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6ull);
        for (uint32_t y = 0u; y < gridN; ++y) {
            for (uint32_t x = 0u; x < gridN; ++x) {
                const uint32_t i00 = y * stride + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + stride;
                const uint32_t i11 = i01 + 1u;
                // CCW winding facing +Z
                src.Indices.insert(src.Indices.end(), { i00, i10, i11, i00, i11, i01 });
            }
        }
        src.BoundingSize = { 2.0f, 2.0f, 0.002f };
        src.HalfExtent = { 1.0f, 1.0f, 0.001f };
        outAsset.Source = std::move(src);

        std::vector<uint8_t> dummyKitebin;
        if (!Check(AssetSerializer::SerializeKiteBinaryWithDerived(
                       outAsset.Source, dummyKitebin, SHA256Digest{},
                       StaticMeshLODProfile{}, true,
                       StaticMeshletProfile{}, true,
                       {}, &outAsset.LODChain, &outAsset.Meshlets,
                       StaticClusterDAGProfile{}, true, &outAsset.ClusterDAG),
                   "Failed cooking tessellated quad ClusterDAG")) {
            return false;
        }
        std::string err;
        return Check(StaticClusterDAGBuilder::PackGPUBVHBlob(outAsset.ClusterDAG, outAsset.CBVHBlob, &err, true),
                     "PackGPUBVHBlob failed: " + err);
    }

    bool RunBackendPrecision(RHI::RHIType backend, const CookedQuadAsset& quadAsset) {
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";

#ifdef KITE_SOURCE_DIR
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            (std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders").string());
#else
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory("Engine/Resources/Shaders");
#endif

        auto& device = RHI::RHIDevice::Get();
        RHI::RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping backend precision check.\n";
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
        } devGuard;

        bool ok = true;
        const uint64_t valStart = RHI::GetRHIValidationErrorCount();

        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            return false;
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev = nullptr;
            RHISceneRenderer* Ren = nullptr;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (Ren) Ren->Shutdown();
            }
        } renGuard{ &device, &renderer };

        std::vector<RHI::RHIRawMeshLODInput> lodInputs;
        for (const auto& lvl : quadAsset.LODChain.Levels) {
            RHI::RHIRawMeshLODInput raw{};
            raw.Positions = lvl.Positions;
            raw.Normals = lvl.Normals;
            raw.UVs = lvl.UVs;
            raw.Indices = lvl.Indices;
            raw.RelativeError = lvl.RelativeError;
            raw.ObjectSpaceError = lvl.ObjectSpaceError;
            lodInputs.push_back(std::move(raw));
        }
        auto quadMesh = RHI::RHIMesh::CreateFromRawWithLODs(lodInputs, glm::vec4(1.0f), "ReversedZQuad", 45.0f);
        if (!Check(quadMesh && quadMesh->IsValid(), std::string(tag) + ": RHIMesh::CreateFromRawWithLODs failed")) {
            return false;
        }
        auto quadView = quadMesh->CaptureView();

        AssetGeometryAdmissionRequest admReq{};
        admReq.AssetKey = 777001ull;
        admReq.AssetName = "ReversedZQuad";
        admReq.FallbackMeshView = quadView;
        admReq.OptionalMeshlets = &quadAsset.Meshlets;
        admReq.OptionalHierarchyData = quadAsset.CBVHBlob.data();
        admReq.OptionalHierarchyBytes = quadAsset.CBVHBlob.size();
        AssetAdmissionReport admRep{};
        const ArenaGeometryHandle quadHandle = renderer.GetGeometryArena()->AdmitAssetGeneration(admReq, nullptr, &admRep);
        ok &= Check(quadHandle.Valid && admRep.Status == GeometryAdmissionStatus::AdmittedFallbackAndMeshlets,
                    std::string(tag) + ": quad ClusterDAG admission failed: " + admRep.Reason);

        RHI::RHIMaterialDesc greenDesc{};
        greenDesc.Name = "FrontGreen";
        greenDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        greenDesc.BaseColor = { 0.02f, 0.90f, 0.02f, 1.0f };
        greenDesc.EmissiveColor = { 0.0f, 1.0f, 0.0f };
        greenDesc.EmissiveIntensity = 1.0f;
        greenDesc.Roughness = 0.85f;
        auto greenMat = std::make_shared<RHI::RHIMaterial>(greenDesc);

        RHI::RHIMaterialDesc redDesc{};
        redDesc.Name = "BackRed";
        redDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        redDesc.BaseColor = { 0.90f, 0.02f, 0.02f, 1.0f };
        redDesc.EmissiveColor = { 1.0f, 0.0f, 0.0f };
        redDesc.EmissiveIntensity = 1.0f;
        redDesc.Roughness = 0.85f;
        auto redMat = std::make_shared<RHI::RHIMaterial>(redDesc);

        constexpr uint32_t kW = 256u;
        constexpr uint32_t kH = 256u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "RevZCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "RevZDep")),
                   std::string(tag) + ": failed creating 256x256 render targets")) {
            return false;
        }

        PerspectiveCamera cam;
        cam.SetPerspective(60.0f, 1.0f, 0.1f, 16000.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                          glm::vec3(0.0f));

        struct CaseSpec {
            const char* Name;
            float DistanceM;
            float QuadHalfScaleM;
            bool BackFirst;
            GeometryVisibilityMode Route;
            float SWThresholdPx;
        };

        std::vector<CaseSpec> cases = {
            { "Forward_4km_FrontFirst",    4000.0f, 1800.0f, false, GeometryVisibilityMode::CPUForward, 0.0f },
            { "Forward_4km_BackFirst",     4000.0f, 1800.0f, true,  GeometryVisibilityMode::CPUForward, 0.0f },
            { "Forward_12km_FrontFirst",  12000.0f, 5200.0f, false, GeometryVisibilityMode::CPUForward, 0.0f },
            { "Forward_12km_BackFirst",   12000.0f, 5200.0f, true,  GeometryVisibilityMode::CPUForward, 0.0f },
            { "VisSW_12km_FrontFirst",    12000.0f, 5200.0f, false, GeometryVisibilityMode::VisibilityIndexed, 6.0f },
            { "VisSW_12km_BackFirst",     12000.0f, 5200.0f, true,  GeometryVisibilityMode::VisibilityIndexed, 6.0f },
        };
        if (device.GetCapabilities().SupportsMeshShaderInterface) {
            cases.push_back({ "VisMeshHW_12km_FrontFirst", 12000.0f, 5200.0f, false, GeometryVisibilityMode::VisibilityMeshShader, 0.0f });
            cases.push_back({ "VisMeshHW_12km_BackFirst",  12000.0f, 5200.0f, true,  GeometryVisibilityMode::VisibilityMeshShader, 0.0f });
        }

        for (const auto& c : cases) {
            RenderWorld world{};
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.2f, 0.4f, 0.9f));
            sun.Intensity = 1.0f;
            sun.AmbientIntensity = 0.25f;
            sun.CastsShadows = false;
            world.DirectionalLight = sun;

            auto addQuad = [&](uint32_t id, float zPos, const std::shared_ptr<RHI::RHIMaterial>& mat) {
                RenderMeshInstance inst{};
                inst.EntityID = id;
                inst.StableUUID = static_cast<uint64_t>(id);
                inst.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, zPos)),
                                                 glm::vec3(c.QuadHalfScaleM, c.QuadHalfScaleM, 1.0f));
                inst.PrevWorldTransform = inst.WorldTransform;
                inst.CastsShadows = false;

                RenderMeshRecord mRec{};
                mRec.NativeMesh = quadMesh;
                mRec.NativeView = quadView;

                RenderMaterialRecord mtRec{};
                mtRec.RHIMaterialAsset = mat;
                mtRec.MaterialUUID = (mat == greenMat) ? 1001ull : 1002ull;
                mtRec.PatternMode = 3;
                mtRec.AlbedoColor = mat->GetDesc().BaseColor;
                mtRec.Emission = mat->GetDesc().EmissiveIntensity;
                mtRec.Roughness = mat->GetDesc().Roughness;
                world.EmplaceMeshInstance(inst, mRec, mtRec);
            };

            const float zFront = -c.DistanceM;
            const float zBack  = -c.DistanceM - 0.02f; // 2 cm separation behind front quad
            if (c.BackFirst) {
                addQuad(1u, zBack, redMat);
                addQuad(2u, zFront, greenMat);
            } else {
                addQuad(1u, zFront, greenMat);
                addQuad(2u, zBack, redMat);
            }

            SceneRenderSettings settings{};
            settings.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
            settings.GeometryRouteMode = c.Route;
            settings.NaniteSWThresholdPx = c.SWThresholdPx;
            settings.EnableMeshLOD = true;
            settings.EnableBindlessMaterials = true;
            settings.EnableShadows = false;
            settings.EnableSkybox = false;
            settings.EnableGTAO = false;
            settings.EnableSSR = false;
            settings.EnableBloom = false;
            settings.EnableTAA = false;
            settings.EnableFXAA = false;
            settings.EnableToneMapping = false;

            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, true);
            device.WaitIdle();
            ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + " [" + c.Name + "]: render failed");
            if (c.Route != GeometryVisibilityMode::CPUForward) {
                const auto& rStats = renderer.GetLastReceiverSurfaceStats();
                ok &= Check(rStats.Valid && rStats.EligibleVisDrawCount >= 2u,
                            std::string(tag) + " [" + c.Name + "]: expected Nanite VisBuffer draws >= 2 (got " +
                            std::to_string(rStats.EligibleVisDrawCount) + ")");
            }

            std::vector<uint32_t> pixels;
            const auto lease = device.GetResources().AcquireNative(col.GetNative());
            const auto state = lease ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR) : std::nullopt;
            const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;
            ok &= Check(ReadbackRGBA8Texture(device, col, curLayout, pixels),
                        std::string(tag) + " [" + c.Name + "]: readback failed");

            if (pixels.size() == static_cast<size_t>(kW) * kH) {
                uint32_t greenPx = 0u;
                uint32_t redZFights = 0u;
                uint32_t otherInterior = 0u;
                for (uint32_t y = 80u; y < 176u; ++y) {
                    for (uint32_t x = 80u; x < 176u; ++x) {
                        const uint32_t rgba = pixels[static_cast<size_t>(y) * kW + x];
                        const uint8_t r = static_cast<uint8_t>(rgba & 0xFFu);
                        const uint8_t g = static_cast<uint8_t>((rgba >> 8u) & 0xFFu);
                        if (static_cast<int>(g) >= static_cast<int>(r) + 60 && g >= 140u) {
                            ++greenPx;
                        } else if (static_cast<int>(r) >= static_cast<int>(g) + 30) {
                            ++redZFights;
                        } else {
                            ++otherInterior;
                        }
                    }
                }
                constexpr uint32_t kTotalInterior = 96u * 96u;
                const uint32_t centerRGBA = pixels[static_cast<size_t>(kH / 2u) * kW + (kW / 2u)];
                const uint32_t cR = centerRGBA & 0xFFu;
                const uint32_t cG = (centerRGBA >> 8u) & 0xFFu;
                const uint32_t cB = (centerRGBA >> 16u) & 0xFFu;
                ok &= Check(redZFights == 0u && otherInterior == 0u && greenPx == kTotalInterior,
                            std::string(tag) + " [" + c.Name + "]: expected 100% front-green (" +
                            std::to_string(kTotalInterior) + "), got green=" + std::to_string(greenPx) +
                            ", redZFights=" + std::to_string(redZFights) +
                            ", other=" + std::to_string(otherInterior) +
                            ", centerRGB=(" + std::to_string(cR) + "," + std::to_string(cG) + "," + std::to_string(cB) + ")");
            }
        }

        // Standard-range shadow isolation sanity check (CSM + VSM on Reversed-Z main camera)
        {
            auto cube = RHI::RHIMesh::CreateCube(2.0f);
            auto floorMesh = RHI::RHIMesh::CreatePlane(20.0f, 20.0f, 1u, 1u);
            RHI::RHIMaterialDesc whiteDesc{};
            whiteDesc.Name = "ShadowFloor";
            whiteDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
            whiteDesc.BaseColor = { 0.85f, 0.85f, 0.85f, 1.0f };
            whiteDesc.Roughness = 0.8f;
            auto whiteMat = std::make_shared<RHI::RHIMaterial>(whiteDesc);

            RenderWorld shadowWorld{};
            RenderDirectionalLight shSun{};
            shSun.Direction = glm::normalize(glm::vec3(0.0f, 1.0f, 0.001f));
            shSun.Color = { 1.0f, 1.0f, 1.0f };
            shSun.Intensity = 4.0f;
            shSun.AmbientIntensity = 0.05f;
            shSun.CastsShadows = true;
            shSun.MaxShadowDistance = 60.0f;
            shadowWorld.DirectionalLight = shSun;

            {
                RenderMeshInstance floorInst{};
                floorInst.EntityID = 10u;
                floorInst.StableUUID = 10ull;
                floorInst.WorldTransform = glm::mat4(1.0f);
                floorInst.PrevWorldTransform = glm::mat4(1.0f);
                floorInst.CastsShadows = false;
                RenderMeshRecord mr{};
                mr.NativeMesh = floorMesh;
                mr.NativeView = floorMesh->CaptureView();
                RenderMaterialRecord mt{};
                mt.RHIMaterialAsset = whiteMat;
                mt.MaterialUUID = 2001ull;
                mt.PatternMode = 3;
                mt.AlbedoColor = { 0.85f, 0.85f, 0.85f, 1.0f };
                shadowWorld.EmplaceMeshInstance(floorInst, mr, mt);
            }
            {
                RenderMeshInstance casterInst{};
                casterInst.EntityID = 11u;
                casterInst.StableUUID = 11ull;
                casterInst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 3.0f, 0.0f));
                casterInst.PrevWorldTransform = casterInst.WorldTransform;
                casterInst.CastsShadows = true;
                RenderMeshRecord mr{};
                mr.NativeMesh = cube;
                mr.NativeView = cube->CaptureView();
                RenderMaterialRecord mt{};
                mt.RHIMaterialAsset = whiteMat;
                mt.MaterialUUID = 2001ull;
                mt.PatternMode = 3;
                mt.AlbedoColor = { 0.85f, 0.85f, 0.85f, 1.0f };
                shadowWorld.EmplaceMeshInstance(casterInst, mr, mt);
            }

            PerspectiveCamera shadowCam;
            shadowCam.SetPerspective(55.0f, 1.0f, 0.1f, 200.0f);
            shadowCam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 8.0f, 10.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                    glm::vec3(0.0f, 8.0f, 10.0f));

            SceneRenderSettings shSettings{};
            shSettings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            shSettings.EnableShadows = true;
            shSettings.EnableVirtualShadowMaps = true;
            shSettings.VSMDirectionalClipmapCount = 2u;
            shSettings.EnableSkybox = false;
            shSettings.EnableToneMapping = false;

            renderer.RenderWorldView(shadowWorld, shadowCam, &col, &dep, shSettings, nullptr, {}, true);
            device.WaitIdle();
            ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": shadow isolation frame failed");

            std::vector<uint32_t> shPixels;
            const auto lease = device.GetResources().AcquireNative(col.GetNative());
            const auto state = lease ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR) : std::nullopt;
            const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;
            ok &= Check(ReadbackRGBA8Texture(device, col, curLayout, shPixels),
                        std::string(tag) + ": shadow readback failed");

            if (shPixels.size() == static_cast<size_t>(kW) * kH) {
                uint8_t minLuma = 255u;
                uint8_t maxLuma = 0u;
                for (uint32_t y = kH / 2u; y < kH - 16u; ++y) {
                    for (uint32_t x = 16u; x < kW - 16u; ++x) {
                        const uint32_t rgba = shPixels[static_cast<size_t>(y) * kW + x];
                        const uint8_t luma = static_cast<uint8_t>((rgba >> 8u) & 0xFFu);
                        minLuma = std::min(minLuma, luma);
                        maxLuma = std::max(maxLuma, luma);
                    }
                }
                ok &= Check(maxLuma >= minLuma + 40u,
                            std::string(tag) + ": shadow map must darken shadowed floor vs lit floor (min=" +
                            std::to_string(minLuma) + ", max=" + std::to_string(maxLuma) + ")");
            }
        }

        const uint64_t valEnd = RHI::GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": validation errors detected (" + std::to_string(valEnd - valStart) + ")");
        if (ok) {
            std::cout << "[PASS] " << tag << ": 4km & 12km (2cm separation) 0 Z-fighting across Forward/SW/HW + crisp VSM/CSM shadow isolation.\n";
        }
        return ok;
    }

} // namespace

int main() {
    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    if (!VerifyCPUMathContracts()) {
        std::cerr << "KiteReversedZPrecisionTests FAILED (CPU)\n";
        subsystems.ShutdownAll();
        return 1;
    }

    CookedQuadAsset quadAsset{};
    if (!BuildTessellatedQuad(64u, quadAsset)) {
        std::cerr << "KiteReversedZPrecisionTests FAILED (Asset Cook)\n";
        subsystems.ShutdownAll();
        return 1;
    }

    bool ok = true;
    ok &= RunBackendPrecision(RHI::RHIType::Direct3D12, quadAsset);
    ok &= RunBackendPrecision(RHI::RHIType::Vulkan, quadAsset);

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteReversedZPrecisionTests FAILED\n";
        return 1;
    }
    std::cout << "KiteReversedZPrecisionTests PASSED\n";
    return 0;
}
