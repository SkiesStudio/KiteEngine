#include <Kite/AssetSerializer.hpp>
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
#include <Kite/StaticClusterDAG.hpp>
#include "Test_MinimalRenderSettings.hpp"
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

#include <algorithm>
#include <cmath>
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

    Kite::RHI::RHIResourceLayout FromNRILayout(nri::Layout layout) {
        using Kite::RHI::RHIResourceLayout;
        switch (layout) {
            case nri::Layout::COLOR_ATTACHMENT:        return RHIResourceLayout::ColorAttachment;
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT:return RHIResourceLayout::DepthStencilWrite;
            case nri::Layout::DEPTH_STENCIL_READONLY:  return RHIResourceLayout::DepthStencilRead;
            case nri::Layout::SHADER_RESOURCE:         return RHIResourceLayout::ShaderResource;
            case nri::Layout::SHADER_RESOURCE_STORAGE: return RHIResourceLayout::ShaderResourceStorage;
            case nri::Layout::COPY_SOURCE:             return RHIResourceLayout::CopySource;
            case nri::Layout::COPY_DESTINATION:        return RHIResourceLayout::CopyDest;
            case nri::Layout::RESOLVE_SOURCE:          return RHIResourceLayout::ResolveSource;
            case nri::Layout::RESOLVE_DESTINATION:     return RHIResourceLayout::ResolveDest;
            case nri::Layout::PRESENT:                 return RHIResourceLayout::Present;
            default:                                   return RHIResourceLayout::Undefined;
        }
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

            auto readbackColorPixels = [&](std::vector<uint32_t>& outPixels) {
                outPixels.clear();
                const auto colLease = device.GetResources().AcquireNative(col.GetNative());
                const auto colState = colLease
                    ? device.GetResources().GetTextureState(colLease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
                    : std::nullopt;
                const RHI::RHIResourceLayout curLayout = colState.has_value()
                    ? FromNRILayout(colState->layout)
                    : RHI::RHIResourceLayout::ShaderResource;
                const uint64_t rowPitch = static_cast<uint64_t>(kW) * sizeof(uint32_t);
                const uint64_t byteSize = rowPitch * kH;
                RHI::RHIBuffer rb;
                RHI::RHIBufferDesc rbDesc{};
                rbDesc.Size = byteSize;
                rbDesc.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
                rbDesc.DebugName = "M29VSMColorReadback";
                if (!rb.Init(rbDesc)) {
                    return;
                }
                RHI::RHICommandBuffer cmd;
                if (cmd.Init(device.GetGraphicsQueue()) && cmd.Begin()) {
                    cmd.KeepAlive(col.AcquireLease());
                    cmd.KeepAlive(rb.AcquireLease());
                    if (curLayout != RHI::RHIResourceLayout::CopySource) {
                        cmd.TransitionTexture(col.GetNative(), curLayout, RHI::RHIResourceLayout::CopySource);
                    }
                    nri::TextureDataLayoutDesc dl{};
                    dl.rowPitch = static_cast<uint32_t>(rowPitch);
                    dl.slicePitch = static_cast<uint32_t>(byteSize);
                    nri::TextureRegionDesc region{};
                    region.width = static_cast<nri::Dim_t>(kW);
                    region.height = static_cast<nri::Dim_t>(kH);
                    region.depth = 1u;
                    cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *col.GetNative(), region);
                    if (curLayout != RHI::RHIResourceLayout::CopySource) {
                        cmd.TransitionTexture(col.GetNative(), RHI::RHIResourceLayout::CopySource, curLayout);
                    }
                    cmd.End();
                    if (cmd.Submit() && device.WaitIdle()) {
                        if (const auto* mapped = static_cast<const uint32_t*>(rb.Map())) {
                            outPixels.assign(mapped, mapped + (static_cast<size_t>(kW) * kH));
                            rb.Unmap();
                        }
                    }
                }
            };

            auto samplePatchLuma = [&](const std::vector<uint32_t>& colorPixels,
                                       const PerspectiveCamera& probeCam,
                                       const glm::vec3& wp,
                                       int& outPx,
                                       int& outPy) -> float {
                const glm::vec4 clip = probeCam.GetViewProjectionMatrixZO() * glm::vec4(wp, 1.0f);
                if (clip.w <= 1e-5f) return -1.0f;
                const glm::vec3 ndc = glm::vec3(clip) / clip.w;
                outPx = std::clamp(static_cast<int>((ndc.x * 0.5f + 0.5f) * static_cast<float>(kW)), 1, static_cast<int>(kW) - 2);
                outPy = std::clamp(static_cast<int>((0.5f - ndc.y * 0.5f) * static_cast<float>(kH)), 1, static_cast<int>(kH) - 2);
                if (colorPixels.size() < static_cast<size_t>(kW) * kH) return -1.0f;
                float lumaSum = 0.0f;
                int count = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const uint32_t rgba = colorPixels[static_cast<size_t>(outPy + dy) * kW + static_cast<size_t>(outPx + dx)];
                        const float r = static_cast<float>((rgba >> 0u) & 0xFFu) / 255.0f;
                        const float g = static_cast<float>((rgba >> 8u) & 0xFFu) / 255.0f;
                        const float b = static_cast<float>((rgba >> 16u) & 0xFFu) / 255.0f;
                        lumaSum += 0.2126f * r + 0.7152f * g + 0.0722f * b;
                        ++count;
                    }
                }
                return count > 0 ? (lumaSum / static_cast<float>(count)) : -1.0f;
            };

            const std::filesystem::path decalMatPath = scratchDir / "vsm_decal_red.kiteasset";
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

                RenderMeshRecord cubeRec{};
                cubeRec.NativeMesh = cube;
                cubeRec.NativeView = cubeView;
                RenderMaterialRecord floorMatRec{};
                floorMatRec.RHIMaterialAsset = floorMat;
                floorMatRec.AlbedoColor = floorMat->GetDesc().BaseColor;
                floorMatRec.Roughness = 0.4f;

                RenderMeshInstance floor{};
                floor.EntityID = 101u;
                floor.StableUUID = 101ull;
                floor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -1.0f, -3.0f }), { 8.0f, 0.5f, 8.0f });
                floor.PrevWorldTransform = floor.WorldTransform;
                world.EmplaceMeshInstance(floor, cubeRec, floorMatRec);

                RenderMeshInstance caster{};
                caster.EntityID = 102u;
                caster.StableUUID = 102ull;
                caster.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -3.0f });
                caster.PrevWorldTransform = caster.WorldTransform;
                world.EmplaceMeshInstance(caster, cubeRec, floorMatRec);
            }

            PerspectiveCamera cam;
            cam.SetPosition({ 0.0f, 1.2f, 2.2f });
            cam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

            SceneRenderSettings settings = Kite::TestSupport::MakeMinimalRenderSettings();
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

                // 1d. Verify UAV-only HW VSM MeshShader path + space9 Cutout alpha-test + WPO + CSFinalizePageTable
                auto cutoutTex = std::make_shared<RHI::RHITexture>();
                RHI::RHITextureDesc ctd{};
                ctd.Width = 16u;
                ctd.Height = 16u;
                ctd.Format = RHI::RHITextureFormat::RGBA8_UNORM;
                ctd.Usage = RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopyDest;
                ctd.DebugName = "M29CutoutTestAlbedo";
                ok &= Check(cutoutTex->Init(ctd), std::string(tag) + ": Cutout albedo texture init must succeed");
                {
                    std::vector<uint8_t> rgba(16u * 16u * 4u, 255u);
                    for (uint32_t y = 0u; y < 16u; ++y) {
                        for (uint32_t x = 8u; x < 16u; ++x) {
                            const size_t idx = (y * 16u + x) * 4u;
                            rgba[idx + 3u] = 0u; // Alpha hole on U >= 0.5
                        }
                    }
                    nri::TextureSubresourceUploadDesc sub{};
                    sub.slices = rgba.data();
                    sub.sliceNum = 1u;
                    sub.rowPitch = 16u * 4u;
                    sub.slicePitch = 16u * 16u * 4u;
                    nri::TextureUploadDesc up{};
                    up.subresources = &sub;
                    up.texture = cutoutTex->GetNative();
                    up.planes = nri::PlaneBits::COLOR;
                    up.after.access = nri::AccessBits::SHADER_RESOURCE;
                    up.after.layout = nri::Layout::SHADER_RESOURCE;
                    up.after.stages = nri::StageBits::FRAGMENT_SHADER | nri::StageBits::COMPUTE_SHADER;
                    ok &= Check(device.UploadData(&up, 1u, nullptr, 0u) == nri::Result::SUCCESS,
                                std::string(tag) + ": Cutout albedo upload must succeed");
                }
                RHI::RHIMaterialDesc cutoutDesc{};
                cutoutDesc.Name = "M29CutoutMat";
                cutoutDesc.SurfaceType = SurfaceType::Cutout;
                cutoutDesc.CullMode = CullMode::None;
                cutoutDesc.AlphaCutoff = 0.5f;
                cutoutDesc.ShadingModel = RHI::RHIShadingModel::TexturedPBR;
                cutoutDesc.BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f };
                auto cutoutMat = std::make_shared<RHI::RHIMaterial>(cutoutDesc);
                cutoutMat->SetAlbedoTexture(cutoutTex, "cutout_albedo");

                RenderMeshInstance cutoutCaster{};
                cutoutCaster.EntityID = 103u;
                cutoutCaster.StableUUID = 103ull;
                cutoutCaster.WorldTransform = glm::scale(
                    glm::translate(glm::mat4(1.0f), { -1.4f, 0.25f, -3.2f }), { 2.5f, 2.5f, 2.5f });
                cutoutCaster.PrevWorldTransform = cutoutCaster.WorldTransform;
                cutoutCaster.MaxWPOExtent = 0.15f;
                RenderMeshRecord cutoutMeshRec{};
                cutoutMeshRec.NativeMesh = cube;
                cutoutMeshRec.NativeView = cubeView;
                RenderMaterialRecord cutoutMatRec{};
                cutoutMatRec.RHIMaterialAsset = cutoutMat;
                cutoutMatRec.AlbedoColor = cutoutDesc.BaseColor;
                world.EmplaceMeshInstance(cutoutCaster, cutoutMeshRec, cutoutMatRec);
                world.SceneTime = 0.8f;

                renderer.SetForceVSMHWIndexedFallbackForTest(false);
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
                VSMCullTelemetry hwMeshCull{};
                const bool hwMeshCullOk = renderer.ReadbackLastVSMCullTelemetryForTest(hwMeshCull);
                uint32_t hwMeshSolidCount = 0u;
                uint32_t hwMeshClearCount = 0u;
                for (uint32_t tileIdx : vsmMgr->GetDirtyPhysicalTiles()) {
                    if (vsmMgr->ReadbackPhysicalTileForTest(tileIdx, tileTexels)) {
                        for (uint32_t d : tileTexels) {
                            if (d > 0u && d < kVSMStandardZClearUInt) ++hwMeshSolidCount;
                            else if (d == kVSMStandardZClearUInt) ++hwMeshClearCount;
                        }
                    }
                }
                std::vector<uint32_t> gpuPT;
                bool gpuPTFinalized = vsmMgr->ReadbackPageTableForTest(gpuPT) && !gpuPT.empty();
                uint32_t gpuMappedCount = 0u;
                uint32_t gpuDirtyRemainCount = 0u;
                for (uint32_t e : gpuPT) {
                    if (VSMIsPageMapped(e)) {
                        ++gpuMappedCount;
                        if ((e & kVSMPageFlagDirty) != 0u || (e & kVSMPageFlagValid) == 0u) {
                            ++gpuDirtyRemainCount;
                        }
                    }
                }
                const bool hwMeshOk = device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                                      hwMeshCullOk && hwMeshCull.HWBinnedTiles > 0u &&
                                      hwMeshSolidCount > 0u && hwMeshClearCount > 0u &&
                                      gpuPTFinalized && gpuMappedCount > 0u && gpuDirtyRemainCount == 0u;
                if (!hwMeshOk) {
                    std::cout << "[DIAG-HW-MS] " << tag
                              << " HWBins=" << hwMeshCull.HWBinnedTiles
                              << " Solid=" << hwMeshSolidCount
                              << " Clear=" << hwMeshClearCount
                              << " GPUMapped=" << gpuMappedCount
                              << " GPUDirtyRemain=" << gpuDirtyRemainCount << "\n";
                }
                ok &= Check(hwMeshOk,
                            std::string(tag) + ": HW MeshShader VSM raster must write Cutout depths+holes and finalize GPU page table");

                // 1e. Verify forced HW Indexed/VS Fallback parity on the same Cutout+WPO caster
                world.Meshes.back().WorldTransform = glm::scale(
                    glm::translate(glm::mat4(1.0f), { -1.6f, 0.25f, -3.2f }), { 2.5f, 2.5f, 2.5f });
                world.SceneTime = 1.4f;
                renderer.SetForceVSMHWIndexedFallbackForTest(true);
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, false);
                VSMCullTelemetry hwFbCull{};
                const bool hwFbCullOk = renderer.ReadbackLastVSMCullTelemetryForTest(hwFbCull);
                uint32_t hwFbSolidCount = 0u;
                uint32_t hwFbClearCount = 0u;
                for (uint32_t tileIdx : vsmMgr->GetDirtyPhysicalTiles()) {
                    if (vsmMgr->ReadbackPhysicalTileForTest(tileIdx, tileTexels)) {
                        for (uint32_t d : tileTexels) {
                            if (d > 0u && d < kVSMStandardZClearUInt) ++hwFbSolidCount;
                            else if (d == kVSMStandardZClearUInt) ++hwFbClearCount;
                        }
                    }
                }
                renderer.SetForceVSMHWIndexedFallbackForTest(false);
                world.Meshes.pop_back();
                const bool hwFbOk = device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                                    hwFbCullOk && hwFbCull.HWBinnedTiles > 0u &&
                                    hwFbSolidCount > 0u && hwFbClearCount > 0u;
                if (!hwFbOk) {
                    std::cout << "[DIAG-HW-FB] " << tag
                              << " HWBins=" << hwFbCull.HWBinnedTiles
                              << " Solid=" << hwFbSolidCount
                              << " Clear=" << hwFbClearCount << "\n";
                }
                ok &= Check(hwFbOk,
                            std::string(tag) + ": Forced HW VSFallback VSM raster must write Cutout depths+holes with parity");

                // 1f. Verify VSM receiver shading produces visibly darker floor pixels in directional umbra vs lit floor
                RenderWorld shadowProbeWorld = world;
                shadowProbeWorld.Meshes[1].WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -3.0f });
                shadowProbeWorld.Meshes[1].PrevWorldTransform = shadowProbeWorld.Meshes[1].WorldTransform;
                shadowProbeWorld.SpotLights.clear();
                shadowProbeWorld.PointLights.clear();
                if (shadowProbeWorld.DirectionalLight.has_value()) {
                    shadowProbeWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.85f, 1.0f, 0.15f));
                    shadowProbeWorld.DirectionalLight->Intensity = 2.0f;
                    shadowProbeWorld.DirectionalLight->AmbientIntensity = 0.05f;
                }
                for (int pf = 0; pf < 2; ++pf) {
                    renderer.RenderWorldView(shadowProbeWorld, cam, &col, &dep, settings, nullptr, viewTargets, pf == 0);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": Directional shadow probe VSM frame must succeed");
                }
                {
                    std::vector<uint32_t> colorPixels;
                    readbackColorPixels(colorPixels);
                    int shPx = 0, shPy = 0, litPx = 0, litPy = 0;
                    const float shadowedMeanLuma = samplePatchLuma(colorPixels, cam, { -0.65f, -0.75f, -3.11f }, shPx, shPy);
                    const float litMeanLuma = samplePatchLuma(colorPixels, cam, { 1.25f, -0.75f, -3.00f }, litPx, litPy);
                    std::cout << "[DIAG-1F] " << tag
                              << " Shadowed(" << shPx << "," << shPy << ")=" << shadowedMeanLuma
                              << " Lit(" << litPx << "," << litPy << ")=" << litMeanLuma << "\n";
                    ok &= Check(shadowedMeanLuma >= 0.0f && litMeanLuma > 0.05f &&
                                litMeanLuma > shadowedMeanLuma * 1.15f,
                                std::string(tag) + ": VSM receiver sampling must visibly darken shadowed floor pixels vs lit floor");
                }

                // 1g. Verify non-VPAG static ClusterDAG (CBVH with IndicesByteOffset > 0) casts VSM directional shadow
                {
                    KiteMeshSource dagSrc{};
                    dagSrc.Name = "M29StaticClusterDAGSphere";
                    const uint32_t stacks = 24u;
                    const uint32_t slices = 40u;
                    const float radius = 0.65f;
                    const float kPi = 3.14159265359f;
                    dagSrc.Vertices.push_back({ 0.0f, radius, 0.0f });
                    dagSrc.Normals.push_back({ 0.0f, 1.0f, 0.0f });
                    dagSrc.UVs.push_back({ 0.5f, 0.0f });
                    for (uint32_t st = 1u; st < stacks; ++st) {
                        const float phi = kPi * static_cast<float>(st) / static_cast<float>(stacks);
                        const float y = std::cos(phi);
                        const float r = std::sin(phi);
                        for (uint32_t sl = 0u; sl < slices; ++sl) {
                            const float theta = 2.0f * kPi * static_cast<float>(sl) / static_cast<float>(slices);
                            const float x = r * std::cos(theta);
                            const float z = r * std::sin(theta);
                            dagSrc.Vertices.push_back(glm::vec3(x, y, z) * radius);
                            dagSrc.Normals.push_back(glm::normalize(glm::vec3(x, y, z)));
                            dagSrc.UVs.push_back({ static_cast<float>(sl) / static_cast<float>(slices),
                                                  static_cast<float>(st) / static_cast<float>(stacks) });
                        }
                    }
                    const uint32_t southIdx = static_cast<uint32_t>(dagSrc.Vertices.size());
                    dagSrc.Vertices.push_back({ 0.0f, -radius, 0.0f });
                    dagSrc.Normals.push_back({ 0.0f, -1.0f, 0.0f });
                    dagSrc.UVs.push_back({ 0.5f, 1.0f });
                    for (uint32_t sl = 0u; sl < slices; ++sl) {
                        const uint32_t next = (sl + 1u) % slices;
                        dagSrc.Indices.insert(dagSrc.Indices.end(), { 0u, 1u + next, 1u + sl });
                    }
                    for (uint32_t st = 0u; st + 2u < stacks; ++st) {
                        const uint32_t row0 = 1u + st * slices;
                        const uint32_t row1 = row0 + slices;
                        for (uint32_t sl = 0u; sl < slices; ++sl) {
                            const uint32_t next = (sl + 1u) % slices;
                            const uint32_t a = row0 + sl, b = row0 + next, c = row1 + sl, d = row1 + next;
                            dagSrc.Indices.insert(dagSrc.Indices.end(), { a, b, c, b, d, c });
                        }
                    }
                    const uint32_t lastRow = 1u + (stacks - 2u) * slices;
                    for (uint32_t sl = 0u; sl < slices; ++sl) {
                        const uint32_t next = (sl + 1u) % slices;
                        dagSrc.Indices.insert(dagSrc.Indices.end(), { lastRow + sl, lastRow + next, southIdx });
                    }

                    const auto dagBuild = StaticClusterDAGBuilder::Build(dagSrc);
                    auto cbvh = std::make_shared<std::vector<uint8_t>>();
                    std::string packErr;
                    const bool packed = dagBuild.Success &&
                        dagBuild.Data.LevelCount > 1u &&
                        StaticClusterDAGBuilder::PackGPUBVHBlob(dagBuild.Data, *cbvh, &packErr, true);
                    auto dagMesh = RHI::RHIMesh::CreateFromRaw(
                        dagSrc.Vertices, dagSrc.Indices, dagSrc.Normals, dagSrc.UVs,
                        glm::vec4(1.0f), "M29StaticClusterDAGSphere");
                    auto dagView = dagMesh ? dagMesh->CaptureView() : nullptr;
                    ok &= Check(packed && dagMesh && dagView && dagView->IsValid(),
                                std::string(tag) + ": Static ClusterDAG CBVH build/pack failed: " +
                                dagBuild.ErrorMessage + " " + packErr);

                    if (packed && dagView && dagView->IsValid()) {
                        RenderWorld dagShadowWorld = shadowProbeWorld;
                        RenderMeshRecord dagRec{};
                        dagRec.NativeMesh = dagMesh;
                        dagRec.NativeView = dagView;
                        dagRec.CBVHBlob = cbvh;
                        dagRec.ProceduralAssetKey = 0xD465BAD0ull;
                        RenderMeshInstance dagInst = dagShadowWorld.Meshes[1];
                        const RenderMaterialRecord dagMatRec = dagShadowWorld.GetMaterialRecord(dagInst);
                        dagInst.EntityID = 109u;
                        dagInst.StableUUID = 109ull;
                        dagShadowWorld.Meshes.pop_back();
                        dagShadowWorld.EmplaceMeshInstance(dagInst, dagRec, dagMatRec);

                        VSMCullTelemetry dagCull{};
                        bool dagCullOk = false;
                        for (int pf = 0; pf < 2; ++pf) {
                            renderer.RenderWorldView(dagShadowWorld, cam, &col, &dep, settings, nullptr, viewTargets, pf == 0);
                            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                        std::string(tag) + ": Static ClusterDAG VSM shadow probe frame must succeed");
                            if (pf == 0) {
                                dagCullOk = renderer.ReadbackLastVSMCullTelemetryForTest(dagCull);
                            }
                        }
                        std::vector<uint32_t> colorPixels;
                        readbackColorPixels(colorPixels);
                        int shPx = 0, shPy = 0, litPx = 0, litPy = 0;
                        const float shadowedMeanLuma = samplePatchLuma(colorPixels, cam, { -0.65f, -0.75f, -3.11f }, shPx, shPy);
                        const float litMeanLuma = samplePatchLuma(colorPixels, cam, { 1.25f, -0.75f, -3.00f }, litPx, litPy);
                        std::cout << "[DIAG-1G] " << tag
                                  << " Clusters=" << dagCull.SurvivedClusters
                                  << " Bins=" << (dagCull.SWBinnedTiles + dagCull.HWBinnedTiles)
                                  << " Shadowed(" << shPx << "," << shPy << ")=" << shadowedMeanLuma
                                  << " Lit(" << litPx << "," << litPy << ")=" << litMeanLuma << "\n";
                        ok &= Check(dagCullOk && dagCull.SurvivedClusters > 0u &&
                                    (dagCull.SWBinnedTiles + dagCull.HWBinnedTiles) > 0u,
                                    std::string(tag) + ": Static ClusterDAG must emit VSM shadow clusters and dirty bins");
                        ok &= Check(shadowedMeanLuma >= 0.0f && litMeanLuma > 0.05f &&
                                    litMeanLuma > shadowedMeanLuma * 1.15f,
                                    std::string(tag) + ": Static ClusterDAG caster must visibly darken shadowed floor pixels in VSM");
                    }
                }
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
            secOverrides.ViewInstanceKey = 43ull;
            renderer.RenderWorldView(world, cam, &col2, &dep2, settings, nullptr, secondaryViewTargets, true,
                RenderViewKind::AssetPreview, 1.0f / 60.0f, &secOverrides);
            ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                        renderer.GetLastEffectiveViewRoute().ShadowRoute == EffectiveShadowRoute::VirtualShadowMaps &&
                        renderer.GetVSMViewManagerCountForTest() == 2u,
                        std::string(tag) + ": keyed preview needs independent VSM state");
            renderer.RetireView(43ull);
            ok &= Check(renderer.GetVSMViewManagerCountForTest() == 1u,
                        std::string(tag) + ": preview pool not released");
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

            // 4. Toroidal moving-camera cache hit (>= 90%) across simultaneous 3D X/Y/Z translation
            {
                RenderWorld moveWorld{};
                moveWorld.DirectionalLight = RenderDirectionalLight{};
                moveWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.85f, 1.0f, 0.15f));
                moveWorld.DirectionalLight->Intensity = 2.0f;
                moveWorld.DirectionalLight->AmbientIntensity = 0.05f;
                moveWorld.DirectionalLight->CastsShadows = true;
                moveWorld.MeshTable = world.MeshTable;
                moveWorld.MaterialTable = world.MaterialTable;
                moveWorld.SubmeshMaterialIndices = world.SubmeshMaterialIndices;
                moveWorld.Meshes.push_back(world.Meshes[0]);
                RenderMeshInstance moveCaster = world.Meshes[1];
                moveCaster.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -3.0f });
                moveCaster.PrevWorldTransform = moveCaster.WorldTransform;
                moveWorld.Meshes.push_back(moveCaster);

                PerspectiveCamera moveCam;
                moveCam.SetPosition({ 0.0f, 1.2f, 2.2f });
                moveCam.SetPerspective(55.0f, 1.0f, 0.1f, 100.0f);

                for (int f = 0; f < 2; ++f) {
                    renderer.RenderWorldView(moveWorld, moveCam, &col, &dep, settings, nullptr, viewTargets, f == 0);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": Check 4 warmup frame must succeed");
                }

                float minSteadyMoveHit = 1.0f;
                float sumSteadyMoveHit = 0.0f;
                int steadyMoveCount = 0;
                for (int step = 0; step < 5; ++step) {
                    const glm::vec3 p = moveCam.GetPosition() + glm::vec3(0.22f, 0.04f, -0.15f);
                    moveCam.SetPosition(p);
                    renderer.RenderWorldView(moveWorld, moveCam, &col, &dep, settings, nullptr, viewTargets, false);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": Check 4 moving camera frame must succeed");
                    const auto mt = renderer.GetVSMTelemetryForView(0ull);
                    ok &= Check(mt.PhysicalPagesAllocated <= mt.PhysicalPagesCapacity,
                                std::string(tag) + ": Moving camera must stay within physical page capacity");
                    if (step >= 1) {
                        minSteadyMoveHit = std::min(minSteadyMoveHit, mt.CacheHitRate);
                        sumSteadyMoveHit += mt.CacheHitRate;
                        ++steadyMoveCount;
                    }
                }
                const float meanMoveHit = steadyMoveCount > 0 ? (sumSteadyMoveHit / static_cast<float>(steadyMoveCount)) : 0.0f;
                std::cout << "[DIAG-4] " << tag
                          << " MeanMoveHit=" << meanMoveHit
                          << " MinMoveHit=" << minSteadyMoveHit << "\n";
                ok &= Check(meanMoveHit >= 0.90f && minSteadyMoveHit >= 0.85f,
                            std::string(tag) + ": Toroidal moving camera must maintain >= 90% mean cache hit");

                std::vector<uint32_t> movePixels;
                readbackColorPixels(movePixels);
                int shPx = 0, shPy = 0, litPx = 0, litPy = 0;
                const float shLuma = samplePatchLuma(movePixels, moveCam, { -0.65f, -0.75f, -3.11f }, shPx, shPy);
                const float litLuma = samplePatchLuma(movePixels, moveCam, { 1.25f, -0.75f, -3.00f }, litPx, litPy);
                ok &= Check(shLuma >= 0.0f && litLuma > 0.05f && litLuma > shLuma * 1.15f,
                            std::string(tag) + ": Moving camera directional shadow must stay locked without drift");
            }

            // 5. Play-Mode mover (HasMotionHistory=true), spawn, CastsShadows toggle & deletion invalidation
            {
                RenderWorld playWorld{};
                playWorld.DirectionalLight = RenderDirectionalLight{};
                playWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.85f, 1.0f, 0.15f));
                playWorld.DirectionalLight->Intensity = 2.0f;
                playWorld.DirectionalLight->CastsShadows = true;
                playWorld.MeshTable = world.MeshTable;
                playWorld.MaterialTable = world.MaterialTable;
                playWorld.SubmeshMaterialIndices = world.SubmeshMaterialIndices;
                playWorld.Meshes.push_back(world.Meshes[0]);
                RenderMeshInstance playCaster = world.Meshes[1];
                playCaster.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -3.0f });
                playCaster.PrevWorldTransform = playCaster.WorldTransform;
                playCaster.HasMotionHistory = true;
                playWorld.Meshes.push_back(playCaster);

                for (int f = 0; f < 3; ++f) {
                    renderer.RenderWorldView(playWorld, cam, &col, &dep, settings, nullptr, viewTargets, f == 0);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": Check 5 warmup frame must succeed");
                }
                auto* vsmMgr = renderer.GetVSMManagerForTest(0ull);
                ok &= Check(vsmMgr != nullptr && vsmMgr->GetTelemetry().DirtyPagesInvalidated == 0u,
                            std::string(tag) + ": Check 5 static frame must settle to 0 dirty pages");

                // 5a. Play-Mode motion transform delta
                playWorld.Meshes[1].PrevWorldTransform = playWorld.Meshes[1].WorldTransform;
                playWorld.Meshes[1].WorldTransform = glm::translate(glm::mat4(1.0f), { 1.4f, 0.0f, -3.0f });
                renderer.RenderWorldView(playWorld, cam, &col, &dep, settings, nullptr, viewTargets, false);
                VSMCullTelemetry playMoveCull{};
                const bool pmOk = renderer.ReadbackLastVSMCullTelemetryForTest(playMoveCull);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() && vsmMgr != nullptr &&
                            vsmMgr->GetLastInvalidationSummary().MovedOrResizedCasters >= 1u &&
                            vsmMgr->GetTelemetry().DirtyPagesInvalidated > 0u &&
                            pmOk && (playMoveCull.SWBinnedTiles + playMoveCull.HWBinnedTiles) > 0u,
                            std::string(tag) + ": Play-Mode caster move must invalidate and bin dirty VSM tiles");

                // 5b. Spawn new shadow caster
                RenderMeshInstance spawned = playCaster;
                spawned.EntityID = 109u;
                spawned.StableUUID = 109ull;
                spawned.WorldTransform = glm::translate(glm::mat4(1.0f), { -1.2f, 0.0f, -3.0f });
                spawned.PrevWorldTransform = spawned.WorldTransform;
                playWorld.Meshes.push_back(spawned);
                renderer.RenderWorldView(playWorld, cam, &col, &dep, settings, nullptr, viewTargets, false);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() && vsmMgr != nullptr &&
                            vsmMgr->GetLastInvalidationSummary().SpawnedCasters >= 1u &&
                            vsmMgr->GetTelemetry().DirtyPagesInvalidated > 0u,
                            std::string(tag) + ": Spawned caster must invalidate overlapping VSM pages");

                // Settle 1 frame before toggle check
                renderer.RenderWorldView(playWorld, cam, &col, &dep, settings, nullptr, viewTargets, false);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + ": Check 5 settle frame must succeed");

                // 5c. Toggle CastsShadows off
                playWorld.Meshes.back().CastsShadows = false;
                renderer.RenderWorldView(playWorld, cam, &col, &dep, settings, nullptr, viewTargets, false);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() && vsmMgr != nullptr &&
                            vsmMgr->GetLastInvalidationSummary().ToggledCasters >= 1u &&
                            vsmMgr->GetTelemetry().DirtyPagesInvalidated > 0u,
                            std::string(tag) + ": CastsShadows toggle off must invalidate cached VSM pages");

                // Re-enable & delete caster
                playWorld.Meshes.back().CastsShadows = true;
                renderer.RenderWorldView(playWorld, cam, &col, &dep, settings, nullptr, viewTargets, false);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                            std::string(tag) + ": Check 5 re-enable frame must succeed");
                playWorld.Meshes.pop_back();
                renderer.RenderWorldView(playWorld, cam, &col, &dep, settings, nullptr, viewTargets, false);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() && vsmMgr != nullptr &&
                            vsmMgr->GetLastInvalidationSummary().DeletedCasters >= 1u &&
                            vsmMgr->GetTelemetry().DirtyPagesInvalidated > 0u,
                            std::string(tag) + ": Deleted caster must invalidate previous footprint in VSM");
            }

            // 6. M23 CSM parity + all VSMFilterModes (HardPCF/SoftPCF/PCSS/SMRT) + local spot VSM shadow darkening
            {
                RenderWorld probeWorld{};
                probeWorld.DirectionalLight = RenderDirectionalLight{};
                probeWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.85f, 1.0f, 0.15f));
                probeWorld.DirectionalLight->Intensity = 2.0f;
                probeWorld.DirectionalLight->AmbientIntensity = 0.05f;
                probeWorld.DirectionalLight->CastsShadows = true;
                probeWorld.MeshTable = world.MeshTable;
                probeWorld.MaterialTable = world.MaterialTable;
                probeWorld.SubmeshMaterialIndices = world.SubmeshMaterialIndices;
                probeWorld.Meshes.push_back(world.Meshes[0]);
                RenderMeshInstance probeCaster = world.Meshes[1];
                probeCaster.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -3.0f });
                probeCaster.PrevWorldTransform = probeCaster.WorldTransform;
                probeWorld.Meshes.push_back(probeCaster);

                SceneRenderSettings m23Settings = settings;
                m23Settings.ForceM23Shadows = true;
                renderer.RenderWorldView(probeWorld, cam, &col, &dep, m23Settings, nullptr, viewTargets, true);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                            renderer.GetLastEffectiveViewRoute().ShadowRoute == EffectiveShadowRoute::M23CascadedAndLocal,
                            std::string(tag) + ": ForceM23Shadows=true must route to M23CascadedAndLocal");
                std::vector<uint32_t> m23Pixels;
                readbackColorPixels(m23Pixels);
                int px0 = 0, py0 = 0, px1 = 0, py1 = 0;
                const float m23ShadowLuma = samplePatchLuma(m23Pixels, cam, { -0.65f, -0.75f, -3.11f }, px0, py0);
                const float m23LitLuma = samplePatchLuma(m23Pixels, cam, { 1.25f, -0.75f, -3.00f }, px1, py1);
                ok &= Check(m23ShadowLuma >= 0.0f && m23LitLuma > 0.05f && m23LitLuma > m23ShadowLuma * 1.15f,
                            std::string(tag) + ": M23 CSM reference render must produce valid shadow contrast");

                const VSMFilterMode modes[] = {
                    VSMFilterMode::HardPCF,
                    VSMFilterMode::SoftPCF,
                    VSMFilterMode::PCSS,
                    VSMFilterMode::SMRT
                };
                for (const auto mode : modes) {
                    SceneRenderSettings filterSettings = settings;
                    filterSettings.VSMFilter = mode;
                    for (int pf = 0; pf < 2; ++pf) {
                        renderer.RenderWorldView(probeWorld, cam, &col, &dep, filterSettings, nullptr, viewTargets, pf == 0);
                        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                    std::string(tag) + ": VSM filter mode frame must succeed");
                    }
                    std::vector<uint32_t> filterPixels;
                    readbackColorPixels(filterPixels);
                    const float shL = samplePatchLuma(filterPixels, cam, { -0.65f, -0.75f, -3.11f }, px0, py0);
                    const float litL = samplePatchLuma(filterPixels, cam, { 1.25f, -0.75f, -3.00f }, px1, py1);
                    std::cout << "[DIAG-6] " << tag
                              << " Filter=" << static_cast<uint32_t>(mode)
                              << " Shadow=" << shL << " (M23=" << m23ShadowLuma << ")"
                              << " Lit=" << litL << " (M23=" << m23LitLuma << ")\n";
                    ok &= Check(shL >= 0.0f && litL > 0.05f && litL > shL * 1.15f &&
                                std::abs(litL - m23LitLuma) < 0.25f &&
                                std::abs(shL - m23ShadowLuma) < 0.25f,
                                std::string(tag) + ": VSM filter mode must match M23 directional lighting/shadow parity");
                }

                // Local Spot Light VSM shadow darkening verification
                RenderWorld spotWorld{};
                spotWorld.DirectionalLight = RenderDirectionalLight{};
                spotWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.0f, 1.0f, 0.0f));
                spotWorld.DirectionalLight->Intensity = 0.0f;
                spotWorld.DirectionalLight->AmbientIntensity = 0.02f;
                spotWorld.DirectionalLight->CastsShadows = false;
                spotWorld.MeshTable = probeWorld.MeshTable;
                spotWorld.MaterialTable = probeWorld.MaterialTable;
                spotWorld.SubmeshMaterialIndices = probeWorld.SubmeshMaterialIndices;
                spotWorld.Meshes = probeWorld.Meshes;
                RenderSpotLight localSpot{};
                localSpot.Position = { 2.0f, 2.0f, -2.8f };
                localSpot.Direction = glm::normalize(glm::vec3(-2.0f, -2.75f, -0.2f));
                localSpot.Color = { 1.0f, 1.0f, 1.0f };
                localSpot.Intensity = 40.0f;
                localSpot.Range = 20.0f;
                localSpot.InnerAngle = 35.0f;
                localSpot.OuterAngle = 55.0f;
                localSpot.Shadows.CastShadows = true;
                localSpot.Shadows.NearPlane = 0.25f;
                spotWorld.SpotLights.push_back(localSpot);

                for (int pf = 0; pf < 2; ++pf) {
                    renderer.RenderWorldView(spotWorld, cam, &col, &dep, settings, nullptr, viewTargets, pf == 0);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": Local spot VSM frame must succeed");
                }
                const auto spotTele = renderer.GetVSMTelemetryForView(0ull);
                std::vector<uint32_t> spotPixels;
                readbackColorPixels(spotPixels);
                const float spotShLuma = samplePatchLuma(spotPixels, cam, { -0.75f, -0.75f, -3.075f }, px0, py0);
                const float spotLitLuma = samplePatchLuma(spotPixels, cam, { 1.25f, -0.75f, -3.00f }, px1, py1);
                std::cout << "[DIAG-6-SPOT] " << tag
                          << " LocViews=" << spotTele.ActiveLocalVSMViews
                          << " MarkLoc=" << spotTele.MarkedLocalPagesGPU
                          << " SpotShadow=" << spotShLuma
                          << " SpotLit=" << spotLitLuma << "\n";
                ok &= Check(spotTele.Active && spotTele.ActiveLocalVSMViews == 1u &&
                            spotTele.MarkedLocalPagesGPU > 0u &&
                            spotShLuma >= 0.0f && spotLitLuma > 0.05f &&
                            spotLitLuma > spotShLuma * 1.15f,
                            std::string(tag) + ": Local spot light VSM must darken shadowed floor vs lit floor");
            }

            // 7. Pool exhaustion stress test (16 MB / 256 pages with 12 spots + 2 points) + clean 64 MB restore
            {
                RenderWorld stressWorld{};
                stressWorld.DirectionalLight = RenderDirectionalLight{};
                stressWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(0.85f, 1.0f, 0.15f));
                stressWorld.DirectionalLight->Intensity = 2.0f;
                stressWorld.DirectionalLight->AmbientIntensity = 0.05f;
                stressWorld.DirectionalLight->CastsShadows = true;
                stressWorld.MeshTable = world.MeshTable;
                stressWorld.MaterialTable = world.MaterialTable;
                stressWorld.SubmeshMaterialIndices = world.SubmeshMaterialIndices;
                stressWorld.Meshes.push_back(world.Meshes[0]);
                RenderMeshInstance stressCaster = world.Meshes[1];
                stressCaster.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -3.0f });
                stressCaster.PrevWorldTransform = stressCaster.WorldTransform;
                stressWorld.Meshes.push_back(stressCaster);

                for (int si = 0; si < 12; ++si) {
                    RenderSpotLight sp{};
                    const float angle = static_cast<float>(si) * (6.283185f / 12.0f);
                    sp.Position = { std::cos(angle) * 2.5f, 2.5f, -3.0f + std::sin(angle) * 2.5f };
                    sp.Direction = glm::normalize(glm::vec3(0.0f, -0.75f, -3.0f) - sp.Position);
                    sp.Range = 16.0f;
                    sp.Intensity = 0.05f;
                    sp.OuterAngle = 45.0f;
                    sp.Shadows.CastShadows = true;
                    stressWorld.SpotLights.push_back(sp);
                }
                for (int pi = 0; pi < 2; ++pi) {
                    RenderPointLight pt{};
                    pt.Position = { (pi == 0 ? -1.5f : 1.5f), 2.0f, -2.5f };
                    pt.Radius = 12.0f;
                    pt.Intensity = 0.05f;
                    pt.Shadows.CastShadows = true;
                    stressWorld.PointLights.push_back(pt);
                }

                SceneRenderSettings tightSettings = settings;
                tightSettings.VSMPhysicalPoolBudgetMB = 16u;
                tightSettings.VSMAllowM23ExhaustionFallback = false;
                VSMRenderTelemetry lastStressTele{};
                for (int sf = 0; sf < 5; ++sf) {
                    renderer.RenderWorldView(stressWorld, cam, &col, &dep, tightSettings, nullptr, viewTargets, sf == 0);
                    ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                std::string(tag) + ": Check 7 tight 16MB stress frame must succeed");
                    lastStressTele = renderer.GetVSMTelemetryForView(0ull);
                    ok &= Check(lastStressTele.Active && lastStressTele.PhysicalPagesCapacity == 256u &&
                                lastStressTele.PhysicalPagesAllocated <= 256u &&
                                memReg.GetDomainStats(MemoryDomain::VSMPhysicalPagePool).CurrentBytes == baselinePoolBytes + (16ull * 1024ull * 1024ull),
                                std::string(tag) + ": 16 MB VSM pool must never overflow 256 physical pages");
                }
                std::vector<uint32_t> stressPixels;
                readbackColorPixels(stressPixels);
                int px0 = 0, py0 = 0, px1 = 0, py1 = 0;
                const float stSh = samplePatchLuma(stressPixels, cam, { -0.65f, -0.75f, -3.11f }, px0, py0);
                const float stLit = samplePatchLuma(stressPixels, cam, { 1.25f, -0.75f, -3.00f }, px1, py1);
                std::cout << "[DIAG-7] " << tag
                          << " LocViews=" << lastStressTele.ActiveLocalVSMViews
                          << " Alloc=" << lastStressTele.PhysicalPagesAllocated << "/" << lastStressTele.PhysicalPagesCapacity
                          << " Bias=" << lastStressTele.ActiveLocalMipBias
                          << " 16MB Stress Shadow=" << stSh << " Lit=" << stLit << "\n";
                ok &= Check(stSh >= 0.0f && stLit > 0.05f && stLit > stSh * 1.15f,
                            std::string(tag) + ": Tight 16MB overlapping-light stress must retain valid directional shadow");

                // Restore 64 MB budget cleanly and verify telemetry matches 64 MB
                renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, viewTargets, true);
                ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful() &&
                            renderer.GetVSMTelemetryForView(0ull).PhysicalPagesCapacity == 1024u &&
                            memReg.GetDomainStats(MemoryDomain::VSMPhysicalPagePool).CurrentBytes == baselinePoolBytes + kPoolBytes,
                            std::string(tag) + ": Restoring 64 MB VSM pool budget must succeed cleanly");
            }

            // 8. High-poly discrete sphere VSM (>64 chunks) & smooth GTAO Contact Shadow coverage
            {
                auto hiResSphere = RHI::RHIMesh::CreateSphere(1.0f, 64u, 128u);
                auto hiResSphereView = hiResSphere ? hiResSphere->CaptureView() : nullptr;
                ok &= Check(hiResSphere != nullptr && hiResSphereView != nullptr,
                            std::string(tag) + ": Check 8 high-poly discrete sphere creation must succeed");
                if (hiResSphere && hiResSphereView) {
                    RenderWorld sphereWorld{};
                    RenderDirectionalLight sphereSun{};
                    sphereSun.Direction = glm::normalize(glm::vec3(0.85f, 1.0f, 0.15f));
                    sphereSun.Color = { 1.0f, 1.0f, 1.0f };
                    sphereSun.Intensity = 2.0f;
                    sphereSun.AmbientIntensity = 0.05f;
                    sphereSun.CastsShadows = true;
                    sphereSun.MaxShadowDistance = 150.0f;
                    sphereWorld.DirectionalLight = sphereSun;

                    RenderMeshRecord cubeRec{};
                    cubeRec.NativeMesh = cube;
                    cubeRec.NativeView = cubeView;
                    RenderMeshRecord sphereRec{};
                    sphereRec.NativeMesh = hiResSphere;
                    sphereRec.NativeView = hiResSphereView;
                    RenderMaterialRecord matRec{};
                    matRec.RHIMaterialAsset = floorMat;
                    matRec.AlbedoColor = floorMat->GetDesc().BaseColor;
                    matRec.Roughness = 0.4f;

                    RenderMeshInstance sphereFloor{};
                    sphereFloor.EntityID = 801u;
                    sphereFloor.StableUUID = 801ull;
                    sphereFloor.WorldTransform = glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -1.0f, -3.0f }), { 8.0f, 0.5f, 8.0f });
                    sphereFloor.PrevWorldTransform = sphereFloor.WorldTransform;
                    sphereWorld.EmplaceMeshInstance(sphereFloor, cubeRec, matRec);

                    RenderMeshInstance sphereCaster{};
                    sphereCaster.EntityID = 802u;
                    sphereCaster.StableUUID = 802ull;
                    sphereCaster.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.25f, -3.0f });
                    sphereCaster.PrevWorldTransform = sphereCaster.WorldTransform;
                    sphereWorld.EmplaceMeshInstance(sphereCaster, sphereRec, matRec);

                    // 8a. Discrete VSM must emit all >64 chunks (781 chunks for 64x128 sphere) and shadow full umbra
                    SceneRenderSettings sphereVsmSettings = settings;
                    sphereVsmSettings.EnableGTAO = false;
                    sphereVsmSettings.EnableContactShadows = false;
                    VSMCullTelemetry sphereCull{};
                    bool sphereCullOk = false;
                    for (int sf = 0; sf < 2; ++sf) {
                        renderer.RenderWorldView(sphereWorld, cam, &col, &dep, sphereVsmSettings, nullptr, viewTargets, sf == 0);
                        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                    std::string(tag) + ": Check 8a high-poly discrete sphere VSM frame must succeed");
                        if (sf == 0) {
                            sphereCullOk = renderer.ReadbackLastVSMCullTelemetryForTest(sphereCull);
                        }
                    }
                    std::vector<uint32_t> sphereVsmPixels;
                    readbackColorPixels(sphereVsmPixels);
                    int pxB = 0, pyB = 0, pxU = 0, pyU = 0, pxL = 0, pyL = 0;
                    const float bodyUmbraLuma = samplePatchLuma(sphereVsmPixels, cam, { -0.85f, -0.75f, -3.15f }, pxB, pyB);
                    const float upperUmbraLuma = samplePatchLuma(sphereVsmPixels, cam, { -1.15f, -0.75f, -3.20f }, pxU, pyU);
                    const float litFloorLuma = samplePatchLuma(sphereVsmPixels, cam, { 1.25f, -0.75f, -3.00f }, pxL, pyL);
                    std::cout << "[DIAG-8A] " << tag
                              << " SurvivedClusters=" << sphereCull.SurvivedClusters
                              << " BodyUmbra=" << bodyUmbraLuma
                              << " UpperUmbra=" << upperUmbraLuma
                              << " Lit=" << litFloorLuma << "\n";
                    ok &= Check(sphereCullOk && sphereCull.SurvivedClusters >= 700u,
                                std::string(tag) + ": Discrete 64x128 sphere VSM cull must emit full cluster set (>64 cap)");
                    ok &= Check(bodyUmbraLuma >= 0.0f && upperUmbraLuma >= 0.0f && litFloorLuma > 0.05f &&
                                litFloorLuma > bodyUmbraLuma * 1.15f &&
                                litFloorLuma > upperUmbraLuma * 1.15f,
                                std::string(tag) + ": Discrete 64x128 sphere VSM must cast complete body+cap shadow without truncation");

                    // 8b. Screen-space Contact Shadows + GTAO around curved sphere base (VSM disabled)
                    SceneRenderSettings contactSettings = settings;
                    contactSettings.EnableShadows = false;
                    contactSettings.EnableGTAO = true;
                    contactSettings.EnableContactShadows = true;
                    contactSettings.ContactShadowLengthPixels = 32.0f;
                    contactSettings.ContactShadowSteps = 16u;
                    contactSettings.ContactShadowStrength = 1.0f;
                    for (int cf = 0; cf < 2; ++cf) {
                        renderer.RenderWorldView(sphereWorld, cam, &col, &dep, contactSettings, nullptr, nullptr, cf == 0);
                        ok &= Check(device.WaitIdle() && renderer.WasLastRenderSuccessful(),
                                    std::string(tag) + ": Check 8b GTAO + ContactShadow frame must succeed");
                    }
                    std::vector<uint32_t> contactPixels;
                    readbackColorPixels(contactPixels);
                    int pxC = 0, pyC = 0, pxCLit = 0, pyCLit = 0;
                    const float contactBaseLuma = samplePatchLuma(contactPixels, cam, { -0.52f, -0.75f, -3.08f }, pxC, pyC);
                    const float contactLitLuma = samplePatchLuma(contactPixels, cam, { 1.25f, -0.75f, -3.00f }, pxCLit, pyCLit);
                    std::cout << "[DIAG-8B] " << tag
                              << " ContactBase=" << contactBaseLuma
                              << " ContactLit=" << contactLitLuma << "\n";
                    ok &= Check(contactBaseLuma >= 0.0f && contactLitLuma > 0.05f &&
                                contactLitLuma > contactBaseLuma * 1.05f,
                                std::string(tag) + ": Contact Shadow + GTAO must anchor sphere base without crescent drop-out");
                }
            }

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
