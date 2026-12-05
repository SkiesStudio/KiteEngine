#include <Kite/DecalComponents.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/ViewRequest.hpp>
#include <Kite/VirtualShadowMapData.hpp>
#include <Kite/VirtualShadowMapManager.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

    bool Check(bool condition, const std::string& message) {
        if (!condition) {
            std::cerr << "[FAIL] " << message << "\n";
            return false;
        }
        return true;
    }

    void WriteTextFile(const std::filesystem::path& path, const std::string& content) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream f(path, std::ios::binary);
        f << content;
    }

    std::shared_ptr<Kite::RHI::RHIMaterial> MakeMat(const char* name,
                                                    const glm::vec4& color,
                                                    float rough = 0.5f,
                                                    float metal = 0.0f) {
        Kite::RHI::RHIMaterialDesc md{};
        md.Name = name;
        md.ShadingModel = Kite::RHI::RHIShadingModel::SolidColor;
        md.BaseColor = color;
        md.Roughness = rough;
        md.Metallic = metal;
        return std::make_shared<Kite::RHI::RHIMaterial>(md);
    }

    bool RunBackendTests(Kite::RHI::RHIType backend, const std::filesystem::path& scratchDir) {
        using namespace Kite;
        const char* tag = (backend == RHI::RHIType::Vulkan) ? "Vulkan" : "Direct3D12";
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

        bool ok = true;
        ok &= Check(device.GetCapabilities().SupportsR32UIntStorageAtomics,
                    std::string(tag) + ": Device must probe SupportsR32UIntStorageAtomics == true");

        constexpr uint64_t kPoolBytes = 64ull * 1024ull * 1024ull;
        auto& memReg = MemoryTelemetryRegistry::Get();
        const uint64_t baselinePoolBytes = memReg.GetDomainStats(MemoryDomain::VSMPhysicalPagePool).CurrentBytes;

        {
            RHISceneRenderer renderer;
            if (!renderer.Init(device, false)) {
                return Check(false, std::string(tag) + ": RHISceneRenderer::Init failed.");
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
            RHI::RHITexture col, dep, col2, dep2;
            auto makeColorDesc = [](const char* name) {
                auto d = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, name);
                d.Usage = d.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
                return d;
            };
            if (!col.Init(makeColorDesc("M29VSMCol")) ||
                !dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M29VSMDep")) ||
                !col2.Init(makeColorDesc("M29VSMCol2")) ||
                !dep2.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M29VSMDep2"))) {
                return Check(false, std::string(tag) + ": Render targets init failed.");
            }

            auto makeViewTargets = [](RHI::RHITexture* c, RHI::RHITexture* d) {
                auto vt = std::make_shared<RHI::RHIViewTargets>();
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
                return vt->Configure(vtDesc, c, d) ? vt : nullptr;
            };
            auto viewTargets = makeViewTargets(&col, &dep);
            auto secondaryViewTargets = makeViewTargets(&col2, &dep2);
            if (!viewTargets || !secondaryViewTargets) {
                return Check(false, std::string(tag) + ": RHIViewTargets::Configure failed.");
            }

            const std::filesystem::path decalMatPath = scratchDir / "vsm_decal_red.kitemat";
            WriteTextFile(decalMatPath,
                "MaterialAsset:\n"
                "  AlbedoColor: [0.90, 0.15, 0.10, 1.0]\n"
                "  Roughness: 0.40\n"
                "  Metallic: 0.0\n");

            auto cube = RHI::RHIMesh::CreateCube(1.0f);
            auto cubeView = cube ? cube->CaptureView() : nullptr;
            if (!cube || !cubeView) {
                return Check(false, std::string(tag) + ": Failed creating cube test mesh.");
            }
            auto floorMat = MakeMat("M29FloorMat", { 0.65f, 0.65f, 0.65f, 1.0f }, 0.4f, 0.0f);

            RenderWorld world{};
            {
                RenderDirectionalLight sun{};
                sun.Direction = glm::normalize(glm::vec3(0.35f, 1.0f, 0.45f));
                sun.Color = { 1.0f, 1.0f, 1.0f };
                sun.Intensity = 2.0f;
                sun.CastsShadows = true;
                sun.MaxShadowDistance = 150.0f;
                world.DirectionalLight = sun;

                RenderSpotLight spot{};
                spot.Position = { 0.0f, 3.0f, -1.5f };
                spot.Direction = { 0.0f, -1.0f, -0.35f };
                spot.Range = 24.0f;
                spot.OuterAngle = 45.0f;
                spot.Shadows.CastShadows = true;
                world.SpotLights.push_back(spot);

                RenderPointLight point{};
                point.Position = { 0.5f, 1.5f, -2.0f };
                point.Radius = 15.0f;
                point.Shadows.CastShadows = true;
                world.PointLights.push_back(point);

                RenderMeshInstance floor{};
                floor.EntityID = 101u;
                floor.StableUUID = 101ull;
                floor.NativeMesh = cube;
                floor.NativeView = cubeView;
                floor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -1.0f, -3.0f }), { 8.0f, 0.5f, 8.0f });
                floor.PrevWorldTransform = floor.WorldTransform;
                floor.Material.RHIMaterialAsset = floorMat;
                floor.Material.AlbedoColor = floorMat->GetDesc().BaseColor;
                floor.Material.Roughness = 0.4f;
                world.Meshes.push_back(std::move(floor));

                RenderMeshInstance caster{};
                caster.EntityID = 102u;
                caster.StableUUID = 102ull;
                caster.NativeMesh = cube;
                caster.NativeView = cubeView;
                caster.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -3.0f });
                caster.PrevWorldTransform = caster.WorldTransform;
                caster.Material.RHIMaterialAsset = floorMat;
                caster.Material.AlbedoColor = floorMat->GetDesc().BaseColor;
                caster.Material.Roughness = 0.4f;
                world.Meshes.push_back(std::move(caster));
            }

            PerspectiveCamera cam;
            cam.SetPosition({ 0.0f, 1.2f, 2.2f });
            cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

            SceneRenderSettings settings{};
            settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
            settings.EnableClusteredLighting = true;
            settings.EnableBindlessMaterials = true;
            settings.EnableShadows = true;
            settings.EnableVirtualShadowMaps = true;
            settings.VSMDirectionalClipmapCount = 4u;
            settings.VSMClipmap0WorldExtent = 16.0f;
            settings.VSMPhysicalPoolBudgetMB = 64u;
            settings.EnableSkybox = false;
            settings.EnableDecals = false;
            settings.EnableTAA = false;

            // 1. Non-decal VSM + ForwardDepthPrepass -> VSMMarkPages
            for (int f = 0; f < 3; ++f) {
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, f == 0);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + ": Non-decal VSM frame must succeed");
            }

            const auto& route1 = renderer.GetLastEffectiveViewRoute();
            ok &= Check(route1.ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps &&
                        route1.ForwardDepthPrepassRequired,
                        std::string(tag) + ": Non-decal VSM must resolve VirtualShadowMaps + ForwardDepthPrepassRequired");

            const auto mainTele = renderer.GetVSMTelemetryForView(0ull);
            std::cout << "[DIAG] " << tag
                      << " Active=" << mainTele.Active
                      << " Dir=" << mainTele.ActiveDirectionalClipmaps
                      << " Loc=" << mainTele.ActiveLocalVSMViews
                      << " MarkDir=" << mainTele.MarkedDirectionalPagesGPU
                      << " MarkLoc=" << mainTele.MarkedLocalPagesGPU
                      << " Req=" << mainTele.RequestedPagesThisFrame
                      << " Reused=" << mainTele.CachedPagesReused
                      << " Alloc=" << mainTele.PhysicalPagesAllocated
                      << " Overflow=" << mainTele.OverflowDowngradedPages
                      << " HitRate=" << mainTele.CacheHitRate
                      << " Dirty=" << mainTele.DirtyPagesInvalidated
                      << "\n";
            const bool mainTeleOk = mainTele.Active &&
                                    mainTele.ActiveDirectionalClipmaps == 4u &&
                                    mainTele.ActiveLocalVSMViews == 7u &&
                                    mainTele.MarkedDirectionalPagesGPU > 0u &&
                                    mainTele.MarkedLocalPagesGPU > 0u &&
                                    mainTele.PhysicalPagesAllocated > 0u &&
                                    mainTele.CacheHitRate >= 0.90f &&
                                    mainTele.DirtyPagesInvalidated == 0u;
            ok &= Check(mainTeleOk,
                        std::string(tag) + ": VSMMarkPages + static VSMPageCache must reuse >= 90% pages with 0 dirty pages by frame 3");
            ok &= Check(memReg.GetDomainStats(MemoryDomain::VSMPhysicalPagePool).CurrentBytes == baselinePoolBytes + kPoolBytes,
                        std::string(tag) + ": Main view VSM pool must report 64 MB telemetry");

            // 1b. Verify GPU dirty-tile Standard-Z clear (0x3F800000u) + DirtyPyramid clean/dirty flags + VSMClusterCull + Edit-Mode move + VPAG upgrade
            if (auto* vsmMgr = renderer.GetVSMManagerForTest(0ull)) {
                std::vector<uint32_t> cleanRoots;
                bool anyCleanDirty = false;
                const bool cleanPyrOk = vsmMgr->ReadbackDirtyPyramidRootFlagsForTest(cleanRoots) && !cleanRoots.empty();
                for (uint32_t f : cleanRoots) {
                    if (f != 0u) anyCleanDirty = true;
                }
                VSMCullTelemetry cleanCull{};
                const bool cleanCullOk = renderer.ReadbackLastVSMCullTelemetryForTest(cleanCull);
                ok &= Check(cleanPyrOk && !anyCleanDirty && cleanCullOk &&
                            cleanCull.SWBinnedTiles == 0u && cleanCull.HWBinnedTiles == 0u,
                            std::string(tag) + ": VSMDirtyPyramid mip7 roots & VSMClusterCull bins must be 0 on clean static frame 3");

                const auto& pt = vsmMgr->GetCPUPageTable();
                uint32_t sampleTileIdx = kVSMInvalidPageIndex;
                for (uint32_t entry : pt) {
                    if (VSMIsPageMapped(entry)) {
                        sampleTileIdx = VSMGetPhysicalPageIndex(entry);
                        break;
                    }
                }
                std::vector<uint32_t> clearedTexels;
                ok &= Check(sampleTileIdx != kVSMInvalidPageIndex &&
                            vsmMgr->ReadbackPhysicalTileForTest(sampleTileIdx, clearedTexels) &&
                            clearedTexels.size() == kVSMPageSizeTexels * kVSMPageSizeTexels &&
                            clearedTexels[0] == kVSMStandardZClearUInt &&
                            clearedTexels[clearedTexels.size() / 2u] == kVSMStandardZClearUInt &&
                            clearedTexels.back() == kVSMStandardZClearUInt,
                            std::string(tag) + ": CSClearDirtyTiles must clear physical tiles to 0x3F800000u (Standard-Z 1.0f)");

                // Edit-Mode caster move (HasMotionHistory == false, WorldTransform changed)
                world.Meshes[1].WorldTransform = glm::translate(glm::mat4(1.0f), { 2.5f, 0.0f, -3.0f });
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
                std::vector<uint32_t> moveRoots;
                bool anyMoveDirty = false;
                const bool movePyrOk = vsmMgr->ReadbackDirtyPyramidRootFlagsForTest(moveRoots);
                for (uint32_t f : moveRoots) {
                    if (f != 0u) anyMoveDirty = true;
                }
                VSMCullTelemetry moveCull{};
                const bool moveCullOk = renderer.ReadbackLastVSMCullTelemetryForTest(moveCull);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                            vsmMgr->GetLastInvalidationSummary().MovedOrResizedCasters >= 1u &&
                            vsmMgr->GetTelemetry().DirtyPagesInvalidated > 0u &&
                            movePyrOk && anyMoveDirty && moveCullOk &&
                            (moveCull.SWBinnedTiles + moveCull.HWBinnedTiles) > 0u &&
                            moveCull.SWBinnedTiles <= kVSMMaxTileBins &&
                            moveCull.HWBinnedTiles <= kVSMMaxTileBins,
                            std::string(tag) + ": Edit-Mode caster move must invalidate cached VSM pages and bin dirty shadow tiles");

                // VPAG page upgrade invalidation hook
                vsmMgr->NotifyVPAGPageUpgraded({ 1.5f, -1.0f, -4.0f }, { 3.5f, 1.0f, -2.0f });
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
                std::vector<uint32_t> vpagRoots;
                bool anyVpagDirty = false;
                const bool vpagPyrOk = vsmMgr->ReadbackDirtyPyramidRootFlagsForTest(vpagRoots);
                for (uint32_t f : vpagRoots) {
                    if (f != 0u) anyVpagDirty = true;
                }
                VSMCullTelemetry vpagCull{};
                const bool vpagCullOk = renderer.ReadbackLastVSMCullTelemetryForTest(vpagCull);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                            vsmMgr->GetLastInvalidationSummary().VPAGUpgradesApplied == 1u &&
                            vsmMgr->GetTelemetry().DirtyPagesInvalidated > 0u &&
                            vpagPyrOk && anyVpagDirty && vpagCullOk &&
                            (vpagCull.SWBinnedTiles + vpagCull.HWBinnedTiles) > 0u,
                            std::string(tag) + ": NotifyVPAGPageUpgraded must invalidate overlapping VSM pages and bin dirty shadow tiles");

                // 1c. Verify 32-bit InterlockedMin compute SW raster writes valid Standard-Z depths into dirty physical tiles
                const float prevSWThresh = settings.NaniteSWThresholdPx;
                settings.NaniteSWThresholdPx = 32.0f;
                world.Meshes[1].WorldTransform = glm::translate(glm::mat4(1.0f), { 1.5f, 0.0f, -3.0f });
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
                VSMCullTelemetry swCull{};
                const bool swCullOk = renderer.ReadbackLastVSMCullTelemetryForTest(swCull);
                bool foundRasterizedTexel = false;
                uint32_t rasterizedTexelCount = 0u;
                const auto& dirtyTiles = vsmMgr->GetDirtyPhysicalTiles();
                std::vector<uint32_t> tileTexels;
                for (uint32_t tileIdx : dirtyTiles) {
                    if (vsmMgr->ReadbackPhysicalTileForTest(tileIdx, tileTexels)) {
                        for (uint32_t d : tileTexels) {
                            if (d > 0u && d < kVSMStandardZClearUInt) {
                                foundRasterizedTexel = true;
                                ++rasterizedTexelCount;
                            }
                        }
                    }
                    if (foundRasterizedTexel) break;
                }
                settings.NaniteSWThresholdPx = prevSWThresh;
                const bool swOk = device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                                  swCullOk && swCull.SWBinnedTiles > 0u && foundRasterizedTexel;
                if (!swOk) {
                    std::cout << "[DIAG-SW] " << tag
                              << " SWBins=" << swCull.SWBinnedTiles
                              << " HWBins=" << swCull.HWBinnedTiles
                              << " Survived=" << swCull.SurvivedClusters
                              << " DirtyTiles=" << dirtyTiles.size()
                              << " RasterizedTexels=" << rasterizedTexelCount << "\n";
                }
                ok &= Check(swOk,
                            std::string(tag) + ": VSMClusterRasterSW must write Standard-Z depths (0 < d < 1.0) into dirty physical tiles");
            } else {
                ok &= Check(false, std::string(tag) + ": Main view VSMManager must exist");
            }

            // 2. Decal + VSM parity (ForwardDepthPrepass skipped; PreOpaqueReceiverPrep populates depth)
            settings.EnableDecals = true;
            RenderDecalVolume decal{};
            decal.EntityID = 201u;
            decal.StableUUID = 201ull;
            decal.MaterialPath = decalMatPath.generic_string();
            decal.LayerMask = 0xFFFFFFFFu;
            decal.ChannelMask = DecalChannelMask::BaseColor;
            decal.AffectStaticMeshes = true;
            decal.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, -0.5f, -3.0f }) *
                                   glm::scale(glm::mat4(1.0f), { 4.0f, 3.0f, 4.0f });
            decal.WorldToLocal = glm::inverse(decal.WorldTransform);
            decal.BoundsCenter = { 0.0f, -0.5f, -3.0f };
            decal.BoundsRadius = 3.5f;
            world.Decals = { decal };

            for (int f = 0; f < 2; ++f) {
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + ": Decal + VSM frame must succeed");
            }
            const auto& route2 = renderer.GetLastEffectiveViewRoute();
            ok &= Check(route2.ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps &&
                        route2.DecalRoute == EffectiveDecalRoute::NativeDBuffer &&
                        !route2.ForwardDepthPrepassRequired,
                        std::string(tag) + ": Decal + VSM must reuse NativeDBuffer prepass instead of ForwardDepthPrepass");
            const auto decalVsmTele = renderer.GetVSMTelemetryForView(0ull);
            ok &= Check(decalVsmTele.MarkedDirectionalPagesGPU > 0u && decalVsmTele.MarkedLocalPagesGPU > 0u,
                        std::string(tag) + ": Decal + VSM must continue marking pages from SceneDepth");

            // 3. Multi-view isolation & RetireView cleanup
            settings.EnableDecals = false;
            world.Decals.clear();
            renderer.RenderWorldView(
                world, cam, &col2, &dep2, settings, nullptr, secondaryViewTargets, true, RenderViewKind::AssetPreview);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": AssetPreview render must succeed");
            ok &= Check(renderer.GetLastEffectiveViewRoute().ShadowRoute == EffectiveShadowRoute::M23CascadedAndLocal &&
                        renderer.GetVSMViewManagerCountForTest() == 1u,
                        std::string(tag) + ": AssetPreview must route to M23 shadows and not allocate a VSM manager");

            RenderViewOverrides secOverrides{};
            secOverrides.ViewInstanceKey = 42ull;
            renderer.RenderWorldView(
                world, cam, &col2, &dep2, settings, nullptr, secondaryViewTargets, true,
                RenderViewKind::SecondaryCamera, 1.0f / 60.0f, &secOverrides);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                        std::string(tag) + ": Isolated SecondaryCamera VSM render must succeed");
            ok &= Check(renderer.GetLastEffectiveViewRoute().ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps &&
                        renderer.GetVSMViewManagerCountForTest() == 2u &&
                        memReg.GetDomainStats(MemoryDomain::VSMPhysicalPagePool).CurrentBytes == baselinePoolBytes + (2ull * kPoolBytes),
                        std::string(tag) + ": Isolated SecondaryCamera must allocate a separate 64 MB VSM manager");

            renderer.RetireView(42ull);
            ok &= Check(renderer.GetVSMViewManagerCountForTest() == 1u &&
                        memReg.GetDomainStats(MemoryDomain::VSMPhysicalPagePool).CurrentBytes == baselinePoolBytes + kPoolBytes,
                        std::string(tag) + ": RetireView(42) must destroy secondary VSM manager and release 64 MB");

            ok &= Check(!device.GetFirstError().has_value(),
                        std::string(tag) + ": Zero RHI validation errors allowed");
        }

        ok &= Check(memReg.GetDomainStats(MemoryDomain::VSMPhysicalPagePool).CurrentBytes == baselinePoolBytes,
                    std::string(tag) + ": Renderer Shutdown must release all VSM pool telemetry bytes");
        return ok;
    }

} // namespace

int main() {
    Kite::RegisterCoreEngineSubsystems();
    auto& subsystems = Kite::EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }

    std::error_code ec;
    const std::filesystem::path scratch =
        std::filesystem::temp_directory_path(ec) / "kite_m29_vsm_tests";
    std::filesystem::remove_all(scratch, ec);
    std::filesystem::create_directories(scratch, ec);

    bool ok = true;
    ok &= RunBackendTests(Kite::RHI::RHIType::Direct3D12, scratch);
    ok &= RunBackendTests(Kite::RHI::RHIType::Vulkan, scratch);

    std::filesystem::remove_all(scratch, ec);
    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM29VSMTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM29VSMTests PASSED\n";
    return 0;
}
