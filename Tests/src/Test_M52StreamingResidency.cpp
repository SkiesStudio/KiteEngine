#include <Kite/Components.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImageTextureCache.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/LightingComponents.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialInstance.hpp>
#include <Kite/MaterialTextureCache.hpp>
#include <Kite/MeshCulling.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneExtraction.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/StaticHLODContainer.hpp>
#include <Kite/StaticMeshHLODBaker.hpp>
#include <Kite/WorldCellContainer.hpp>
#include <Kite/WorldHLOD.hpp>
#include <Kite/WorldPartitionBuilder.hpp>
#include <Kite/WorldStream.hpp>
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

#include "Test_M50Readback.hpp"
#include "Test_MinimalRenderSettings.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace Kite;
using namespace Kite::RHI;

namespace {

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
        }
        return cond;
    }

    struct ScopedTempDir {
        std::filesystem::path Root;
        explicit ScopedTempDir(const std::string& tag) {
            std::error_code ec;
            Root = std::filesystem::temp_directory_path(ec) / ("KiteM52Residency_" + tag);
            std::filesystem::remove_all(Root, ec);
            std::filesystem::create_directories(Root / "assets/textures", ec);
        }
        ~ScopedTempDir() {
            std::error_code ec;
            std::filesystem::remove_all(Root, ec);
        }
    };

    bool WriteSolidTgaRGBA(const std::filesystem::path& path, uint32_t w, uint32_t h,
                           uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool stripe) {
        std::vector<uint8_t> tga(18u + static_cast<size_t>(w) * h * 4u, 0u);
        tga[2] = 2u;
        tga[12] = static_cast<uint8_t>(w & 0xFFu);
        tga[13] = static_cast<uint8_t>((w >> 8u) & 0xFFu);
        tga[14] = static_cast<uint8_t>(h & 0xFFu);
        tga[15] = static_cast<uint8_t>((h >> 8u) & 0xFFu);
        tga[16] = 32u;
        tga[17] = 8u;
        for (uint32_t y = 0u; y < h; ++y) {
            for (uint32_t x = 0u; x < w; ++x) {
                const size_t off = 18u + (static_cast<size_t>(y) * w + x) * 4u;
                const uint8_t delta = (stripe && ((x / 8u + y / 8u) & 1u) != 0u) ? 24u : 0u;
                tga[off + 0] = static_cast<uint8_t>(std::min<int>(255, int(b) + delta));
                tga[off + 1] = static_cast<uint8_t>(std::min<int>(255, int(g) + delta));
                tga[off + 2] = static_cast<uint8_t>(std::min<int>(255, int(r) + delta));
                tga[off + 3] = a;
            }
        }
        return FileSystem::WriteBinaryFileAtomically(path, tga.data(), tga.size());
    }

    std::shared_ptr<RHITexture> CreateUploadedTex(const RHITextureDesc& desc, const void* const* slicePtrs,
                                                  const uint32_t* pitches, uint32_t layers) {
        auto tex = std::make_shared<RHITexture>();
        if (!tex->Init(desc)) return nullptr;
        std::vector<nri::TextureSubresourceUploadDesc> subs(layers);
        for (uint32_t i = 0u; i < layers; ++i) {
            subs[i].slices = slicePtrs[i];
            subs[i].sliceNum = 1u;
            subs[i].rowPitch = pitches[i];
            subs[i].slicePitch = pitches[i] * desc.Height;
        }
        nri::TextureUploadDesc up{};
        up.texture = tex->GetNative();
        up.subresources = subs.data();
        up.planes = nri::PlaneBits::COLOR;
        up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
        if (RHIDevice::Get().UploadData(&up, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
            return nullptr;
        }
        return tex;
    }

    double ComputePSNR(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mse = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            for (int shift : { 0, 8, 16 }) {
                const double d = static_cast<double>(int((a[i] >> shift) & 255u) - int((b[i] >> shift) & 255u));
                mse += d * d;
            }
        }
        mse /= static_cast<double>(a.size() * 3u);
        return (mse <= 1e-12) ? 100.0 : (10.0 * std::log10((255.0 * 255.0) / mse));
    }

    bool RunCPUChecks() {
        bool ok = true;

        // 1. Conservative swept bounds with displacement, WPO, and negative scale
        MeshCullBounds negScaled{};
        const glm::mat4 negXform = glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(10.0f, 0.0f, -4.0f)),
                                            glm::vec3(-1.0f, 2.0f, -1.0f));
        const glm::mat4 prevXform = glm::translate(glm::mat4(1.0f), glm::vec3(8.0f, 0.0f, -4.0f));
        ok &= Check(SweptMeshBounds({ -1.0f, -1.0f, -1.0f }, { 1.0f, 1.0f, 1.0f },
                                    negXform, &prevXform, 0.35, negScaled),
                    "CPU SweptMeshBounds with negative scale succeeds");
        ok &= Check(negScaled.Min.x <= 7.0 - 0.35 && negScaled.Max.x >= 11.0 + 0.35 &&
                    negScaled.Min.y <= -2.7 && negScaled.Max.y >= 2.7,
                    "CPU SweptMeshBounds covers previous pose and scaled displacement padding");

        MeshCullBounds invalidOut{};
        ok &= Check(!SweptMeshBounds({ -1.0f, -1.0f, -1.0f }, { 1.0f, 1.0f, 1.0f },
                                     glm::mat4(1.0f), nullptr, -0.1, invalidOut),
                    "CPU SweptMeshBounds rejects negative margin");
        ok &= Check(!SweptMeshBounds({ -1.0f, -1.0f, -1.0f }, { 1.0f, 1.0f, 1.0f },
                                     glm::mat4(1.0f), nullptr, std::numeric_limits<double>::quiet_NaN(), invalidOut),
                    "CPU SweptMeshBounds rejects NaN margin");

        RenderWorld boundsWorld{};
        auto& meshRec = boundsWorld.MeshTable.emplace_back();
        (void)meshRec;
        auto& matRec = boundsWorld.MaterialTable.emplace_back();
        matRec.UsesDisplacement = true;
        matRec.MaxDisplacementExtent = 0.25f;
        auto& inst = boundsWorld.Meshes.emplace_back();
        inst.MeshIndex = 0u;
        inst.MaterialIndex = 0u;
        inst.MaxDisplacementExtent = 0.15f;
        inst.MaxWPOExtent = 0.10f;
        inst.WorldTransform = glm::mat4(1.0f);
        MeshCullBounds resolved{};
        ok &= Check(ResolvedMeshBounds(boundsWorld, 0u, { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f }, resolved),
                    "CPU ResolvedMeshBounds succeeds");
        ok &= Check(resolved.Max.y >= 0.5 + 0.25 + 0.10 - 1e-6 && resolved.Min.y <= -0.5 - 0.35 + 1e-6,
                    "CPU ResolvedMeshBounds includes resolved material displacement + WPO");

        // 2. MaterialComponent HLOD contract + SurfaceStamp invalidation
        {
            std::ostringstream matBakedText;
            matBakedText << "Scene: AuthoredMatCell\n"
                         << "WorldPartition:\n  Version: 1\n  WorldUUID: 76\n  Enabled: true\n"
                         << "Entities:\n"
                         << "  - Entity: 9\n"
                         << "    TagComponent:\n      Tag: \"AuthoredMat\"\n"
                         << "    TransformComponent:\n      Translation: [12, 0, 12]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
                         << "    MeshInstance3D:\n      AssetPath: builtin://cube\n      PatternMode: 3\n      HLODParticipation: Include\n"
                         << "    MaterialComponent:\n      AlbedoColor: [0.8, 0.4, 0.2, 1.0]\n      DisplacementMagnitude: 0.03\n";
            WorldBuild matBuilt{};
            std::string matBuildErr;
            ok &= Check(WorldPartitionBuilder::Build(matBakedText.str(), matBuilt, matBuildErr),
                        "CPU WorldPartitionBuilder::Build authored MaterialComponent cell: " + matBuildErr);
            LiveWorldCell authoredCell{};
            std::string decErr;
            ok &= Check(WorldCellContainer::Decode(matBuilt.Files.at(matBuilt.Manifest.Cells.front().Path), authoredCell, decErr) &&
                        authoredCell.HLODAssetPath.empty(),
                        "CPU authored MaterialComponent cell keeps detail (no static HLOD proxy)");
        }

        std::ostringstream cellText;
        cellText << "Scene: HLODMatCell\n"
                 << "WorldPartition:\n  Version: 1\n  WorldUUID: 77\n  Enabled: true\n"
                 << "  StreamInRadiusMeters: 128\n  StreamOutRadiusMeters: 180\n"
                 << "Entities:\n";
        for (uint64_t id : { 10ull, 11ull }) {
            cellText << "  - Entity: " << id << "\n"
                     << "    TagComponent:\n      Tag: \"HLODMember_" << id << "\"\n"
                     << "    TransformComponent:\n      Translation: [" << (126 + int(id - 10) * 4) << ", 0, 32]\n"
                     << "      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
                     << "    MeshInstance3D:\n      AssetPath: builtin://cube\n      PatternMode: 3\n"
                     << "      Color1: [0.8, 0.4, 0.2, 1]\n      HLODParticipation: Include\n";
        }
        WorldBuild built{};
        std::string buildErr;
        ok &= Check(WorldPartitionBuilder::Build(cellText.str(), built, buildErr),
                    "CPU WorldPartitionBuilder::Build HLOD-eligible cell: " + buildErr);
        const auto cellKey = built.Manifest.Cells.front().Key;

        Scene scene;
        auto& stream = WorldStream::Attach(scene);
        WorldServices services{};
        services.Dispatch = [](auto job) { job(); };
        services.Read = [&](const WorldCellSpec& spec, uint64_t, uint64_t) -> WorldRead {
            LiveWorldCell cell{};
            std::string err;
            StaticHLOD proxy{};
            if (!WorldCellContainer::Decode(built.Files.at(spec.Path), cell, err) || cell.HLODAssetPath.empty()) {
                return { WorldFailure::Corrupt, {}, err, {} };
            }
            auto data = std::make_shared<WorldProxyInput>();
            data->Key = cellKey;
            data->Mesh = built.Files.at(cell.HLODAssetPath);
            if (!StaticHLODContainer::Decode(data->Mesh, proxy, err)) {
                return { WorldFailure::Corrupt, {}, err, {} };
            }
            for (size_t i = 0u; i < 3u; ++i) {
                data->Pages[i] = built.Files.at(proxy.PagePath(i));
            }
            return WorldRead{ {}, cell.Payload.SceneDeltaText, {}, std::move(data) };
        };
        ok &= Check(stream.Open(built.Manifest, services), "CPU WorldStream open");
        std::array sources{ WorldSource{ 1u, { 128.0, 0.0, 32.0 } } };
        for (int i = 0; i < 8 && !stream.Ready(cellKey); ++i) {
            stream.Pump(sources);
        }
        const auto cellSt = stream.Status(cellKey);
        ok &= Check(stream.Ready(cellKey) && stream.ProxyFor(10) && stream.ProxyFor(11),
                    "CPU HLOD cell resident with valid proxy before edit (state=" +
                    std::to_string(int(cellSt.State)) + ", failure=" +
                    std::to_string(int(cellSt.Failure)) + ", reason=" + cellSt.Reason +
                    ", proxy10=" + std::to_string(bool(stream.ProxyFor(10))) + ")");

        Entity member10 = scene.GetEntityByUUID(UUID(10));
        ok &= Check(bool(member10), "CPU streamed HLOD member exists");
        if (member10) {
            auto& mat = member10.AddComponent<MaterialComponent>();
            mat.AlbedoColor = { 0.8f, 0.4f, 0.2f, 1.0f };
            mat.DisplacementMagnitude = 0.09f;
            ok &= Check(!stream.ProxyFor(10), "CPU attaching MaterialComponent invalidates stale HLOD proxy");
            mat.IsDynamicMaterialInstance = true;
            ok &= Check(!stream.ProxyFor(10), "CPU setting IsDynamicMaterialInstance keeps HLOD proxy invalidated");
            scene.GetRegistry().remove<MaterialComponent>(member10);
            ok &= Check(bool(stream.ProxyFor(10)), "CPU removing MaterialComponent restores matching SurfaceStamp");
        }
        stream.Stop();

        // 3. MaterialTextureCache budget & TTL contract check
        MaterialTextureCache texCache;
        texCache.SetBudgetBytes(128ull * 1024ull);
        texCache.SetUnusedTTLFrames(16ull);
        texCache.BeginFrame();
        const auto cacheStats = texCache.GetStats();
        ok &= Check(cacheStats.BudgetBytes == 128ull * 1024ull && texCache.GetUnusedTTLFrames() == 16ull &&
                    cacheStats.PendingRetirements == 0ull,
                    "CPU MaterialTextureCache budget/TTL stats match configured contract");

        if (ok) {
            std::cout << "[PASS] M52StreamingResidencyTests CPU checks passed.\n";
        }
        return ok;
    }

    bool RunBackendGPU(RHIType backend, const char* tag) {
        RHIShaderLibrary::Get().SetShaderRootDirectory(
            std::filesystem::path(KITE_SOURCE_DIR) / "Engine/Resources/Shaders");
        auto& device = RHIDevice::Get();
        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.AllowFallback = false;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " init unavailable; skipping.\n";
            return true;
        }
        if (!JobSystem::IsInitialized()) {
            JobSystem::Init();
        }

        const auto prevAssetDir = FileSystem::GetAssetDirectory();
        const uint64_t prevImageBudget = ImageTextureCache::GetVRAMBudgetBytes();
        ScopedTempDir tmp(tag);
        struct BackendGuard {
            std::filesystem::path PrevAsset;
            uint64_t PrevImageBudget = 0ull;
            ~BackendGuard() {
                FileSystem::SetAssetDirectory(PrevAsset);
                ImageTextureCache::SetVRAMBudgetBytes(PrevImageBudget);
                ImageTextureCache::Clear();
                RHIMeshRegistry::Get().Shutdown();
                RHIBindlessRegistry::Get().Shutdown();
                RHIPipelineCache::Get().Clear();
                RHIDevice::Get().Shutdown();
                if (RHIShaderCompiler::Get().IsInitialized()) {
                    RHIShaderCompiler::Get().Shutdown();
                }
                if (JobSystem::IsInitialized() && JobSystem::IsMainThread()) {
                    JobSystem::Shutdown();
                }
            }
        } backendGuard{ prevAssetDir, prevImageBudget };

        FileSystem::SetAssetDirectory(tmp.Root / "assets");

        bool ok = true;
        ok &= Check(RHIBindlessRegistry::Get().InitWithDesc({}),
                    std::string(tag) + ": Init RHIBindlessRegistry");
        ok &= Check(RHIMeshRegistry::Get().Init(),
                    std::string(tag) + ": Init RHIMeshRegistry");
        const auto bindlessBaseline = RHIBindlessRegistry::Get().GetDiagnostics();
        const uint64_t valStart = GetRHIValidationErrorCount();

        constexpr uint32_t kW = 256u;
        constexpr uint32_t kH = 256u;
        RHITexture colorRT{}, depthRT{};
        auto colDesc = RHITextureDesc::RenderTarget2D(kW, kH, RHITextureFormat::RGBA8_UNORM, "M52ResidencyCol");
        colDesc.Usage = colDesc.Usage | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        ok &= Check(colorRT.Init(colDesc) &&
                    depthRT.Init(RHITextureDesc::DepthStencil2D(kW, kH, RHITextureFormat::D32_FLOAT, "M52ResidencyDep")),
                    std::string(tag) + ": Init GPU render targets");
        if (!ok) return false;

        SceneRenderSettings visSettings = TestSupport::MakeMinimalRenderSettings();
        visSettings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        visSettings.EnableBindlessMaterials = true;
        visSettings.EnableShadows = true;
        visSettings.EnableVirtualShadowMaps = true;

        // =========================================================================
        // Test A: 4-cell bidirectional WorldStream traversal under memory pressure
        // =========================================================================
        {
            RHISceneRenderer renderer;
            ok &= Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init (Stream)");
            ImageTextureCache::SetVRAMBudgetBytes(300ull * 1024ull);
            ImageTextureCache::ResetStats();
            renderer.GetMaterialTextureCache().SetBudgetBytes(200ull * 1024ull);
            renderer.GetMaterialTextureCache().SetUnusedTTLFrames(4ull);
            renderer.GetMaterialTextureCache().ResetStats();

            std::filesystem::create_directories(tmp.Root / "assets/materials");
            const std::string baseAlbRel = "textures/cell_0_a.tga";
            MaterialGraphDocument baseGraph = MaterialGraph::Create("M_CellBase");
            baseGraph.Identity = 920100ull;
            baseGraph.SurfaceType = "Opaque";
            baseGraph.CullMode = "Back";
            baseGraph.DepthWrite = true;
            {
                MaterialGraphNode texParam{};
                texParam.ID = 2u;
                texParam.Type = "TextureParameter2D";
                texParam.Properties = {
                    { "parameterName", std::string("CellAlbedo"), {} },
                    { "texturePath", baseAlbRel, {} },
                    { "colorSpace", std::string("sRGB"), {} },
                    { "sampler", std::string("LinearRepeat"), {} },
                    { "fallback", std::string("White"), {} }
                };
                texParam.Inputs = { { "uv", MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } }, {} } };
                texParam.Outputs = {
                    { "rgba", MaterialValueType::Float4, {} },
                    { "rgb", MaterialValueType::Float3, {} },
                    { "a", MaterialValueType::Float, {} }
                };
                MaterialGraphNode roughNode{};
                roughNode.ID = 3u;
                roughNode.Type = "Constant";
                roughNode.Properties = { { "value", MaterialValue{ MaterialValueType::Float, { 0.65f } }, {} } };
                roughNode.Outputs = { { "value", MaterialValueType::Float, {} } };
                baseGraph.Nodes.push_back(std::move(texParam));
                baseGraph.Nodes.push_back(std::move(roughNode));
                baseGraph.Connections = {
                    { { 2u, "rgb" }, { 1u, "BaseColor" } },
                    { { 3u, "value" }, { 1u, "Roughness" } }
                };
            }
            const std::string baseMatVfs = "materials/M_CellBase.kiteasset";
            ok &= Check(MaterialGraph::Save(tmp.Root / "assets" / baseMatVfs, baseGraph),
                        std::string(tag) + ": Save M_CellBase");

            std::ostringstream worldText;
            worldText << "Scene: ResidencyCells\n"
                      << "WorldPartition:\n  Version: 1\n  WorldUUID: 90\n  Enabled: true\n"
                      << "  StreamInRadiusMeters: 140\n  StreamOutRadiusMeters: 190\n"
                      << "Entities:\n";
            for (int cx = 0; cx < 4; ++cx) {
                const std::string albRel = "textures/cell_" + std::to_string(cx) + "_a.tga";
                ok &= Check(WriteSolidTgaRGBA(tmp.Root / "assets" / albRel, 256u, 256u,
                                              static_cast<uint8_t>(60 + cx * 45),
                                              static_cast<uint8_t>(200 - cx * 35), 90u, 255u, true),
                            std::string(tag) + ": Write cell texture");
                const std::string miVfs = "materials/MI_Cell_" + std::to_string(cx) + ".kiteasset";
                MaterialInstanceDocument miDoc = MaterialInstanceCodec::Create(
                    "MI_Cell_" + std::to_string(cx), baseMatVfs, baseGraph.Identity);
                miDoc.Identity = 920200ull + static_cast<uint64_t>(cx);
                miDoc.TextureOverrides["CellAlbedo"] = albRel;
                ok &= Check(MaterialInstanceCodec::Save(tmp.Root / "assets" / miVfs, miDoc),
                            std::string(tag) + ": Save " + miVfs);
                const uint64_t id = 100ull + static_cast<uint64_t>(cx);
                worldText << "  - Entity: " << id << "\n"
                          << "    TagComponent:\n      Tag: \"CellMesh_" << cx << "\"\n"
                          << "    TransformComponent:\n      Translation: [" << (cx * 256 + 12) << ", 0, 12]\n"
                          << "      Rotation: [1, 0, 0, 0]\n      Scale: [4, 4, 4]\n"
                          << "    MeshInstance3D:\n      AssetPath: builtin://cube\n"
                          << "      Color1: [1, 1, 1, 1]\n      PatternMode: 3\n"
                          << "    MaterialComponent:\n"
                          << "      AssetPath: " << miVfs << "\n"
                          << "      UseMaterialGraph: true\n";
            }

            WorldBuild built{};
            std::string buildErr;
            ok &= Check(WorldPartitionBuilder::Build(worldText.str(), built, buildErr),
                        std::string(tag) + ": Build 4-cell residency world: " + buildErr);

            Scene scene;
            auto lightEnt = scene.CreateEntity("Sun");
            lightEnt.AddComponent<TransformComponent>();
            auto& dirLight = lightEnt.AddComponent<DirectionalLightComponent>();
            dirLight.Azimuth = 35.0f;
            dirLight.Elevation = 55.0f;
            dirLight.Intensity = 3.0f;
            dirLight.CastShadows = true;

            auto& stream = WorldStream::Attach(scene);
            WorldServices services{};
            services.Dispatch = [](auto job) { job(); };
            services.Read = [&](const WorldCellSpec& spec, uint64_t, uint64_t) -> WorldRead {
                LiveWorldCell cell{};
                std::string err;
                if (!WorldCellContainer::Decode(built.Files.at(spec.Path), cell, err)) {
                    return { WorldFailure::Corrupt, {}, err, {} };
                }
                return WorldRead{ {}, cell.Payload.SceneDeltaText, {}, {} };
            };
            WorldLimits limits{};
            limits.WorkerBytes = 1024ull * 1024ull;
            limits.MutationMicros = 250000u;
            ok &= Check(stream.Open(built.Manifest, services, limits), std::string(tag) + ": Open 4-cell WorldStream");

            PerspectiveCamera cam(55.0f, 1.0f, 0.1f, 500.0f);
            bool resetHist = true;
            const std::array<int, 7> pathCells{ 0, 1, 2, 3, 2, 1, 0 };
            for (int cx : pathCells) {
                const double x = static_cast<double>(cx * 256 + 12);
                std::array sources{ WorldSource{ 1u, { x, 0.0, 12.0 } } };
                for (int p = 0; p < 8; ++p) {
                    stream.Pump(sources);
                }
                ok &= Check(stream.Ready(built.Manifest.Cells[static_cast<size_t>(cx)].Key),
                            std::string(tag) + ": Cell " + std::to_string(cx) + " became resident");
                const glm::dvec3 eye(x, 2.0, 22.0);
                cam.SetPositionD(eye);
                cam.SetViewMatrix(glm::lookAt(glm::vec3(eye), glm::vec3(x, 0.0f, 12.0f), glm::vec3(0, 1, 0)),
                                  glm::vec3(eye));
                for (int f = 0; f < 5; ++f) {
                    SceneExtractionOptions opts{};
                    opts.CameraOverride = &cam;
                    opts.Settings = &visSettings;
                    RenderWorld frameWorld = ExtractRenderWorld(scene, opts);
                    ok &= Check(ResolveRenderWorldResources(frameWorld),
                                std::string(tag) + ": ResolveRenderWorldResources at cell " + std::to_string(cx));
                    renderer.RenderWorldView(frameWorld, cam, &colorRT, &depthRT, visSettings, nullptr, {}, resetHist);
                    resetHist = false;
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": Traversal render failed at cell " + std::to_string(cx));
                }
            }

            // Traverse far away so all cells drain and unused entries expire
            std::array emptySource{ WorldSource{ 1u, { 50000.0, 0.0, 0.0 } } };
            for (int p = 0; p < 8; ++p) stream.Pump(emptySource);
            ok &= Check(stream.Planner().Bytes() == 0ull,
                        std::string(tag) + ": WorldStream drained planner reservations after exit");

            const glm::dvec3 farEye(50000.0, 2.0, 22.0);
            cam.SetPositionD(farEye);
            cam.SetViewMatrix(glm::lookAt(glm::vec3(farEye), glm::vec3(50000.0f, 0.0f, 12.0f), glm::vec3(0, 1, 0)),
                              glm::vec3(farEye));
            for (int f = 0; f < 8; ++f) {
                SceneExtractionOptions opts{};
                opts.CameraOverride = &cam;
                opts.Settings = &visSettings;
                RenderWorld emptyWorld = ExtractRenderWorld(scene, opts);
                renderer.RenderWorldView(emptyWorld, cam, &colorRT, &depthRT, visSettings, nullptr, {}, false);
                device.WaitIdle();
            }

            const auto matStats = renderer.GetMaterialTextureCache().GetStats();
            const auto imgStats = ImageTextureCache::GetStats();
            std::cout << "[INFO] " << tag << " TraversalStats MatCache(entries=" << matStats.EntryCount
                      << ", bytes=" << matStats.ResidentBytes << ", evict=" << matStats.EvictionCount
                      << ", pending=" << matStats.PendingRetirements
                      << ", maxLifeFrames=" << matStats.MaxRequestLifetimeFrames
                      << ") ImgCache(evict=" << imgStats.EvictionCount << ")\n";
            ok &= Check(matStats.EvictionCount > 0ull && imgStats.EvictionCount > 0ull &&
                        matStats.MaxRequestLifetimeFrames > 0ull && matStats.PendingRetirements == 0ull,
                        std::string(tag) + ": Evictions/lifetimes recorded and pending retirements drained to 0");

            const auto midBindless = RHIBindlessRegistry::Get().GetDiagnostics();
            ok &= Check(midBindless.StaleHandleLookups == 0ull && midBindless.CapacityExhaustions == 0ull,
                        std::string(tag) + ": Zero stale bindless lookups or exhaustions during traversal");

            stream.Stop();
            device.WaitIdle();
            renderer.Shutdown();
            device.WaitIdle();

            const auto endBindless = RHIBindlessRegistry::Get().GetDiagnostics();
            std::cout << "[INFO] " << tag << " EndBindless(mat=" << endBindless.ActiveMaterials
                      << ", param=" << endBindless.ActiveParamBlocks
                      << ", tex2D=" << endBindless.ActiveTextures2D
                      << ", pending=" << endBindless.DeferredPendingRetirements
                      << ", stale=" << endBindless.StaleHandleLookups << ")\n";
            ok &= Check(endBindless.ActiveMaterials == bindlessBaseline.ActiveMaterials &&
                        endBindless.ActiveTextures2D == bindlessBaseline.ActiveTextures2D &&
                        endBindless.ActiveParamBlocks == bindlessBaseline.ActiveParamBlocks &&
                        endBindless.DeferredPendingRetirements == 0ull &&
                        endBindless.StaleHandleLookups == 0ull,
                        std::string(tag) + ": Bindless heap cleanly returned to baseline after traversal shutdown");
        }

        // =========================================================================
        // Test B: HLOD proxy handoff + VSM shadow + MaterialComponent invalidation
        // =========================================================================
        {
            RHISceneRenderer renderer;
            ok &= Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init (HLOD)");
            ImageTextureCache::SetVRAMBudgetBytes(prevImageBudget);

            std::ostringstream hlodText;
            hlodText << "Scene: HLODResidency\n"
                     << "WorldPartition:\n  Version: 1\n  WorldUUID: 91\n  Enabled: true\n"
                     << "  StreamInRadiusMeters: 220\n  StreamOutRadiusMeters: 420\n"
                     << "Entities:\n";
            for (uint64_t id : { 1ull, 2ull }) {
                hlodText << "  - Entity: " << id << "\n"
                         << "    TagComponent:\n      Tag: \"HLODCaster_" << id << "\"\n"
                         << "    TransformComponent:\n      Translation: [" << (10.0 + (id == 1 ? -1.5 : 1.5)) << ", 1.5, 10]\n"
                         << "      Rotation: [1, 0, 0, 0]\n      Scale: [1.5, 3.0, 1.5]\n"
                         << "    MeshInstance3D:\n      AssetPath: builtin://cube\n"
                         << "      Color1: [0.85, 0.35, 0.25, 1]\n      PatternMode: 3\n"
                         << "      HLODParticipation: Include\n";
            }

            WorldBuild built{};
            std::string buildErr;
            ok &= Check(WorldPartitionBuilder::Build(hlodText.str(), built, buildErr) &&
                        built.Manifest.Cells.size() == 1u,
                        std::string(tag) + ": Build HLOD district: " + buildErr);
            const auto key = built.Manifest.Cells.front().Key;

            Scene scene;
            auto lightEnt = scene.CreateEntity("SunHLOD");
            lightEnt.AddComponent<TransformComponent>();
            auto& dirLight = lightEnt.AddComponent<DirectionalLightComponent>();
            dirLight.Azimuth = 35.0f;
            dirLight.Elevation = 55.0f;
            dirLight.Intensity = 3.5f;
            dirLight.AmbientIntensity = 0.25f;
            dirLight.CastShadows = true;

            auto groundEnt = scene.CreateEntity("ShadowReceiver");
            auto& gt = groundEnt.AddComponent<TransformComponent>();
            gt.Translation = { 10.0f, -0.25f, 10.0f };
            gt.Scale = { 40.0f, 0.5f, 40.0f };
            auto& gm = groundEnt.AddComponent<MeshInstance3D>();
            gm.AssetPath = "builtin://cube";
            gm.Color1 = { 0.55f, 0.58f, 0.60f, 1.0f };
            gm.PatternMode = 3;
            gm.HLODParticipation = HLODParticipationMode::Exclude;

            auto& stream = WorldStream::Attach(scene);
            WorldServices services{};
            services.Dispatch = [](auto job) { job(); };
            services.Read = [&](const WorldCellSpec& spec, uint64_t, uint64_t) -> WorldRead {
                LiveWorldCell cell{};
                std::string err;
                StaticHLOD proxy{};
                if (!WorldCellContainer::Decode(built.Files.at(spec.Path), cell, err)) {
                    return { WorldFailure::Corrupt, {}, err, {} };
                }
                auto data = std::make_shared<WorldProxyInput>();
                data->Key = key;
                data->Mesh = built.Files.at(cell.HLODAssetPath);
                if (!StaticHLODContainer::Decode(data->Mesh, proxy, err)) {
                    return { WorldFailure::Corrupt, {}, err, {} };
                }
                for (size_t i = 0u; i < 3u; ++i) {
                    data->Pages[i] = built.Files.at(proxy.PagePath(i));
                }
                return WorldRead{ {}, cell.Payload.SceneDeltaText, {}, std::move(data) };
            };
            ok &= Check(stream.Open(built.Manifest, services), std::string(tag) + ": Open HLOD stream");
            std::array src{ WorldSource{ 1u, { 10.0, 0.0, 10.0 } } };
            for (int i = 0; i < 8 && !stream.Ready(key); ++i) stream.Pump(src);
            ok &= Check(stream.Ready(key) && stream.ProxyFor(1) && stream.ProxyFor(2),
                        std::string(tag) + ": HLOD district resident with proxy");

            auto evalFrame = [&](double camZ, bool expectProxy, bool reset, std::vector<uint32_t>& outPx) {
                PerspectiveCamera cam(55.0f, 1.0f, 0.1f, 800.0f);
                const glm::dvec3 eye(10.0, 4.0, 10.0 + camZ);
                cam.SetPositionD(eye);
                cam.SetViewMatrix(glm::lookAt(glm::vec3(eye), glm::vec3(10.0f, 1.0f, 10.0f), glm::vec3(0, 1, 0)),
                                  glm::vec3(eye));
                SceneExtractionOptions opts{};
                opts.CameraOverride = &cam;
                opts.Settings = &visSettings;
                RenderWorld w = ExtractRenderWorld(scene, opts);
                if (w.CoverageReceipt) w.CoverageReceipt->Accept();
                const size_t proxyCount = static_cast<size_t>(std::count_if(w.Meshes.begin(), w.Meshes.end(),
                    [](const RenderMeshInstance& m) { return m.IsHLODProxy; }));
                const bool match = (proxyCount == (expectProxy ? 1u : 0u));
                const bool resOk = ResolveRenderWorldResources(w);
                renderer.RenderWorldView(w, cam, &colorRT, &depthRT, visSettings, nullptr, {}, reset);
                device.WaitIdle();
                std::vector<uint32_t> px;
                const bool renderOk = resOk && renderer.WasLastRenderSuccessful();
                const bool readOk = ReadbackFrameTexture(device, colorRT, px);
                if (!match || !renderOk || !readOk) {
                    std::cerr << "[DIAG] " << tag << " evalFrame(z=" << camZ << ", expectProxy=" << expectProxy
                              << ") meshes=" << w.Meshes.size() << " proxyCount=" << proxyCount
                              << " renderOk=" << renderOk << " readOk=" << readOk << "\n";
                }
                if (outPx.empty()) outPx = px;
                else outPx = std::move(px);
                return match && renderOk && readOk;
            };

            std::vector<uint32_t> pxWarm, pxProxy, pxReverse;
            // Warm proxy upload, then switch near->far->hold(nearEdge<=d<farEdge)->near
            ok &= Check(evalFrame(16.0, false, true, pxWarm), std::string(tag) + ": HLOD near detail frame");
            device.WaitIdle();
            ok &= Check(evalFrame(160.0, true, false, pxProxy), std::string(tag) + ": HLOD far proxy switch + shadow");
            ok &= Check(evalFrame(140.0, true, false, pxProxy), std::string(tag) + ": HLOD hysteresis preserves proxy");
            ok &= Check(evalFrame(16.0, false, false, pxReverse), std::string(tag) + ": HLOD reverse to detail");

            Entity ent1 = scene.GetEntityByUUID(UUID(1));
            ok &= Check(bool(ent1), std::string(tag) + ": Entity 1 exists for MaterialComponent override");
            if (ent1) {
                auto& mat = ent1.AddComponent<MaterialComponent>();
                mat.AlbedoColor = { 0.25f, 0.75f, 0.35f, 1.0f };
                mat.DisplacementMagnitude = 0.08f;
                mat.IsDynamicMaterialInstance = true;
                ok &= Check(evalFrame(160.0, false, false, pxReverse),
                            std::string(tag) + ": MaterialComponent edit keeps detail instead of stale HLOD proxy");
            }

            stream.Stop();
            device.WaitIdle();
            renderer.Shutdown();
            device.WaitIdle();
        }

        // =========================================================================
        // Test C: M49 Terrain Clipmap seam continuity across 256m cell & 16km LWC
        // =========================================================================
        {
            constexpr uint32_t kGrid = 128u;
            constexpr float kSpacing = 2.0f;
            constexpr float kSpan = static_cast<float>(kGrid - 1u) * kSpacing;
            std::vector<float> hData(kGrid * kGrid);
            std::vector<uint8_t> holeData(kGrid * kGrid, 0u);
            std::vector<uint8_t> sp0Data(kGrid * kGrid * 4u, 0u);
            std::vector<uint8_t> sp1Data(kGrid * kGrid * 4u, 0u);
            for (uint32_t z = 0u; z < kGrid; ++z) {
                for (uint32_t x = 0u; x < kGrid; ++x) {
                    const float wx = static_cast<float>(x) * kSpacing;
                    const float wz = static_cast<float>(z) * kSpacing;
                    hData[static_cast<size_t>(z) * kGrid + x] =
                        3.5f * std::sin(wx * 0.04f) * std::cos(wz * 0.04f) + 2.0f;
                    sp0Data[(static_cast<size_t>(z) * kGrid + x) * 4u + 0u] = 255u;
                }
            }
            const void* pH = hData.data(); const uint32_t pitchH = kGrid * 4u;
            const void* pHole = holeData.data(); const uint32_t pitchHole = kGrid;
            const void* pS0 = sp0Data.data(); const void* pS1 = sp1Data.data(); const uint32_t pitchS = kGrid * 4u;
            auto hmTex = CreateUploadedTex(RHITextureDesc::RenderTarget2D(kGrid, kGrid, RHITextureFormat::R32_FLOAT, "M52ClipH"), &pH, &pitchH, 1u);
            auto holeTex = CreateUploadedTex(RHITextureDesc::RenderTarget2D(kGrid, kGrid, RHITextureFormat::R8_UNORM, "M52ClipHole"), &pHole, &pitchHole, 1u);
            auto sp0Tex = CreateUploadedTex(RHITextureDesc::RenderTarget2D(kGrid, kGrid, RHITextureFormat::RGBA8_UNORM, "M52ClipS0"), &pS0, &pitchS, 1u);
            auto sp1Tex = CreateUploadedTex(RHITextureDesc::RenderTarget2D(kGrid, kGrid, RHITextureFormat::RGBA8_UNORM, "M52ClipS1"), &pS1, &pitchS, 1u);

            constexpr uint32_t kMat = 16u;
            constexpr uint32_t kLayers = 8u;
            std::array<std::vector<uint8_t>, 8> alb, nrm, orm;
            std::array<const void*, 8> pAlb{}, pNrm{}, pOrm{};
            std::array<uint32_t, 8> pitches{};
            for (uint32_t l = 0u; l < kLayers; ++l) {
                alb[l].assign(kMat * kMat * 4u, 255u);
                nrm[l].assign(kMat * kMat * 4u, 128u);
                orm[l].assign(kMat * kMat * 4u, 200u);
                for (size_t px = 0u; px < kMat * kMat; ++px) {
                    alb[l][px * 4u + 0u] = 74u;
                    alb[l][px * 4u + 1u] = 148u;
                    alb[l][px * 4u + 2u] = 62u;
                    nrm[l][px * 4u + 2u] = 255u;
                    orm[l][px * 4u + 2u] = 0u;
                }
                pAlb[l] = alb[l].data(); pNrm[l] = nrm[l].data(); pOrm[l] = orm[l].data();
                pitches[l] = kMat * 4u;
            }
            auto albArr = CreateUploadedTex(RHITextureDesc::Texture2DArray(kMat, kMat, kLayers, 1u, RHITextureFormat::RGBA8_UNORM, "M52ClipAlb"),
                                            pAlb.data(), pitches.data(), kLayers);
            auto nrmArr = CreateUploadedTex(RHITextureDesc::Texture2DArray(kMat, kMat, kLayers, 1u, RHITextureFormat::RGBA8_UNORM, "M52ClipNrm"),
                                            pNrm.data(), pitches.data(), kLayers);
            auto ormArr = CreateUploadedTex(RHITextureDesc::Texture2DArray(kMat, kMat, kLayers, 1u, RHITextureFormat::RGBA8_UNORM, "M52ClipOrm"),
                                            pOrm.data(), pitches.data(), kLayers);

            auto renderClip = [&](double originX, double originZ, uint64_t rev, std::vector<uint32_t>& outPx) {
                RHISceneRenderer lwcRen;
                if (!lwcRen.Init(device, false)) return false;
                RenderWorld w{};
                w.HasViewOrigin = (originX != 0.0 || originZ != 0.0);
                w.ViewOriginD = { originX, 0.0, originZ };
                w.HasPrevViewOrigin = w.HasViewOrigin;
                w.PrevViewOriginD = w.ViewOriginD;
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(0.45f, 0.85f, 0.25f));
                sun.Intensity = 3.0f;
                sun.AmbientIntensity = 0.45f;
                sun.CastsShadows = true;
                w.DirectionalLight = sun;

                RenderTerrainClipmap tc{};
                tc.OwnerId = 1ull; tc.ClipmapId = 10ull; tc.EntityHandle = 100ull; tc.ContentRevision = rev;
                tc.Flags = RenderTerrainClipmapFlagVisible | RenderTerrainClipmapFlagCastsShadows;
                tc.ClipmapRings = 8u;
                tc.AbsOriginD = { originX, 0.0, originZ };
                tc.BoundsMin = { 0.0f, -6.0f, 0.0f };
                tc.BoundsMax = { kSpan, 12.0f, kSpan };
                tc.SpacingMeters = kSpacing;
                tc.BaseCellMeters = 1.0f;
                tc.ClipmapRadiusMeters = 16384.0f;
                tc.MinHeightMeters = -6.0f; tc.MaxHeightMeters = 12.0f;
                tc.AtlasTexWidth = kGrid; tc.AtlasTexHeight = kGrid; tc.LayerCount = kLayers;
                tc.HeightmapAtlasTex = hmTex; tc.HoleMaskTex = holeTex;
                tc.Splat0AtlasTex = sp0Tex; tc.Splat1AtlasTex = sp1Tex;
                tc.AlbedoArrayTex = albArr; tc.NormalArrayTex = nrmArr; tc.ORMArrayTex = ormArr;
                w.TerrainClipmaps.push_back(tc);

                PerspectiveCamera cam(55.0f, 1.0f, 0.25f, 2000.0f);
                const glm::dvec3 eye(originX + 128.0, 26.0, originZ + 72.0);
                const glm::dvec3 target(originX + 128.0, 2.0, originZ + 132.0);
                cam.SetPositionD(eye);
                cam.SetViewMatrix(glm::lookAt(glm::vec3(eye - w.ViewOriginD), glm::vec3(target - w.ViewOriginD), glm::vec3(0, 1, 0)),
                                  glm::vec3(eye));
                bool renderOk = true;
                for (int f = 0; f < 4; ++f) {
                    lwcRen.RenderWorldView(w, cam, &colorRT, &depthRT, visSettings, nullptr, {}, f == 0);
                    device.WaitIdle();
                    renderOk &= lwcRen.WasLastRenderSuccessful();
                }
                const bool readOk = ReadbackFrameTexture(device, colorRT, outPx);
                lwcRen.Shutdown();
                device.WaitIdle();
                return renderOk && readOk;
            };

            std::vector<uint32_t> px0, px256, px16k;
            ok &= Check(renderClip(0.0, 0.0, 1ull, px0) &&
                        renderClip(256.0, 0.0, 2ull, px256) &&
                        renderClip(16000.0, 16000.0, 3ull, px16k),
                        std::string(tag) + ": M49 clipmap cell-boundary and 16km LWC renders");
            const double psnr256 = ComputePSNR(px0, px256);
            const double psnr16k = ComputePSNR(px0, px16k);
            std::cout << "[INFO] " << tag << " ClipmapSeam PSNR(0 vs 256m)=" << psnr256
                      << " dB, PSNR(0 vs 16000m)=" << psnr16k << " dB\n";
            ok &= Check(psnr256 >= 45.0 && psnr16k >= 45.0,
                        std::string(tag) + ": M49 clipmap cell-boundary PSNR must be >= 45 dB");
        }

        const auto finalEnd = RHIBindlessRegistry::Get().GetDiagnostics();
        ok &= Check(finalEnd.ActiveMaterials == bindlessBaseline.ActiveMaterials &&
                    finalEnd.ActiveTextures2D == bindlessBaseline.ActiveTextures2D &&
                    finalEnd.ActiveParamBlocks == bindlessBaseline.ActiveParamBlocks &&
                    finalEnd.DeferredPendingRetirements == 0ull &&
                    finalEnd.StaleHandleLookups == 0ull,
                    std::string(tag) + ": Final bindless teardown clean with zero leaks");
        const uint64_t valEnd = GetRHIValidationErrorCount();
        ok &= Check(valEnd == valStart,
                    std::string(tag) + ": RHI validation error count remained zero");
        return ok;
    }

    bool RunGPUChecks() {
        bool ok = true;
        ok &= RunBackendGPU(RHIType::Direct3D12, "Direct3D12");
        ok &= RunBackendGPU(RHIType::Vulkan, "Vulkan");
        if (ok) {
            std::cout << "[PASS] M52StreamingResidencyTests GPU checks passed.\n";
        }
        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    bool runCPU = true;
    bool runGPU = true;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") runGPU = false;
        else if (arg == "--gpu") runCPU = false;
    }
    bool ok = true;
    if (runCPU) ok &= RunCPUChecks();
    if (runGPU) ok &= RunGPUChecks();
    return ok ? 0 : 1;
}
