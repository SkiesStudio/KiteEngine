#include <Kite/AssetSerializer.hpp>
#include <Kite/CameraComponents.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/Components.hpp>
#include <Kite/DecalComponents.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GPUClusterDAGSelector.hpp>
#include <Kite/GPUInstanceData.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VSMPageCache.hpp>
#include <Kite/VirtualGeometryPage.hpp>
#include <Kite/VirtualGeometryStreamer.hpp>
#include <Kite/VirtualGeometryStreamingData.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/VisBufferBinningData.hpp>
#include <Kite/VisibilityBufferData.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHITransform.hpp>
#include "Test_MinimalRenderSettings.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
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

    struct ScopedJobSystemGuard {
        bool ShutdownOnExit = false;
        ~ScopedJobSystemGuard() {
            if (ShutdownOnExit && JobSystem::IsInitialized()) {
                JobSystem::Shutdown();
            }
        }
    };

    struct CookedTestAsset {
        KiteMeshSource Source;
        StaticMeshLODChain LODChain;
        StaticMeshletData Meshlets;
        StaticClusterDAGData ClusterDAG;
        VirtualGeometryPageData VPAG;
        std::vector<uint8_t> CBVHBlob;
        std::filesystem::path KitebinPath;
    };

    KiteMeshSource MakeGridSource(uint32_t gridN, float extentM, float waveAmp, bool xyPlane, const char* name) {
        KiteMeshSource src{};
        src.Name = name;
        const uint32_t stride = gridN + 1u;
        src.Vertices.resize(static_cast<size_t>(stride) * stride);
        src.Normals.resize(static_cast<size_t>(stride) * stride);
        src.UVs.resize(static_cast<size_t>(stride) * stride);
        for (uint32_t j = 0u; j <= gridN; ++j) {
            const float v = static_cast<float>(j) / static_cast<float>(gridN);
            const float p1 = (v - 0.5f) * extentM;
            for (uint32_t i = 0u; i <= gridN; ++i) {
                const float u = static_cast<float>(i) / static_cast<float>(gridN);
                const float p0 = (u - 0.5f) * extentM;
                const size_t idx = static_cast<size_t>(j) * stride + i;
                if (xyPlane) {
                    src.Vertices[idx] = { p0, p1, 0.0f };
                    src.Normals[idx] = { 0.0f, 0.0f, 1.0f };
                    src.UVs[idx] = { u, v };
                } else {
                    const float wy = waveAmp * std::sin(p0 * 0.9f) * std::cos(p1 * 0.9f);
                    const float dYdx = waveAmp * 0.9f * std::cos(p0 * 0.9f) * std::cos(p1 * 0.9f);
                    const float dYdz = -waveAmp * 0.9f * std::sin(p0 * 0.9f) * std::sin(p1 * 0.9f);
                    src.Vertices[idx] = { p0, wy, p1 };
                    src.Normals[idx] = glm::normalize(glm::vec3(-dYdx, 1.0f, -dYdz));
                    src.UVs[idx] = { u * 4.0f, v * 4.0f };
                }
            }
        }
        src.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6ull);
        for (uint32_t j = 0u; j < gridN; ++j) {
            for (uint32_t i = 0u; i < gridN; ++i) {
                const uint32_t i00 = j * stride + i, i10 = i00 + 1u, i01 = i00 + stride, i11 = i01 + 1u;
                if (xyPlane) src.Indices.insert(src.Indices.end(), { i00, i10, i11, i00, i11, i01 });
                else src.Indices.insert(src.Indices.end(), { i00, i01, i10, i10, i01, i11 });
            }
        }
        src.BoundingSize = xyPlane ? glm::vec3(extentM, extentM, 0.02f) : glm::vec3(extentM, std::max(waveAmp * 2.0f, 0.1f), extentM);
        src.HalfExtent = src.BoundingSize * 0.5f;
        return src;
    }

    bool CookAssetWithOptionalVPAG(KiteMeshSource src, bool generateVPAG, const std::filesystem::path& outPath, CookedTestAsset& outAsset) {
        outAsset.Source = std::move(src);
        VirtualGeometryPageProfile smallProf{};
        smallProf.AllowSmallTestPageBudget = true; smallProf.TargetPageBytes = 16u * 1024u;
        smallProf.MaxPageBytes = 32u * 1024u; smallProf.CompressStreamingPages = true;

        std::vector<uint8_t> kitebinBytes;
        if (!Check(AssetSerializer::SerializeKiteBinaryWithDerived(
                       outAsset.Source, kitebinBytes, SHA256Digest{},
                       StaticMeshLODProfile{}, true, StaticMeshletProfile{}, true,
                       {}, &outAsset.LODChain, &outAsset.Meshlets,
                       StaticClusterDAGProfile{}, true, &outAsset.ClusterDAG,
                       smallProf, generateVPAG, generateVPAG ? &outAsset.VPAG : nullptr),
                   "SerializeKiteBinaryWithDerived failed for " + outAsset.Source.Name)) return false;
        std::string err;
        if (!Check(StaticClusterDAGBuilder::PackGPUBVHBlob(outAsset.ClusterDAG, outAsset.CBVHBlob, &err, true),
                   "PackGPUBVHBlob failed: " + err)) return false;
        if (!outPath.empty()) {
            std::filesystem::create_directories(outPath.parent_path());
            std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
            if (!Check(ofs.is_open(), "Failed opening output kitebin path: " + outPath.string())) return false;
            ofs.write(reinterpret_cast<const char*>(kitebinBytes.data()), static_cast<std::streamsize>(kitebinBytes.size()));
            ofs.flush();
            outAsset.KitebinPath = outPath;
        }
        return true;
    }

    std::shared_ptr<RHI::RHIMesh> UploadRHIMeshAndAdmitCBVH(RHISceneRenderer& renderer, const CookedTestAsset& cooked,
                                                             uint64_t assetKey, const std::string& debugName, bool& outAdmitted) {
        std::vector<RHI::RHIRawMeshLODInput> lodInputs;
        for (const auto& lvl : cooked.LODChain.Levels) {
            RHI::RHIRawMeshLODInput raw{};
            raw.Positions = lvl.Positions; raw.Normals = lvl.Normals; raw.UVs = lvl.UVs;
            raw.Indices = lvl.Indices; raw.RelativeError = lvl.RelativeError; raw.ObjectSpaceError = lvl.ObjectSpaceError;
            lodInputs.push_back(std::move(raw));
        }
        auto mesh = RHI::RHIMesh::CreateFromRawWithLODs(lodInputs, glm::vec4(1.0f), debugName, 45.0f);
        if (!mesh || !mesh->IsValid()) { outAdmitted = false; return nullptr; }
        AssetGeometryAdmissionRequest admReq{};
        admReq.AssetKey = assetKey; admReq.AssetName = debugName;
        admReq.FallbackMeshView = mesh->CaptureView(); admReq.OptionalMeshlets = &cooked.Meshlets;
        admReq.OptionalHierarchyData = cooked.CBVHBlob.data(); admReq.OptionalHierarchyBytes = cooked.CBVHBlob.size();
        AssetAdmissionReport admRep{};
        const ArenaGeometryHandle h = renderer.GetGeometryArena()->AdmitAssetGeneration(admReq, nullptr, &admRep);
        outAdmitted = h.Valid && (admRep.Status == GeometryAdmissionStatus::AdmittedFallbackAndMeshlets);
        return mesh;
    }

    RHI::RHIResourceLayout FromNRILayout(nri::Layout l) {
        using RHI::RHIResourceLayout;
        switch (l) {
            case nri::Layout::COLOR_ATTACHMENT: return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY: return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE: return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE: return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE: return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION: return RHIResourceLayout::CopyDest;
            case nri::Layout::PRESENT: return RHIResourceLayout::Present;
            default: return RHIResourceLayout::Undefined;
        }
    }

    bool ReadbackRGBA8Texture(RHI::RHIDevice& device, RHI::RHITexture& tex, std::vector<uint32_t>& outPixels) {
        if (!tex.IsValid()) return false;
        const auto lease = device.GetResources().AcquireNative(tex.GetNative());
        const auto state = lease ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR) : std::nullopt;
        const auto curLayout = state.has_value() ? FromNRILayout(state->layout) : RHI::RHIResourceLayout::ShaderResource;
        const auto restoreLayout = (curLayout == RHI::RHIResourceLayout::Undefined)
            ? RHI::RHIResourceLayout::ShaderResource : curLayout;
        const uint32_t w = tex.GetWidth(), h = tex.GetHeight();
        const uint32_t rowAlign = std::max(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rowPitch = ((w * 4u) + rowAlign - 1u) & ~(rowAlign - 1u);
        RHI::RHIBuffer rb;
        RHI::RHIBufferDesc rbDesc{};
        rbDesc.Size = static_cast<uint64_t>(rowPitch) * h;
        rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M44Readback";
        RHI::RHICommandBuffer cmd;
        if (!rb.Init(rbDesc) || !cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease()); cmd.KeepAlive(rb.AcquireLease());
        cmd.TransitionTexture(tex.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);
        nri::TextureRegionDesc region{}; region.width = static_cast<nri::Dim_t>(w); region.height = static_cast<nri::Dim_t>(h); region.depth = 1u;
        nri::TextureDataLayoutDesc dstLayout{}; dstLayout.rowPitch = rowPitch; dstLayout.slicePitch = static_cast<uint64_t>(rowPitch) * h;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dstLayout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, restoreLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
        const void* mapped = rb.Map();
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        const auto* srcBytes = static_cast<const uint8_t*>(mapped);
        for (uint32_t y = 0u; y < h; ++y) std::memcpy(outPixels.data() + static_cast<size_t>(y) * w, srcBytes + static_cast<size_t>(y) * rowPitch, static_cast<size_t>(w) * 4u);
        rb.Unmap();
        return true;
    }

    double ComputeImagePSNR(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double sumSq = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            for (int c = 0; c < 3; ++c) {
                const double d = static_cast<double>((a[i] >> (c * 8)) & 0xFFu) - static_cast<double>((b[i] >> (c * 8)) & 0xFFu);
                sumSq += d * d;
            }
        }
        const double mse = sumSq / static_cast<double>(a.size() * 3ull);
        return (mse <= 1e-12) ? 99.0 : (10.0 * std::log10((255.0 * 255.0) / mse));
    }

    void PackMatrixColumns(const glm::mat4& m, glm::vec4& c0, glm::vec4& c1, glm::vec4& c2, glm::vec4& c3) {
        c0 = m[0]; c1 = m[1]; c2 = m[2]; c3 = m[3];
    }

    // -------------------------------------------------------------------------
    // CPU Tests
    // -------------------------------------------------------------------------
    bool TestBudgetAndLayoutContracts() {
        bool ok = true;
        ok &= Check(sizeof(RHI::RHISceneConstants) == 512u, "RHISceneConstants must be 512 bytes");
        ok &= Check(ConstantBufferContract::FrameConstantsSize == 512u, "FrameConstantsSize must be 512 bytes");
        ok &= Check(sizeof(GPUInstanceData) == 256u, "GPUInstanceData must be 256 bytes");
        ok &= Check(sizeof(VisResolveConstants) == 448u, "VisResolveConstants must be 448 bytes");
        ok &= Check(kVisBufferMaxDrawRecords >= 524288u, "kVisBufferMaxDrawRecords must be >= 524288");
        ok &= Check(kClusterDAGMaxQueueNodes >= 1048576u, "kClusterDAGMaxQueueNodes must be >= 1048576");
        ok &= Check(kClusterDAGMaxInstances >= 131072u, "kClusterDAGMaxInstances must be >= 131072");
        ok &= Check(kVGDefaultPoolBudgetBytes == 256ull * 1024ull * 1024ull,
                    "kVGDefaultPoolBudgetBytes must default to 256 MB");

        SceneRenderSettings defSettings{};
        ok &= Check(defSettings.VirtualGeometryPoolBudgetMB == 256u && defSettings.EnableVirtualGeometryStreaming,
                    "SceneRenderSettings must enable 256 MB VPAG streaming by default");
        ok &= Check(LWCContract::kLWCTileSizeMeters == 1024.0, "LWC tile size must be 1024 m");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: Budget and LWC layout contracts\n";
        return ok;
    }

    bool TestCameraRelativeLWCMathAndExtraction() {
        bool ok = true;

        // 1. Tile snapping & decomposition
        ok &= Check(LWCContract::SnapViewOriginToTile(glm::dvec3(250.0, 10.0, -300.0)) == glm::dvec3(0.0),
                    "Positions inside +/-512m must snap to (0,0,0)");
        const glm::dvec3 originPos = LWCContract::SnapViewOriginToTile(glm::dvec3(100000.0, 0.0, 100000.0));
        const glm::dvec3 originNeg = LWCContract::SnapViewOriginToTile(glm::dvec3(-100000.0, 512.0, -100000.0));
        ok &= Check(std::abs(originPos.x - 100352.0) < 1e-9 && std::abs(originPos.z - 100352.0) < 1e-9,
                    "SnapViewOriginToTile(+100km) expected 100352.0");
        ok &= Check(std::abs(originNeg.x + 100352.0) < 1e-9 && std::abs(originNeg.z + 100352.0) < 1e-9,
                    "SnapViewOriginToTile(-100km) expected -100352.0");

        const glm::dvec3 exactOrigin(100352.25, 1024.5, -99328.75);
        glm::vec4 tile{}, frac{};
        LWCContract::DecomposeViewOrigin(exactOrigin, true, tile, frac);
        const glm::dvec3 recon = glm::dvec3(tile.x, tile.y, tile.z) * static_cast<double>(tile.w) +
                                 glm::dvec3(frac.x, frac.y, frac.z);
        ok &= Check(glm::length(recon - exactOrigin) < 1e-4 && frac.w == 1.0f,
                    "DecomposeViewOrigin must reconstruct exact origin");

        // 2. PerspectiveCamera double precision + MakeRelativeToOrigin
        PerspectiveCamera camD;
        camD.SetPerspective(60.0f, 16.0f / 9.0f, 0.1f, 2000.0f);
        const glm::dvec3 exactCamPos(100000.123456, 4.5, 100000.654321);
        camD.SetPositionD(exactCamPos);
        ok &= Check(glm::length(camD.GetWorldPositionD() - exactCamPos) < 1e-9,
                    "PerspectiveCamera::GetWorldPositionD must preserve double precision");
        const PerspectiveCamera relCam = camD.MakeRelativeToOrigin(originPos);
        const glm::dvec3 expectedRelCam = exactCamPos - originPos;
        ok &= Check(glm::length(glm::dvec3(relCam.GetPosition()) - expectedRelCam) < 1e-4,
                    "MakeRelativeToOrigin must preserve sub-millimeter camera position at 100km");

        // 3. Scene extraction at +100km
        Scene scene;
        auto camEnt = scene.CreateEntity("Cam100km");
        camEnt.GetComponent<TransformComponent>().SetTranslationD(exactCamPos);
        auto& cc = camEnt.AddComponent<CameraComponent>();
        cc.Primary = true;

        const glm::dvec3 meshPosD(100012.345, 2.5, 99988.125);
        auto meshEnt = scene.CreateEntity("Mesh100km");
        meshEnt.GetComponent<TransformComponent>().SetTranslationD(meshPosD);
        MeshInstance3D mc{};
        mc.AssetPath = "builtin:cube";
        mc.PatternMode = 0;
        meshEnt.AddComponent<MeshInstance3D>(mc);

        const glm::dvec3 ptPosD(99995.25, 6.0, 100008.75);
        auto ptEnt = scene.CreateEntity("PtLight100km");
        ptEnt.GetComponent<TransformComponent>().SetTranslationD(ptPosD);
        ptEnt.AddComponent<PointLightComponent>();

        const glm::dvec3 spotPosD(100004.5, 8.0, 99994.25);
        auto spotEnt = scene.CreateEntity("SpotLight100km");
        spotEnt.GetComponent<TransformComponent>().SetTranslationD(spotPosD);
        spotEnt.AddComponent<SpotLightComponent>();

        const glm::dvec3 decalPosD(100001.75, 4.0, 99990.25);
        auto decalEnt = scene.CreateEntity("Decal100km");
        decalEnt.GetComponent<TransformComponent>().SetTranslationD(decalPosD);
        auto& decalComp = decalEnt.AddComponent<DecalVolumeComponent>();
        decalComp.BoxExtents = { 4.0f, 4.0f, 4.0f };

        RenderWorld extracted = ExtractRenderWorld(scene);
        ok &= Check(extracted.HasViewOrigin && extracted.ViewOriginD == originPos,
                    "ExtractRenderWorld must select snapped 100km ViewOriginD");
        ok &= Check(glm::length(glm::dvec3(extracted.Camera.Position) - (exactCamPos - originPos)) < 1e-3,
                    "Extracted camera position must be camera-relative at 100km");
        ok &= Check(extracted.Meshes.size() == 1u &&
                    glm::length(glm::dvec3(glm::vec3(extracted.Meshes[0].WorldTransform[3])) - (meshPosD - originPos)) < 1e-3,
                    "Extracted mesh WorldTransform must stay camera-relative with <1mm error at 100km");
        ok &= Check(extracted.PointLights.size() == 1u &&
                    glm::length(glm::dvec3(extracted.PointLights[0].Position) - (ptPosD - originPos)) < 1e-3,
                    "Extracted PointLight position must stay camera-relative");
        ok &= Check(extracted.SpotLights.size() == 1u &&
                    glm::length(glm::dvec3(extracted.SpotLights[0].Position) - (spotPosD - originPos)) < 1e-3,
                    "Extracted SpotLight position must stay camera-relative");
        ok &= Check(extracted.Decals.size() == 1u &&
                    glm::length(glm::dvec3(glm::vec3(extracted.Decals[0].WorldTransform[3])) - (decalPosD - originPos)) < 1e-3,
                    "Extracted Decal position must stay camera-relative");

        // 4. VSM clipmap toroidal invariance & VSMPageCache rebasing across 1024m origin jump
        const glm::dvec3 camBoundaryPos(99840.5, 10.0, 99840.5);
        const glm::dvec3 originA(99328.0, 0.0, 99328.0);
        const glm::dvec3 originB(100352.0, 0.0, 100352.0);
        const glm::vec3 sunDir = glm::normalize(glm::vec3(0.45f, 1.0f, 0.35f));

        VSMClipmapPrevState prevClip{};
        const auto clipA = ComputeToroidalClipmapLevel(camBoundaryPos, sunDir, 0u, 32.0f, 128.0f, prevClip, originA);
        prevClip.OriginPages = clipA.OriginPages;
        prevClip.ToroidalOffset = clipA.NewToroidalOffset;
        prevClip.OriginDepthPage = clipA.OriginDepthPage;
        prevClip.LightDirection = sunDir;
        prevClip.Valid = true;
        const auto clipB = ComputeToroidalClipmapLevel(camBoundaryPos, sunDir, 0u, 32.0f, 128.0f, prevClip, originB);
        ok &= Check(!clipB.FullInvalidation &&
                    clipA.OriginPages == clipB.OriginPages &&
                    clipA.NewToroidalOffset == clipB.NewToroidalOffset,
                    "ComputeToroidalClipmapLevel must remain invariant across a 1024m ViewOrigin jump");

        const glm::dvec3 testPtW(99842.0, 2.0, 99839.0);
        const glm::vec4 ndcA = clipA.ViewDesc.LightViewProjection * glm::vec4(glm::vec3(testPtW - originA), 1.0f);
        const glm::vec4 ndcB = clipB.ViewDesc.LightViewProjection * glm::vec4(glm::vec3(testPtW - originB), 1.0f);
        ok &= Check(glm::length((glm::vec3(ndcA) / ndcA.w) - (glm::vec3(ndcB) / ndcB.w)) < 1e-4f,
                    "VSM LightViewProjection must project stationary 100km point identically across ViewOrigin jump");

        VSMPageCache pageCache;
        std::vector<uint32_t> pageTable(64u * 64u, 0u);
        RenderWorld wA{}, wB{};
        wA.ViewOriginD = originA; wA.HasViewOrigin = true;
        wB.ViewOriginD = originB; wB.HasViewOrigin = true;
        RenderMeshInstance mi{};
        mi.EntityID = 42u; mi.StableUUID = 42ull; mi.CastsShadows = true;
        mi.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(meshPosD - originA));
        mi.PrevWorldTransform = mi.WorldTransform;
        RenderMeshRecord mr{}; mr.MeshSourceUUID = 101ull;
        RenderMaterialRecord mt{};
        wA.EmplaceMeshInstance(mi, mr, mt);
        mi.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(meshPosD - originB));
        mi.PrevWorldTransform = mi.WorldTransform;
        wB.EmplaceMeshInstance(mi, mr, mt);

        std::array<VSMViewDesc, 1> viewsA = { clipA.ViewDesc };
        std::array<VSMViewDesc, 1> viewsB = { clipB.ViewDesc };
        (void)pageCache.DiffAndInvalidate(wA, viewsA, pageTable);
        for (uint32_t& entry : pageTable) entry = kVSMPageFlagMapped | kVSMPageFlagValid | 1u;
        const auto jumpSummary = pageCache.DiffAndInvalidate(wB, viewsB, pageTable);
        ok &= Check(jumpSummary.MovedOrResizedCasters == 0u &&
                    jumpSummary.LightViewInvalidations == 0u &&
                    jumpSummary.InvalidatedPages == 0u,
                    "VSMPageCache must emit 0 spurious invalidations on a ViewOrigin jump");

        // 5. RebaseViewProjectionForOriginShift & RebaseModelForOriginShift
        PerspectiveCamera camA = camD.MakeRelativeToOrigin(originA);
        PerspectiveCamera camB = camD.MakeRelativeToOrigin(originB);
        const glm::mat4 rebasedVP = LWCContract::RebaseViewProjectionForOriginShift(
            camA.GetViewProjectionMatrixZO(), originA, originB);
        const glm::vec4 clipOrig = camA.GetViewProjectionMatrixZO() * glm::vec4(glm::vec3(testPtW - originA), 1.0f);
        const glm::vec4 clipReb = rebasedVP * glm::vec4(glm::vec3(testPtW - originB), 1.0f);
        const glm::vec4 clipDirect = camB.GetViewProjectionMatrixZO() * glm::vec4(glm::vec3(testPtW - originB), 1.0f);
        ok &= Check(glm::length((glm::vec3(clipOrig) / clipOrig.w) - (glm::vec3(clipReb) / clipReb.w)) < 1e-4f &&
                    glm::length((glm::vec3(clipReb) / clipReb.w) - (glm::vec3(clipDirect) / clipDirect.w)) < 1e-4f,
                    "RebaseViewProjectionForOriginShift must preserve clip coordinates across 1024m origin jump");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: LWC math, extraction, VSM toroidal invariance, and rebasing\n";
        return ok;
    }

    bool TestStreamingPageBuildAndCodecDeterminism(const std::filesystem::path& workDir, CookedTestAsset& outSharedAsset) {
        bool ok = true;
        const KiteMeshSource src = MakeGridSource(64u, 12.0f, 0.55f, false, "M44VPAGWave8k");
        ok &= CookAssetWithOptionalVPAG(src, true, workDir / "m44_live_vpag.kitebin", outSharedAsset);
        if (!ok) return false;

        const auto& dir = outSharedAsset.VPAG.Directory;
        ok &= Check(dir.RootPageCount == 1u && dir.StreamingPageCount >= 4u,
                    "VPAG build must emit 1 root page + >=4 streaming pages (got " +
                    std::to_string(dir.StreamingPageCount) + ")");

        std::vector<uint8_t> serialized;
        std::string err;
        ok &= Check(VirtualGeometryPageBuilder::SerializeVPAGSection(outSharedAsset.VPAG, serialized, &err),
                    "SerializeVPAGSection failed: " + err);
        VirtualGeometryPageData roundTrip{};
        ok &= Check(VirtualGeometryPageBuilder::DeserializeVPAGSection(serialized, roundTrip, &err) &&
                    roundTrip == outSharedAsset.VPAG,
                    "VPAG section round-trip must be bit-identical");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: VPAG multi-page build and deterministic codec ("
                  << dir.PageCount() << " pages)\n";
        return ok;
    }

    // -------------------------------------------------------------------------
    // GPU Subtests (D3D12 + Vulkan)
    // -------------------------------------------------------------------------
    std::shared_ptr<RHI::RHIMaterial> MakeSolidMat(const char* name, glm::vec4 base, glm::vec3 emissive = glm::vec3(0.0f), float emissiveIntensity = 0.0f) {
        RHI::RHIMaterialDesc d{};
        d.Name = name; d.ShadingModel = RHI::RHIShadingModel::SolidColor;
        d.BaseColor = base; d.EmissiveColor = emissive; d.EmissiveIntensity = emissiveIntensity; d.Roughness = 0.55f;
        return std::make_shared<RHI::RHIMaterial>(d);
    }

    bool MakeColorDepthTargets(uint32_t w, uint32_t h, const char* prefix, RHI::RHITexture& col, RHI::RHITexture& dep) {
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(w, h, RHI::RHITextureFormat::RGBA8_UNORM, std::string(prefix) + "Col");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        return col.Init(colDesc) && dep.Init(RHI::RHITextureDesc::DepthStencil2D(w, h, RHI::RHITextureFormat::D32_FLOAT, std::string(prefix) + "Dep"));
    }

    struct ScopedSceneRenderer {
        RHI::RHIDevice* Dev = nullptr;
        RHISceneRenderer Ren;
        ~ScopedSceneRenderer() { if (Dev) Dev->WaitIdle(); Ren.Shutdown(); }
    };

    bool TestLiveVPAGStreamingEndToEnd(RHI::RHIDevice& device, const char* tag, const CookedTestAsset& vpagAsset) {
        bool ok = true;
        ScopedSceneRenderer scoped{ &device };
        if (!Check(scoped.Ren.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) return false;
        auto& renderer = scoped.Ren;

        bool admitted = false;
        auto rhiMesh = UploadRHIMeshAndAdmitCBVH(renderer, vpagAsset, 440101ull, "M44LiveVPAGMesh", admitted);
        ok &= Check(rhiMesh && admitted, std::string(tag) + ": failed admitting VPAG CBVH mesh");
        if (!ok) return false;

        auto mat = MakeSolidMat("M44VPAGMat", { 0.45f, 0.72f, 0.90f, 1.0f });
        constexpr uint32_t kW = 320u, kH = 240u;
        RHI::RHITexture col, dep;
        if (!Check(MakeColorDepthTargets(kW, kH, "M44VPAG", col, dep), std::string(tag) + ": VPAG targets Init failed")) return false;

        RenderWorld world{};
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.4f, 0.85f, 0.45f)); sun.Intensity = 3.0f; sun.AmbientIntensity = 0.25f; sun.CastsShadows = true;
        world.DirectionalLight = sun;

        RenderMeshInstance inst{};
        inst.EntityID = 101u; inst.StableUUID = 101ull; inst.CastsShadows = true;
        RenderMeshRecord mRec{};
        mRec.NativeMesh = rhiMesh; mRec.NativeView = rhiMesh->CaptureView();
        mRec.MeshSourceUUID = 440101ull; mRec.StreamingKitebinPath = vpagAsset.KitebinPath.string();
        RenderMaterialRecord mtRec{};
        mtRec.RHIMaterialAsset = mat; mtRec.MaterialUUID = 440201ull; mtRec.PatternMode = 3;
        mtRec.AlbedoColor = mat->GetDesc().BaseColor; mtRec.Roughness = 0.55f;
        world.EmplaceMeshInstance(inst, mRec, mtRec);

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 300.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 3.0f, 7.5f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(0.0f, 3.0f, 7.5f));

        SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = device.GetCapabilities().SupportsMeshShaderInterface
            ? GeometryVisibilityMode::VisibilityMeshShader : GeometryVisibilityMode::VisibilityIndexed;
        settings.NaniteSWThresholdPx = 4.0f; settings.EnableBindlessMaterials = true;
        settings.EnableVirtualGeometryStreaming = true; settings.VirtualGeometryPoolBudgetMB = 64u;
        settings.VirtualGeometryMaxPageUploadsPerFrame = 8u; settings.EnableShadows = true; settings.EnableVirtualShadowMaps = true;

        auto countLitPixels = [&]() -> uint32_t {
            std::vector<uint32_t> pxBuf;
            if (!ReadbackRGBA8Texture(device, col, pxBuf)) return 0u;
            uint32_t lit = 0u;
            for (uint32_t px : pxBuf) {
                if (((px & 0xFFu) + ((px >> 8u) & 0xFFu) + ((px >> 16u) & 0xFFu)) > 15u) ++lit;
            }
            return lit;
        };

        RenderNaniteDiagnostic lastNT{};
        bool observedStreamingPages = false;
        for (uint32_t f = 0u; f < 24u; ++f) {
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, f == 0u);
            device.WaitIdle();
            ok &= Check(renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": VPAG RenderWorldView failed at frame " + std::to_string(f));
            lastNT = renderer.GetDiagnostics().GetFrame().NaniteTelemetry;
            if (lastNT.ResidentPages > 1u && lastNT.TotalPagesUploaded > 0ull) {
                observedStreamingPages = true;
                if (f >= 6u) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

        ok &= Check(lastNT.StreamingActive && lastNT.RegisteredStreamingAssets >= 1u,
                    std::string(tag) + ": live Nanite telemetry must report StreamingActive and >= 1 asset");
        ok &= Check(lastNT.PagePoolBudgetBytes == 64ull * 1024ull * 1024ull,
                    std::string(tag) + ": live VPAG PagePoolBudgetBytes mismatch");
        ok &= Check(lastNT.TotalPagesRequested > 0ull && observedStreamingPages,
                    std::string(tag) + ": live GPU page requests/uploads did not activate streaming pages (req=" +
                    std::to_string(lastNT.TotalPagesRequested) + ", up=" + std::to_string(lastNT.TotalPagesUploaded) +
                    ", res=" + std::to_string(lastNT.ResidentPages) + ")");

        const uint32_t litPixels = countLitPixels();
        ok &= Check(litPixels > 100u, std::string(tag) + ": expected > 100 lit VPAG pixels (got " + std::to_string(litPixels) + ")");
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << tag << ": Live VPAG streaming E2E (req="
                  << lastNT.TotalPagesRequested << ", up=" << lastNT.TotalPagesUploaded
                  << ", res=" << lastNT.ResidentPages << ", lit=" << litPixels << ")\n";
        return ok;
    }

    bool TestLargeClusterSelectionAndSWRasterEarlyZ(RHI::RHIDevice& device,
                                                   const char* tag,
                                                   const CookedTestAsset& waveAsset) {
        bool ok = true;

        // Part A: > 65,536 clusters via GPUClusterDAGSelector
        {
            UnifiedGeometryArena arena;
            UnifiedGeometryArenaDesc arenaDesc{};
            arenaDesc.InitialCapacityBytes = 8ull * 1024ull * 1024ull;
            arenaDesc.MaxCapacityBytes = 16ull * 1024ull * 1024ull;
            arenaDesc.DebugName = "M44ScaleArena";
            if (!Check(arena.Init(arenaDesc) && arena.GetBuffer() != nullptr,
                       std::string(tag) + ": UnifiedGeometryArena::Init failed")) {
                return false;
            }
            uint64_t offCbvh = 0ull;
            if (!Check(arena.SuballocateAndUploadRaw(waveAsset.CBVHBlob.data(), waveAsset.CBVHBlob.size(), offCbvh),
                       std::string(tag) + ": failed uploading CBVH blob")) {
                return false;
            }

            GPUClusterDAGSelector selector;
            GPUClusterDAGSelectorDesc selDesc{};
            selDesc.MaxInstances = 16384u;
            selDesc.MaxOutputClusters = 131072u;
            selDesc.MaxQueueNodes = 262144u;
            selDesc.RequestedCountMode = RHI::RHIIndirectCountMode::Auto;
            selDesc.FrameSlotCount = 1u;
            selDesc.DebugName = "M44LargeClusterSelector";
            if (!Check(selector.Init(selDesc), std::string(tag) + ": selector Init failed: " + selector.GetDiagnostic())) {
                return false;
            }

            glm::vec3 bMin(1e9f), bMax(-1e9f);
            for (const auto& v : waveAsset.Source.Vertices) {
                bMin = glm::min(bMin, v);
                bMax = glm::max(bMax, v);
            }

            GPUInstanceData proto{};
            proto.WorldCol0 = { 1.0f, 0.0f, 0.0f, 0.0f };
            proto.WorldCol1 = { 0.0f, 1.0f, 0.0f, 0.0f };
            proto.WorldCol2 = { 0.0f, 0.0f, 1.0f, 0.0f };
            proto.WorldCol3 = { 0.0f, 0.0f, 0.0f, 1.0f };
            proto.WorldBoundsSphere = glm::vec4(0.5f * (bMin + bMax), 0.5f * glm::length(bMax - bMin));
            proto.LocalBoundsMinAndScale = glm::vec4(bMin, 1.0f);
            proto.LocalBoundsMaxAndPad = glm::vec4(bMax, 0.0f);
            proto.ArenaOffsets = { 64ull, 0ull, 0ull, 0ull };
            proto.MaterialAndFlags = { 0u, 1u, kGPUInstanceFlagVisible | kGPUInstanceFlagArenaResident | kGPUInstanceFlagHasClusterDAG, 0u };
            proto.ClusterAndReserved = { 0u, static_cast<uint32_t>(offCbvh), static_cast<uint32_t>(waveAsset.CBVHBlob.size()), 0u };

            const glm::mat4 view = glm::lookAtRH(glm::vec3(0.0f, 0.0f, 80.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::mat4 proj = glm::perspectiveRH_ZO(glm::radians(60.0f), 16.0f / 9.0f, 500.0f, 0.1f);
            const glm::mat4 vp = proj * view;

            DAGCutConstants cutConst{};
            cutConst.CameraPosAndNear = { 0.0f, 0.0f, 80.0f, 0.1f };
            cutConst.Budgets = { 1u, selDesc.MaxOutputClusters, 512u, selDesc.MaxOutputClusters };
            cutConst.FlagsAndArena = { kDAGCutFlagEnableFrustum, static_cast<uint32_t>(arena.GetBuffer()->GetSize()), 1u, 0u };
            PackMatrixColumns(vp, cutConst.ViewProjCol0, cutConst.ViewProjCol1, cutConst.ViewProjCol2, cutConst.ViewProjCol3);

            const float projPx = ComputeDAGProjectionScalePixels(proj, 720u);
            uint32_t perInstClusters = 0u;
            for (float err = 4.0f; err >= 0.02f; err *= 0.85f) {
                cutConst.ProjectionParams = { projPx, err, 720.0f, 1.0f };
                std::vector<uint32_t> probeCut;
                if (EvaluateClusterBVHCutCPU(waveAsset.CBVHBlob, proto, cutConst, probeCut) &&
                    probeCut.size() >= 7u && probeCut.size() <= 12u) {
                    perInstClusters = static_cast<uint32_t>(probeCut.size());
                    break;
                }
            }
            ok &= Check(perInstClusters >= 7u, std::string(tag) + ": failed finding threshold for >=7 clusters/inst");

            constexpr uint32_t kInstances = 10240u;
            std::vector<GPUInstanceData> insts(kInstances, proto);
            std::vector<DAGInstanceInput> inputs(kInstances);
            for (uint32_t i = 0u; i < kInstances; ++i) {
                insts[i].IdentityAndGeneration = { i + 1u, i + 1u, 0u, 1u };
                inputs[i].InstanceIndex = i;
                inputs[i].MaterialFlags = kVisMaterialFlagBuiltInOpaque;
                inputs[i].PartitionBase = 1u;
            }
            RHI::RHIBuffer instBuf;
            if (!Check(instBuf.Init(RHI::RHIBufferDesc::Structured(
                           kInstances, sizeof(GPUInstanceData), false, RHI::RHIMemoryLocation::HostUpload, "M44ScaleInsts")) &&
                       instBuf.UpdateData(insts.data(), insts.size() * sizeof(GPUInstanceData)),
                       std::string(tag) + ": instance buffer upload failed")) {
                return false;
            }

            cutConst.Budgets.x = kInstances;
            if (!Check(selector.Prepare(cutConst, inputs, *arena.GetBuffer(), instBuf),
                       std::string(tag) + ": Prepare failed: " + selector.GetDiagnostic())) {
                return false;
            }
            RHI::RHICommandBuffer cmd;
            if (!Check(cmd.Init(device.GetGraphicsQueue()) && cmd.Begin() &&
                       selector.RecordSelect(cmd) && cmd.End() && cmd.Submit() && device.WaitIdle(),
                       std::string(tag) + ": RecordSelect dispatch failed")) {
                return false;
            }
            selector.StampCompletion({});

            DAGCutTelemetry tel{};
            std::vector<GPUSelectedCluster> outClusters;
            std::vector<VisDrawRecord> outVis;
            std::vector<nri::DrawIndexedDesc> outArgs;
            ok &= Check(selector.ReadbackSelection(tel, outClusters, outVis, outArgs), std::string(tag) + ": ReadbackSelection failed");
            ok &= Check(tel.EmittedDrawCount > 65536u && tel.OutputBudgetClampedCount == 0u && tel.GlobalBudgetExhaustedCount == 0u,
                        std::string(tag) + ": expected >65536 clusters (got " + std::to_string(tel.EmittedDrawCount) + ")");
            std::cout << "[INFO] " << tag << ": >65K cluster selection emitted=" << tel.EmittedDrawCount << "\n";
            selector.Shutdown();
        }

        // Part B: SW Raster Early-Z overlapping quads (front green beats back red cleanly)
        {
            CookedTestAsset quadAsset{};
            const std::filesystem::path dummyPath;
            if (!CookAssetWithOptionalVPAG(MakeGridSource(64u, 2.0f, 0.0f, true, "M44EarlyZQuad"), false, dummyPath, quadAsset)) return false;
            ScopedSceneRenderer scoped{ &device };
            if (!Check(scoped.Ren.Init(device, false), std::string(tag) + ": EarlyZ renderer Init failed")) return false;
            auto& renderer = scoped.Ren;

            bool admitted = false;
            auto quadMesh = UploadRHIMeshAndAdmitCBVH(renderer, quadAsset, 440301ull, "M44EarlyZQuad", admitted);
            ok &= Check(quadMesh && admitted, std::string(tag) + ": EarlyZ quad admit failed");

            auto greenMat = MakeSolidMat("M44EarlyZGreen", { 0.02f, 0.90f, 0.02f, 1.0f }, { 0.0f, 1.0f, 0.0f }, 1.0f);
            auto redMat = MakeSolidMat("M44EarlyZRed", { 0.90f, 0.02f, 0.02f, 1.0f }, { 1.0f, 0.0f, 0.0f }, 1.0f);

            RenderWorld world{};
            auto emplaceQuad = [&](uint32_t id, float zPos, const std::shared_ptr<RHI::RHIMaterial>& mat) {
                RenderMeshInstance inst{};
                inst.EntityID = id; inst.StableUUID = id; inst.CastsShadows = false;
                inst.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, zPos)), glm::vec3(6.0f, 6.0f, 1.0f));
                inst.PrevWorldTransform = inst.WorldTransform;
                RenderMeshRecord mr{}; mr.NativeMesh = quadMesh; mr.NativeView = quadMesh->CaptureView();
                RenderMaterialRecord mt{};
                mt.RHIMaterialAsset = mat; mt.MaterialUUID = 5000ull + id; mt.PatternMode = 3;
                mt.AlbedoColor = mat->GetDesc().BaseColor; mt.Emission = mat->GetDesc().EmissiveIntensity; mt.Roughness = 0.85f;
                world.EmplaceMeshInstance(inst, mr, mt);
            };
            emplaceQuad(1u, -22.0f, redMat);
            emplaceQuad(2u, -20.0f, greenMat);

            constexpr uint32_t kW = 256u, kH = 256u;
            RHI::RHITexture col, dep;
            ok &= Check(MakeColorDepthTargets(kW, kH, "M44EarlyZ", col, dep), std::string(tag) + ": EarlyZ targets Init failed");

            PerspectiveCamera cam;
            cam.SetPerspective(55.0f, 1.0f, 0.1f, 200.0f);
            cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(0.0f));

            SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
            settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
            settings.NaniteSWThresholdPx = 12.0f;
            settings.EnableBindlessMaterials = true;

            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, true);
            device.WaitIdle();
            ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": EarlyZ RenderWorldView failed");

            std::vector<uint32_t> pixels;
            ok &= Check(ReadbackRGBA8Texture(device, col, pixels), std::string(tag) + ": EarlyZ readback failed");
            if (pixels.size() == static_cast<size_t>(kW) * kH) {
                uint32_t greenWins = 0u, redLeaks = 0u;
                for (uint32_t y = kH / 2u - 16u; y < kH / 2u + 16u; ++y) {
                    for (uint32_t x = kW / 2u - 16u; x < kW / 2u + 16u; ++x) {
                        const uint32_t px = pixels[static_cast<size_t>(y) * kW + x];
                        const uint8_t r = static_cast<uint8_t>(px & 0xFFu);
                        const uint8_t g = static_cast<uint8_t>((px >> 8u) & 0xFFu);
                        if (g > r + 40u) ++greenWins;
                        if (r > g + 10u) ++redLeaks;
                    }
                }
                ok &= Check(greenWins >= 900u && redLeaks == 0u,
                            std::string(tag) + ": SW raster early-Z must resolve front green (wins=" +
                            std::to_string(greenWins) + ", leaks=" + std::to_string(redLeaks) + ")");
            }
        }

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << tag << ": >65K cluster selection + SW raster early-Z parity\n";
        return ok;
    }

    bool TestLWC100KmLiveGPUParityAndOriginJump(RHI::RHIDevice& device, const char* tag, const CookedTestAsset& waveAsset) {
        bool ok = true;
        ScopedSceneRenderer scoped{ &device };
        if (!Check(scoped.Ren.Init(device, false), std::string(tag) + ": LWC renderer Init failed")) return false;
        auto& renderer = scoped.Ren;

        bool admitted = false;
        auto mesh = UploadRHIMeshAndAdmitCBVH(renderer, waveAsset, 440501ull, "M44LWCMesh", admitted);
        ok &= Check(mesh && admitted, std::string(tag) + ": LWC mesh admit failed");
        if (!ok) return false;

        auto mat = MakeSolidMat("M44LWCMat", { 0.72f, 0.76f, 0.80f, 1.0f });
        constexpr uint32_t kW = 320u, kH = 240u;
        RHI::RHITexture col, dep;
        if (!Check(MakeColorDepthTargets(kW, kH, "M44LWC", col, dep), std::string(tag) + ": LWC targets Init failed")) return false;

            auto renderSceneAtOffset = [&](const glm::dvec3& baseOffsetD, const glm::vec3& localCamPos,
                                       bool resetView, bool enableTAA, std::vector<uint32_t>& outPixels, RenderWorld& outExtracted) -> bool {
            Scene scene;
            auto sunEnt = scene.CreateEntity("Sun");
            DirectionalLightComponent dl{};
            dl.Azimuth = 35.0f; dl.Elevation = 55.0f; dl.Intensity = 2.5f; dl.AmbientIntensity = 0.25f; dl.CastShadows = true;
            sunEnt.AddComponent<DirectionalLightComponent>(dl);

            auto floorEnt = scene.CreateEntity("Floor");
            floorEnt.GetComponent<TransformComponent>().SetTranslationD(baseOffsetD);
            MeshInstance3D floorMc(mesh, mat);
            floorMc.PatternMode = 0; floorMc.TileScale = 2.0f;
            floorEnt.AddComponent<MeshInstance3D>(floorMc);

            auto propEnt = scene.CreateEntity("Elevated");
            auto& propTf = propEnt.GetComponent<TransformComponent>();
            propTf.SetTranslationD(baseOffsetD + glm::dvec3(0.0, 2.5, -1.5)); propTf.Scale = glm::vec3(0.35f);
            MeshInstance3D propMc(mesh, mat); propMc.PatternMode = 1;
            propEnt.AddComponent<MeshInstance3D>(propMc);

            const glm::dvec3 camPosD = baseOffsetD + glm::dvec3(localCamPos);
            PerspectiveCamera cam;
            cam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.1f, 300.0f);
            const glm::mat4 relLook = glm::lookAt(localCamPos, glm::vec3(0.0f, 0.5f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            cam.SetWorldTransformD(glm::inverse(relLook), camPosD);

            SceneExtractionOptions extOpts{}; extOpts.CameraOverride = &cam;
            outExtracted = ExtractRenderWorld(scene, extOpts);
            if (!outExtracted.HasViewOrigin && baseOffsetD != glm::dvec3(0.0)) return false;

            SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
            settings.GeometryRouteMode = device.GetCapabilities().SupportsMeshShaderInterface
                ? GeometryVisibilityMode::VisibilityMeshShader : GeometryVisibilityMode::VisibilityIndexed;
            settings.NaniteSWThresholdPx = 4.0f; settings.EnableBindlessMaterials = true;
            settings.EnableShadows = true; settings.EnableVirtualShadowMaps = true;
            settings.VSMDirectionalClipmapCount = 2u; settings.EnableTAA = enableTAA;

            renderer.RenderWorldView(outExtracted, cam, &col, &dep, settings, nullptr, {}, resetView);
            device.WaitIdle();
            return renderer.WasLastRenderSuccessful() && ReadbackRGBA8Texture(device, col, outPixels);
        };

        std::vector<uint32_t> refPixels, farPixels;
        RenderWorld wRef{}, wFar{};
        const glm::vec3 camRelEye(0.0f, 5.0f, 9.0f);
        for (int s = 0; s < 3; ++s) {
            ok &= Check(renderSceneAtOffset(glm::dvec3(0.0), camRelEye, s == 0, false, refPixels, wRef),
                        std::string(tag) + ": origin (0,0,0) LWC reference render failed");
        }
        // Choose exact integer multiple of 1024m nearby 100km so Mode 0 tile-local checker aligns cleanly too!
        const glm::dvec3 kFarTile(98.0 * 1024.0, 0.0, 98.0 * 1024.0); // 100,352 m
        for (int s = 0; s < 3; ++s) {
            ok &= Check(renderSceneAtOffset(kFarTile, camRelEye, s == 0, false, farPixels, wFar),
                        std::string(tag) + ": +100km LWC render failed");
        }
        const double psnr = ComputeImagePSNR(refPixels, farPixels);
        ok &= Check(psnr >= 45.0,
                    std::string(tag) + ": 100km vs 0m PSNR below 45 dB threshold (got " + std::to_string(psnr) + " dB)");

        // Origin-jump continuity test crossing 99840m (= 97.5 * 1024m) with TAA + VSM enabled
        std::vector<uint32_t> jumpPixels;
        std::vector<double> xs = { 99838.0, 99839.5, 99840.5, 99842.0 };
        double firstOriginX = 0.0, lastOriginX = 0.0;
        for (size_t i = 0u; i < xs.size(); ++i) {
            RenderWorld wJump{};
            ok &= Check(renderSceneAtOffset(glm::dvec3(xs[i], 0.0, 99840.0), camRelEye, i == 0u, true, jumpPixels, wJump),
                        std::string(tag) + ": origin-jump frame failed");
            if (i == 0u) firstOriginX = wJump.ViewOriginD.x;
            lastOriginX = wJump.ViewOriginD.x;
        }
        ok &= Check(std::abs((lastOriginX - firstOriginX) - 1024.0) < 1e-6,
                    std::string(tag) + ": expected 1024m ViewOrigin jump across tile boundary");

        uint32_t validCenter = 0u;
        for (uint32_t y = kH / 4u; y < (3u * kH) / 4u; ++y) {
            for (uint32_t x = kW / 4u; x < (3u * kW) / 4u; ++x) {
                const uint32_t px = jumpPixels[static_cast<size_t>(y) * kW + x];
                if (((px & 0xFFu) + ((px >> 8u) & 0xFFu) + ((px >> 16u) & 0xFFu)) > 10u) {
                    ++validCenter;
                }
            }
        }
        ok &= Check(validCenter > 500u, std::string(tag) + ": post-jump TAA+VSM frame rendered blank/corrupt center");

        std::cout << (ok ? "[PASS] " : "[FAIL] ") << tag << ": 100km LWC PSNR=" << psnr
                  << " dB (>=45 dB) + 1024m origin jump clean\n";
        return ok;
    }

    bool RunGPUBackend(RHI::RHIType backend, const CookedTestAsset& vpagAsset) {
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
#ifdef KITE_SOURCE_DIR
        RHI::RHIShaderLibrary::Get().SetShaderRootDirectory(
            (std::filesystem::path(KITE_SOURCE_DIR) / "Engine" / "Resources" / "Shaders").string());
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
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping GPU checks.\n";
            return true;
        }
        struct DevGuard {
            ~DevGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard;

        if (!RHI::RHIShaderCompiler::Get().IsInitialized() &&
            !Check(RHI::RHIShaderCompiler::Get().Init(), "RHIShaderCompiler::Init failed")) {
            return false;
        }

        const uint64_t valBefore = RHI::GetRHIValidationErrorCount();
        bool ok = true;
        ok &= TestLiveVPAGStreamingEndToEnd(device, tag, vpagAsset);
        ok &= TestLargeClusterSelectionAndSWRasterEarlyZ(device, tag, vpagAsset);
        ok &= TestLWC100KmLiveGPUParityAndOriginJump(device, tag, vpagAsset);
        const uint64_t valAfter = RHI::GetRHIValidationErrorCount();
        ok &= Check(valAfter == valBefore,
                    std::string(tag) + ": validation errors detected (" + std::to_string(valAfter - valBefore) + ")");
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCPU = true;
    bool runGPU = true;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") {
            runCPU = true;
            runGPU = false;
        } else if (arg == "--gpu") {
            runCPU = false;
            runGPU = true;
        }
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string subErr;
    if (!subsystems.InitAll(&subErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << subErr << "\n";
        return 1;
    }

    ScopedJobSystemGuard jobGuard{};
    if (!JobSystem::IsInitialized()) {
        JobSystem::Init(8u);
        jobGuard.ShutdownOnExit = true;
    }

    const std::filesystem::path workDir =
        std::filesystem::temp_directory_path() / "kite_m44_a12_vpag_lwc";
    std::error_code ec;
    std::filesystem::remove_all(workDir, ec);
    std::filesystem::create_directories(workDir, ec);

    bool ok = true;
    CookedTestAsset sharedVPAGAsset{};
    if (runCPU) {
        ok &= TestBudgetAndLayoutContracts();
        ok &= TestCameraRelativeLWCMathAndExtraction();
        ok &= TestStreamingPageBuildAndCodecDeterminism(workDir, sharedVPAGAsset);
    } else {
        ok &= CookAssetWithOptionalVPAG(MakeGridSource(64u, 12.0f, 0.55f, false, "M44VPAGWave8k"),
                                        true, workDir / "m44_live_vpag.kitebin", sharedVPAGAsset);
    }

    if (ok && runGPU) {
        ok &= RunGPUBackend(RHI::RHIType::Direct3D12, sharedVPAGAsset);
        ok &= RunGPUBackend(RHI::RHIType::Vulkan, sharedVPAGAsset);
    }

    std::filesystem::remove_all(workDir, ec);
    subsystems.ShutdownAll();
    MemoryTelemetryRegistry::Get().Shutdown();

    std::cout << (ok ? "=== KiteM44LiveVPAGAndLWCTests PASSED ===\n"
                     : "=== KiteM44LiveVPAGAndLWCTests FAILED ===\n");
    return ok ? 0 : 1;
}
