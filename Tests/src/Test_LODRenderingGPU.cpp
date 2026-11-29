#include <Axle/RHISceneRenderer.hpp>
#include <Axle/RHIObjectPicker.hpp>
#include <Axle/LODSelection.hpp>
#include <Axle/LocalShadowMap.hpp>
#include <Axle/MaterialTextureCache.hpp>
#include <Axle/RenderBackendPolicy.hpp>
#include <Axle/RenderContracts.hpp>
#include <Axle/RenderWorld.hpp>
#include <Axle/SceneRenderSettings.hpp>
#include <Axle/PerspectiveCamera.hpp>
#include <Axle/JobSystem.hpp>
#include <Axle/FileSystem.hpp>
#include <Axle/ScriptHotReloadManager.hpp>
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
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#define LOD_GPU_CHECK(cond, msg)                                                               \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Axle;
    using namespace Axle::RHI;

    constexpr uint32_t kWidth = 128u;
    constexpr uint32_t kHeight = 128u;

    RHIType ParseBackendArg(int argc, char** argv) {
        if (argc > 1 && argv[1]) {
            const std::string arg = argv[1];
            if (arg == "vulkan" || arg == "vk") return RHIType::Vulkan;
            if (arg == "dx12" || arg == "d3d12") return RHIType::Direct3D12;
        }
        return RHIType::Direct3D12;
    }

    std::vector<uint8_t> ReadTextureBytes(RHITexture& texture) {
        const uint32_t w = texture.GetWidth();
        const uint32_t h = texture.GetHeight();
        const uint32_t rowPitch = w * 4u;
        RHIBufferDesc desc{};
        desc.Size = static_cast<uint64_t>(rowPitch) * h;
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        RHIBuffer readback;
        RHICommandBuffer cmd;
        if (!readback.Init(desc) || !cmd.Init() || !cmd.Begin()) return {};

        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = rowPitch;
        layout.slicePitch = rowPitch * h;
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1;
        cmd.ReadbackTextureToBuffer(*readback.GetNative(), layout, *texture.GetNative(), region);
        cmd.TransitionTexture(texture.GetNative(), RHIResourceLayout::Undefined, RHIResourceLayout::ShaderResource);
        if (!cmd.End() || !cmd.Submit() || !RHIDevice::Get().WaitIdle()) return {};

        void* ptr = readback.Map();
        if (!ptr) return {};
        std::vector<uint8_t> out(desc.Size);
        std::memcpy(out.data(), ptr, out.size());
        readback.Unmap();
        return out;
    }

    std::shared_ptr<RHIViewTargets> MakeViewTargets(const RHIDevice& device,
                                                    const SceneRenderSettings& reqSettings,
                                                    uint32_t width,
                                                    uint32_t height) {
        const auto backendPolicy = RenderBackendPolicy::FromDevice(device.GetCapabilities());
        const auto effective = ViewTargetContract::ResolveEffectiveSettings(
            backendPolicy.ResolveSettings(reqSettings), false, true, nullptr);
        ViewTargetContract::ViewTargetPolicyInput ti{};
        ti.Width = width;
        ti.Height = height;
        ti.ColorFormat = RHITextureFormat::RGBA8_UNORM;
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

    RHIMeshLODLevelInput MakeGridPlateLODLevel(uint32_t gridN,
                                                float halfWidth,
                                                float halfHeight,
                                                float relErr,
                                                float objErr) {
        RHIMeshLODLevelInput lvl{};
        lvl.RelativeError = relErr;
        lvl.ObjectSpaceError = objErr;
        const uint32_t stride = gridN + 1u;
        lvl.Vertices.reserve(static_cast<size_t>(stride) * stride);
        for (uint32_t r = 0; r <= gridN; ++r) {
            const float v = static_cast<float>(r) / static_cast<float>(gridN);
            const float y = -halfHeight + v * (2.0f * halfHeight);
            for (uint32_t c = 0; c <= gridN; ++c) {
                const float u = static_cast<float>(c) / static_cast<float>(gridN);
                const float x = -halfWidth + u * (2.0f * halfWidth);
                RHIVertex3D vert{};
                vert.Position = glm::vec3(x, y, 0.0f);
                vert.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                vert.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                vert.TexCoord = glm::vec2(u, v);
                vert.Color = glm::vec4(1.0f);
                lvl.Vertices.push_back(vert);
            }
        }
        lvl.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6u);
        for (uint32_t r = 0; r < gridN; ++r) {
            for (uint32_t c = 0; c < gridN; ++c) {
                const uint32_t i0 = r * stride + c;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = (r + 1u) * stride + c;
                const uint32_t i3 = i2 + 1u;
                lvl.Indices.insert(lvl.Indices.end(), { i0, i1, i2, i1, i3, i2 });
            }
        }
        return lvl;
    }

    std::shared_ptr<RHIMesh> Build4LODPlateMesh(float halfW, float halfH, const char* name) {
        auto mesh = std::make_shared<RHIMesh>();
        std::vector<RHIMeshLODLevelInput> levels;
        levels.push_back(MakeGridPlateLODLevel(16u, halfW, halfH, 0.0f, 0.0f));
        levels.push_back(MakeGridPlateLODLevel(8u, halfW, halfH, 0.002f, 0.002f));
        levels.push_back(MakeGridPlateLODLevel(4u, halfW, halfH, 0.004f, 0.004f));
        levels.push_back(MakeGridPlateLODLevel(2u, halfW, halfH, 0.008f, 0.008f));
        if (!mesh->InitWithLODs(levels, name)) return nullptr;
        return mesh;
    }

    std::shared_ptr<RHISkinnedMesh> BuildSkinnedPlateLOD(uint32_t gridN, float halfW, float halfH, const char* name) {
        std::vector<RHISkinnedVertex3D> verts;
        std::vector<uint32_t> indices;
        const uint32_t stride = gridN + 1u;
        verts.reserve(static_cast<size_t>(stride) * stride);
        for (uint32_t r = 0; r <= gridN; ++r) {
            const float v = static_cast<float>(r) / static_cast<float>(gridN);
            const float y = -halfH + v * (2.0f * halfH);
            for (uint32_t c = 0; c <= gridN; ++c) {
                const float u = static_cast<float>(c) / static_cast<float>(gridN);
                const float x = -halfW + u * (2.0f * halfW);
                RHISkinnedVertex3D sv{};
                sv.Position = glm::vec3(x, y, 0.0f);
                sv.Normal = glm::vec3(0.0f, 0.0f, 1.0f);
                sv.Tangent = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
                sv.TexCoord = glm::vec2(u, v);
                sv.Color = glm::vec4(1.0f);
                sv.JointIndices = glm::uvec4(0u, 1u, 0u, 0u);
                sv.JointWeights = glm::vec4(0.75f, 0.25f, 0.0f, 0.0f);
                verts.push_back(sv);
            }
        }
        indices.reserve(static_cast<size_t>(gridN) * gridN * 6u);
        for (uint32_t r = 0; r < gridN; ++r) {
            for (uint32_t c = 0; c < gridN; ++c) {
                const uint32_t i0 = r * stride + c;
                const uint32_t i1 = i0 + 1u;
                const uint32_t i2 = (r + 1u) * stride + c;
                const uint32_t i3 = i2 + 1u;
                indices.insert(indices.end(), { i0, i1, i2, i1, i3, i2 });
            }
        }
        std::vector<RHISkinnedSubmesh> submeshes = {
            { "Plate", "slot_0", 0u, 0u, static_cast<uint32_t>(indices.size()), 0u,
              static_cast<uint32_t>(verts.size()),
              glm::vec3(-halfW, -halfH, -0.05f), glm::vec3(halfW, halfH, 0.05f) }
        };
        auto skin = std::make_shared<RHISkinnedMesh>();
        if (!skin->Init(verts, indices, submeshes, name)) return nullptr;
        return skin;
    }

    bool ProjectWorldPoint(const PerspectiveCamera& cam,
                           uint32_t w,
                           uint32_t h,
                           const glm::vec3& worldPos,
                           uint32_t& outX,
                           uint32_t& outY) {
        const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(worldPos, 1.0f);
        if (clip.w <= 1e-5f) return false;
        const float u = (clip.x / clip.w) * 0.5f + 0.5f;
        const float v = 0.5f - (clip.y / clip.w) * 0.5f;
        if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f) return false;
        outX = std::min(w - 1u, static_cast<uint32_t>(u * static_cast<float>(w)));
        outY = std::min(h - 1u, static_cast<uint32_t>(v * static_cast<float>(h)));
        return true;
    }

    bool UploadSolidAlphaTexture(const std::shared_ptr<RHITexture>& tex, uint8_t alphaValue) {
        std::vector<uint8_t> pixels(16u * 16u * 4u, 255u);
        for (size_t i = 0; i < 16u * 16u; ++i) {
            pixels[i * 4u + 3u] = alphaValue;
        }
        nri::TextureSubresourceUploadDesc sub{};
        sub.slices = pixels.data();
        sub.sliceNum = 1;
        sub.rowPitch = 16u * 4u;
        sub.slicePitch = 16u * 16u * 4u;
        nri::TextureUploadDesc upload{};
        upload.texture = tex->GetNative();
        upload.subresources = &sub;
        upload.planes = nri::PlaneBits::COLOR;
        upload.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::FRAGMENT_SHADER };
        return RHIDevice::Get().UploadData(&upload, 1, nullptr, 0) == nri::Result::SUCCESS;
    }

    bool RunBatch2Tests(RHIType backend) {
        JobSystem::Init(1);
        struct JobsGuard { ~JobsGuard() { ScriptHotReloadManager::Get().Shutdown(); JobSystem::Shutdown(); } } jobsGuard;

        auto& device = RHIDevice::Get();
        RHIDeviceDesc init{};
        init.PreferredBackend = backend;
        init.Headless = true;
        init.AllowFallback = false;
        init.EnableNRIValidation = true;
        init.EnableValidation = RHIDevice::IsGraphicsAPIValidationAvailable(backend);
        LOD_GPU_CHECK(device.Init(init) && device.GetBackend() == backend && !device.IsSoftwareAdapter(),
                      "Initialize physical headless GPU device");
        struct DeviceGuard { ~DeviceGuard() { RHIDevice::Get().WaitIdle(); RHIDevice::Get().Shutdown(); } } deviceGuard;

        const uint64_t initialValidationErrors = GetRHIValidationErrorCount();

        RHISceneRenderer renderer;
        LOD_GPU_CHECK(renderer.Init(device, false), "Initialize RHISceneRenderer");

        RHITexture color, depth;
        LOD_GPU_CHECK(color.Init(RHITextureDesc::RenderTarget2D(kWidth, kHeight, RHITextureFormat::RGBA8_UNORM, "LODTestColor")) &&
                      depth.Init(RHITextureDesc::DepthStencil2D(kWidth, kHeight, RHITextureFormat::D32_FLOAT, "LODTestDepth")),
                      "Initialize offscreen color and depth targets");

        auto opaqueMesh = Build4LODPlateMesh(1.0f, 1.0f, "Opaque4LODPlate");
        auto cutoutMesh = Build4LODPlateMesh(1.0f, 1.0f, "Cutout4LODPlate");
        auto blendedMesh = Build4LODPlateMesh(1.0f, 1.0f, "Blended4LODPlate");
        LOD_GPU_CHECK(opaqueMesh && cutoutMesh && blendedMesh, "Create 4-LOD static meshes");

        std::array<std::shared_ptr<RHISkinnedMesh>, 4> skinLODs = {
            BuildSkinnedPlateLOD(16u, 1.0f, 1.0f, "SkinPlateLOD0"),
            BuildSkinnedPlateLOD(8u, 1.0f, 1.0f, "SkinPlateLOD1"),
            BuildSkinnedPlateLOD(4u, 1.0f, 1.0f, "SkinPlateLOD2"),
            BuildSkinnedPlateLOD(2u, 1.0f, 1.0f, "SkinPlateLOD3")
        };
        for (const auto& s : skinLODs) {
            LOD_GPU_CHECK(s && s->IsValid(), "Create 4-LOD skinned mesh entry");
        }

        RHIMaterialDesc opaqueDesc{};
        opaqueDesc.CullMode = CullMode::None;
        opaqueDesc.BaseColor = { 0.85f, 0.25f, 0.2f, 1.0f };
        opaqueDesc.Roughness = 0.6f;
        opaqueDesc.EmissiveColor = { 0.85f, 0.25f, 0.2f };
        opaqueDesc.EmissiveIntensity = 0.5f;
        auto opaqueMat = std::make_shared<RHIMaterial>(opaqueDesc);

        auto cutoutAlphaTex = std::make_shared<RHITexture>();
        auto cutoutTexDesc = RHITextureDesc::RenderTarget2D(16u, 16u, RHITextureFormat::RGBA8_UNORM, "CutoutAlphaTex");
        cutoutTexDesc.Usage = RHITextureUsage::ShaderResource;
        LOD_GPU_CHECK(cutoutAlphaTex->Init(cutoutTexDesc) && UploadSolidAlphaTexture(cutoutAlphaTex, 255u),
                      "Upload cutout alpha texture");

        RHIMaterialDesc cutoutDesc{};
        cutoutDesc.CullMode = CullMode::None;
        cutoutDesc.SurfaceType = SurfaceType::Cutout;
        cutoutDesc.BaseColor = { 0.2f, 0.35f, 0.9f, 1.0f };
        cutoutDesc.AlphaCutoff = 0.5f;
        cutoutDesc.EmissiveColor = { 0.2f, 0.35f, 0.9f };
        cutoutDesc.EmissiveIntensity = 0.5f;
        auto cutoutMat = std::make_shared<RHIMaterial>(cutoutDesc);
        cutoutMat->SetShadingModel(RHIShadingModel::TexturedPBR);
        cutoutMat->SetTexture(RHITextureSlot::Albedo, cutoutAlphaTex);

        RHIMaterialDesc blendedDesc{};
        blendedDesc.CullMode = CullMode::None;
        blendedDesc.SurfaceType = SurfaceType::Transparent;
        blendedDesc.BaseColor = { 0.1f, 0.9f, 0.2f, 0.5f };
        blendedDesc.EmissiveColor = { 0.1f, 0.9f, 0.2f };
        blendedDesc.EmissiveIntensity = 0.8f;
        auto blendedMat = std::make_shared<RHIMaterial>(blendedDesc);

        auto makeBaseWorld = [&](bool includeDitherGroup) {
            RenderWorld w;
            w.SceneInstanceID = 9001ull;
            w.SceneRevision = 1ull;
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.2f, 0.6f, 0.8f));
            sun.Intensity = 2.0f;
            sun.AmbientIntensity = 0.8f;
            sun.CastsShadows = false;
            w.DirectionalLight = sun;

            RenderMeshInstance op{};
            op.EntityID = 101u;
            op.StableUUID = UUID(100101ull);
            op.NativeMesh = opaqueMesh;
            op.NativeView = opaqueMesh->CaptureView();
            op.WorldTransform = glm::translate(glm::mat4(1.0f), includeDitherGroup ? glm::vec3(-2.4f, 0.0f, 0.0f) : glm::vec3(0.0f));
            op.Material.RHIMaterialAsset = opaqueMat;
            op.CastsShadows = false;
            w.Meshes.push_back(op);
            w.EntityToStableUUID[op.EntityID] = op.StableUUID;

            if (includeDitherGroup) {
                RenderMeshInstance cut{};
                cut.EntityID = 102u;
                cut.StableUUID = UUID(100102ull);
                cut.NativeMesh = cutoutMesh;
                cut.NativeView = cutoutMesh->CaptureView();
                cut.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.0f));
                cut.Material.RHIMaterialAsset = cutoutMat;
                cut.CastsShadows = false;
                w.Meshes.push_back(cut);
                w.EntityToStableUUID[cut.EntityID] = cut.StableUUID;

                RenderSkinInstance sk{};
                sk.EntityID = 103u;
                sk.StableUUID = UUID(100103ull);
                sk.Visible = true;
                sk.CastsShadows = false;
                sk.LockSelectedLOD = false;
                sk.NativeMesh = skinLODs[0];
                sk.NativeView = skinLODs[0]->CaptureView();
                const std::array<float, 4> relErrs = { 0.0f, 0.002f, 0.004f, 0.008f };
                for (size_t li = 0; li < skinLODs.size(); ++li) {
                    RenderSkinLODEntry e{};
                    e.NativeMesh = skinLODs[li];
                    e.NativeView = skinLODs[li]->CaptureView();
                    e.RelativeError = relErrs[li];
                    e.ObjectSpaceError = relErrs[li];
                    sk.LODEntries.push_back(std::move(e));
                }
                sk.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(2.4f, 0.0f, 0.0f));
                sk.PrevWorldTransform = sk.WorldTransform;
                RenderPackedBoneMatrix3x4 identityBone{};
                sk.CurrPalette = { identityBone, identityBone };
                sk.PrevPalette = sk.CurrPalette;
                sk.SubmeshMaterials.resize(1);
                sk.SubmeshMaterials[0].RHIMaterialAsset = opaqueMat;
                w.Skins.push_back(sk);
                w.EntityToStableUUID[sk.EntityID] = sk.StableUUID;
            }
            return w;
        };

        // ---------------------------------------------------------------------
        // Subtest 1: Multi-view LOD independence without cross-view contamination
        // ---------------------------------------------------------------------
        {
            RenderWorld world = makeBaseWorld(false);
            SceneRenderSettings settings{};
            settings.EnableSkybox = false;
            settings.EnableParticles = false;
            settings.EnableShadows = false;
            settings.EnableTAA = false;
            settings.EnableGTAO = false;
            settings.EnableMeshLOD = true;
            settings.EnableLODTemporalDither = false;
            settings.ClearColor = { 0.02f, 0.02f, 0.04f, 1.0f };

            auto vtClose = MakeViewTargets(device, settings, kWidth, kHeight);
            auto vtFar = MakeViewTargets(device, settings, kWidth, kHeight);
            LOD_GPU_CHECK(vtClose && vtFar, "Allocate close and far RHIViewTargets");

            PerspectiveCamera camClose(50.0f, 1.0f, 0.1f, 200.0f);
            camClose.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 2.2f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                   glm::vec3(0.0f, 0.0f, 2.2f));
            PerspectiveCamera camFar(50.0f, 1.0f, 0.1f, 200.0f);
            camFar.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 45.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                 glm::vec3(0.0f, 0.0f, 45.0f));

            renderer.RenderWorldView(world, camClose, &color, &depth, settings, nullptr, vtClose, false, RenderViewKind::Main, 1.0f / 60.0f);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Render close Main view");
            const auto closeSel1 = renderer.GetLastProductViewContext().FindLastLODSelection(101u, UUID(100101ull));
            LOD_GPU_CHECK(closeSel1.has_value() && closeSel1->PrimaryLOD == 0u, "Close view selects LOD 0");

            renderer.RenderWorldView(world, camFar, &color, &depth, settings, nullptr, vtFar, false, RenderViewKind::SecondaryCamera, 1.0f / 60.0f);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Render far SecondaryCamera view");
            const auto farSel = renderer.GetLastProductViewContext().FindLastLODSelection(101u, UUID(100101ull));
            LOD_GPU_CHECK(farSel.has_value() && farSel->PrimaryLOD >= 2u, "Far view independently selects coarse LOD >= 2");

            renderer.RenderWorldView(world, camClose, &color, &depth, settings, nullptr, vtClose, false, RenderViewKind::Main, 1.0f / 60.0f);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Render close Main view second time");
            const auto closeSel2 = renderer.GetLastProductViewContext().FindLastLODSelection(101u, UUID(100101ull));
            LOD_GPU_CHECK(closeSel2.has_value() && closeSel2->PrimaryLOD == 0u &&
                          !closeSel2->IsTransitioning && closeSel2->ResetReasons == LODResetReason::None,
                          "Close view retains independent LOD history across interleaved far view render");
        }

        // ---------------------------------------------------------------------
        // Subtest 2: Temporal dither transitions under TAA + GTAO
        //            (opaque, cutout, animated skinned + object picking + settle)
        // ---------------------------------------------------------------------
        {
            RenderWorld world = makeBaseWorld(true);
            SceneRenderSettings settings{};
            settings.EnableSkybox = false;
            settings.EnableParticles = false;
            settings.EnableShadows = false;
            settings.EnableTAA = true;
            settings.EnableGTAO = true;
            settings.MSAASamples = 1u;
            settings.EnableMeshLOD = true;
            settings.EnableLODTemporalDither = true;
            settings.LODTransitionDuration = 0.25f;
            settings.ClearColor = { 0.02f, 0.02f, 0.04f, 1.0f };

            auto vtTAA = MakeViewTargets(device, settings, kWidth, kHeight);
            LOD_GPU_CHECK(vtTAA != nullptr, "Allocate TAA+GTAO RHIViewTargets");

            PerspectiveCamera camNear(50.0f, 1.0f, 0.1f, 200.0f);
            camNear.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 3.2f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                  glm::vec3(0.0f, 0.0f, 3.2f));
            PerspectiveCamera camMidFar(50.0f, 1.0f, 0.1f, 200.0f);
            camMidFar.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 16.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                    glm::vec3(0.0f, 0.0f, 16.0f));

            renderer.RenderWorldView(world, camNear, &color, &depth, settings, nullptr, vtTAA, true, RenderViewKind::Main, 0.05f);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Initial TAA frame near camera");

            // Smooth camera pullback without CameraCut + animate skinned bone slightly
            world.SceneRevision = 2ull;
            world.Skins[0].CurrPalette[1].Row0.w = 0.05f;
            renderer.RenderWorldView(world, camMidFar, &color, &depth, settings, nullptr, vtTAA, false, RenderViewKind::Main, 0.05f);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Transition frame under TAA + GTAO");

            const auto& viewCtx = renderer.GetLastProductViewContext();
            const std::array<std::pair<uint32_t, UUID>, 3> entities = {{
                { 101u, UUID(100101ull) },
                { 102u, UUID(100102ull) },
                { 103u, UUID(100103ull) }
            }};
            for (const auto& [eid, uid] : entities) {
                const auto sel = viewCtx.FindLastLODSelection(eid, uid);
                LOD_GPU_CHECK(sel.has_value() && sel->IsTransitioning &&
                              sel->TransitionProgress > 0.0f && sel->TransitionProgress < 1.0f &&
                              sel->OutgoingLOD != sel->PrimaryLOD,
                              "Entity enters active complementary temporal dither transition");
            }

            // Depth buffer must have zero interior holes during complementary dither transition
            const std::vector<uint8_t> depthBytes = ReadTextureBytes(depth);
            LOD_GPU_CHECK(depthBytes.size() == kWidth * kHeight * 4u, "Readback transition D32_FLOAT depth target");
            const std::array<glm::vec3, 3> centers = {{
                { -2.4f, 0.0f, 0.0f },
                {  0.0f, 0.0f, 0.0f },
                {  2.4f, 0.0f, 0.0f }
            }};
            const auto lodSnapshot = viewCtx.CaptureLODPickSnapshot();
            auto* picker = renderer.GetObjectPicker();
            LOD_GPU_CHECK(picker && picker->IsInitialized(), "Renderer object picker initialized");
            MaterialTextureCache pickTextures;
            for (size_t idx = 0; idx < centers.size(); ++idx) {
                uint32_t px = 0u, py = 0u;
                LOD_GPU_CHECK(ProjectWorldPoint(camMidFar, kWidth, kHeight, centers[idx], px, py),
                              "Project transitioning object center");
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const uint32_t sx = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(px) + dx, 0, static_cast<int>(kWidth) - 1));
                        const uint32_t sy = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(py) + dy, 0, static_cast<int>(kHeight) - 1));
                        float dVal = 1.0f;
                        std::memcpy(&dVal, depthBytes.data() + (static_cast<size_t>(sy) * kWidth + sx) * 4u, sizeof(float));
                        LOD_GPU_CHECK(dVal < 0.999f, "Zero interior depth holes mid-transition");
                    }
                }
                const ObjectPickResult pick = picker->PickDetailed(world, camMidFar, kWidth, kHeight, px, py, &pickTextures, &lodSnapshot);
                LOD_GPU_CHECK(pick.Valid && pick.EntityID == entities[idx].first,
                              "RHIObjectPicker accurately hits mid-transition opaque/cutout/skinned object");
            }

            // Advance until transition completes and verify TAA settles cleanly with no persistent ghosting
            for (int f = 0; f < 10; ++f) {
                ++world.SceneRevision;
                renderer.RenderWorldView(world, camMidFar, &color, &depth, settings, nullptr, vtTAA, false, RenderViewKind::Main, 0.05f);
                LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Advance LOD settle frame");
            }
            for (const auto& [eid, uid] : entities) {
                const auto sel = renderer.GetLastProductViewContext().FindLastLODSelection(eid, uid);
                LOD_GPU_CHECK(sel.has_value() && !sel->IsTransitioning && sel->TransitionProgress >= 0.999f,
                              "Entity settled out of dither transition");
            }

            const std::vector<uint8_t> settledA = ReadTextureBytes(color);
            for (int f = 0; f < 4; ++f) {
                ++world.SceneRevision;
                renderer.RenderWorldView(world, camMidFar, &color, &depth, settings, nullptr, vtTAA, false, RenderViewKind::Main, 0.016f);
            }
            const std::vector<uint8_t> settledB = ReadTextureBytes(color);
            LOD_GPU_CHECK(settledA.size() == settledB.size() && !settledA.empty(), "Readback settled TAA frames");
            int maxDiff = 0;
            for (size_t i = 0; i < settledA.size(); ++i) {
                maxDiff = std::max(maxDiff, std::abs(static_cast<int>(settledA[i]) - static_cast<int>(settledB[i])));
            }
            std::cout << "  TAA post-transition max channel diff across settled frames: " << maxDiff << "\n";
            LOD_GPU_CHECK(maxDiff <= 6, "Settled TAA frames show zero persistent temporal dither ghosting");
        }

        // ---------------------------------------------------------------------
        // Subtest 3: Complementary Blended LOD Transition Coverage Parity
        // ---------------------------------------------------------------------
        {
            RenderWorld world;
            world.SceneInstanceID = 9002ull;
            world.SceneRevision = 1ull;
            RenderMeshInstance meshInst{};
            meshInst.EntityID = 201u;
            meshInst.StableUUID = UUID(100201ull);
            meshInst.NativeMesh = blendedMesh;
            meshInst.NativeView = blendedMesh->CaptureView();
            meshInst.Material.RHIMaterialAsset = blendedMat;
            meshInst.CastsShadows = false;
            world.Meshes.push_back(meshInst);
            world.EntityToStableUUID[meshInst.EntityID] = meshInst.StableUUID;

            SceneRenderSettings settings{};
            settings.EnableSkybox = false;
            settings.EnableParticles = false;
            settings.EnableShadows = false;
            settings.EnableTAA = true;
            settings.EnableGTAO = false;
            settings.EnableMeshLOD = true;
            settings.EnableLODTemporalDither = false;
            settings.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };

            auto vtBlendRef = MakeViewTargets(device, settings, kWidth, kHeight);
            PerspectiveCamera camNear(50.0f, 1.0f, 0.1f, 200.0f);
            camNear.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                  glm::vec3(0.0f, 0.0f, 3.0f));
            PerspectiveCamera camMidFar(50.0f, 1.0f, 0.1f, 200.0f);
            camMidFar.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 14.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                    glm::vec3(0.0f, 0.0f, 14.0f));

            // Single-layer settled reference at camMidFar
            renderer.RenderWorldView(world, camMidFar, &color, &depth, settings, nullptr, vtBlendRef, true, RenderViewKind::Main, 0.05f);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Render settled single-layer blended reference");
            const std::vector<uint8_t> refBytes = ReadTextureBytes(color);

            auto sampleCenterGreen = [](const std::vector<uint8_t>& rgba) -> double {
                double sum = 0.0;
                int count = 0;
                for (uint32_t y = kHeight / 2u - 2u; y <= kHeight / 2u + 2u; ++y) {
                    for (uint32_t x = kWidth / 2u - 2u; x <= kWidth / 2u + 2u; ++x) {
                        sum += static_cast<double>(rgba[(static_cast<size_t>(y) * kWidth + x) * 4u + 1u]);
                        ++count;
                    }
                }
                return sum / static_cast<double>(count);
            };
            const double refGreen = sampleCenterGreen(refBytes);
            LOD_GPU_CHECK(refGreen > 20.0, "Blended reference center green is non-zero");

            // Now measure active complementary dither frame (TransitionProgress ~ 0.5)
            settings.EnableLODTemporalDither = true;
            settings.LODTransitionDuration = 0.2f;
            auto vtBlendDither = MakeViewTargets(device, settings, kWidth, kHeight);
            renderer.RenderWorldView(world, camNear, &color, &depth, settings, nullptr, vtBlendDither, true, RenderViewKind::Main, 0.10f);
            ++world.SceneRevision;
            renderer.RenderWorldView(world, camMidFar, &color, &depth, settings, nullptr, vtBlendDither, false, RenderViewKind::Main, 0.10f);
            const auto blendSel = renderer.GetLastProductViewContext().FindLastLODSelection(201u, UUID(100201ull));
            LOD_GPU_CHECK(blendSel.has_value() && blendSel->IsTransitioning, "Blended mesh in active dither transition");
            const double ditherGreen = sampleCenterGreen(ReadTextureBytes(color));
            const double ratio = ditherGreen / refGreen;
            std::cout << "  Blended transition center green ratio vs single-layer ref: " << ratio << "\n";
            LOD_GPU_CHECK(ratio > 0.78 && ratio < 1.22,
                          "Complementary dither blended coverage matches single layer without doubled opacity spike");
        }

        // ---------------------------------------------------------------------
        // Subtest 4: 4x MSAA Parity (MSAASamples = 4, EnableTAA = false, Phase == 0)
        // ---------------------------------------------------------------------
        {
            RenderWorld world = makeBaseWorld(false);
            SceneRenderSettings settings{};
            settings.EnableSkybox = false;
            settings.EnableParticles = false;
            settings.EnableShadows = false;
            settings.EnableTAA = false;
            settings.EnableGTAO = false;
            settings.MSAASamples = 4u;
            settings.EnableMeshLOD = true;
            settings.EnableLODTemporalDither = true;
            settings.LODTransitionDuration = 0.25f;
            settings.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };

            auto vtMSAA = MakeViewTargets(device, settings, kWidth, kHeight);
            LOD_GPU_CHECK(vtMSAA != nullptr, "Allocate 4x MSAA RHIViewTargets");

            PerspectiveCamera camNear(50.0f, 1.0f, 0.1f, 200.0f);
            camNear.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 3.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                  glm::vec3(0.0f, 0.0f, 3.0f));
            PerspectiveCamera camMidFar(50.0f, 1.0f, 0.1f, 200.0f);
            camMidFar.SetViewMatrix(glm::lookAtRH(glm::vec3(0.0f, 0.0f, 14.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                                    glm::vec3(0.0f, 0.0f, 14.0f));

            renderer.RenderWorldView(world, camNear, &color, &depth, settings, nullptr, vtMSAA, true, RenderViewKind::Main, 0.05f);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Render initial 4x MSAA frame");
            ++world.SceneRevision;
            renderer.RenderWorldView(world, camMidFar, &color, &depth, settings, nullptr, vtMSAA, false, RenderViewKind::Main, 0.05f);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Render transitioning 4x MSAA frame");

            const auto& ctx = renderer.GetLastProductViewContext();
            const auto msaaSel = ctx.FindLastLODSelection(101u, UUID(100101ull));
            LOD_GPU_CHECK(msaaSel.has_value() && msaaSel->IsTransitioning, "4x MSAA object in active transition");
            LOD_GPU_CHECK(ctx.GetCurrentLODTemporalPhase() == 0.0f, "4x MSAA locks temporal dither phase to 0.0");

            const std::vector<uint8_t> resolved = ReadTextureBytes(color);
            LOD_GPU_CHECK(resolved.size() == kWidth * kHeight * 4u, "Readback resolved 4x MSAA target");
            for (uint32_t y = kHeight / 2u - 1u; y <= kHeight / 2u + 1u; ++y) {
                for (uint32_t x = kWidth / 2u - 1u; x <= kWidth / 2u + 1u; ++x) {
                    const size_t idx = (static_cast<size_t>(y) * kWidth + x) * 4u;
                    LOD_GPU_CHECK(resolved[idx] > 20u, "Resolved 4x MSAA center has no dither coverage holes");
                }
            }
        }

        // ---------------------------------------------------------------------
        // Subtest 5: Batch 3 CSM Shadow-Caster LOD Scale Fixture
        //            (Triangle reduction, off-camera casters, solid & cutout parity)
        // ---------------------------------------------------------------------
        {
            auto makeSphereLODLevel = [](float radius, uint32_t stacks, uint32_t sectors, float relErr, float objErr) {
                RHIMeshLODLevelInput lvl{};
                RHIMesh::GenerateSphere(radius, stacks, sectors, lvl.Vertices, lvl.Indices);
                lvl.RelativeError = relErr;
                lvl.ObjectSpaceError = objErr;
                return lvl;
            };
            auto sphere4LOD = std::make_shared<RHIMesh>();
            const float sphereRadius = 0.75f;
            std::vector<RHIMeshLODLevelInput> sphereLevels = {
                makeSphereLODLevel(sphereRadius, 24u, 32u, 0.0f, 0.0f),
                makeSphereLODLevel(sphereRadius, 16u, 24u, 0.008f, 0.008f * sphereRadius),
                makeSphereLODLevel(sphereRadius, 12u, 16u, 0.020f, 0.020f * sphereRadius),
                makeSphereLODLevel(sphereRadius, 8u, 12u, 0.045f, 0.045f * sphereRadius)
            };
            LOD_GPU_CHECK(sphere4LOD->InitWithLODs(sphereLevels, "ShadowSphere4LOD"),
                          "Create 4-LOD sphere mesh for shadow tests");

            auto floorMesh = RHIMesh::CreatePlane(120.0f, 120.0f, 1u, 1u);
            LOD_GPU_CHECK(floorMesh != nullptr, "Create shadow receiver floor plane");

            RHIMaterialDesc floorMatDesc{};
            floorMatDesc.CullMode = CullMode::None;
            floorMatDesc.BaseColor = { 0.85f, 0.85f, 0.85f, 1.0f };
            floorMatDesc.Roughness = 0.9f;
            auto floorMat = std::make_shared<RHIMaterial>(floorMatDesc);

            auto shadowCutoutTex = std::make_shared<RHITexture>();
            auto shadowCutoutDesc = RHITextureDesc::RenderTarget2D(16u, 16u, RHITextureFormat::RGBA8_UNORM, "ShadowCutoutTex");
            shadowCutoutDesc.Usage = RHITextureUsage::ShaderResource;
            LOD_GPU_CHECK(shadowCutoutTex->Init(shadowCutoutDesc) && UploadSolidAlphaTexture(shadowCutoutTex, 255u),
                          "Upload cutout shadow caster texture");
            RHIMaterialDesc shadowCutoutMatDesc = floorMatDesc;
            shadowCutoutMatDesc.SurfaceType = SurfaceType::Cutout;
            shadowCutoutMatDesc.AlphaCutoff = 0.5f;
            auto shadowCutoutMat = std::make_shared<RHIMaterial>(shadowCutoutMatDesc);
            shadowCutoutMat->SetShadingModel(RHIShadingModel::TexturedPBR);
            shadowCutoutMat->SetTexture(RHITextureSlot::Albedo, shadowCutoutTex);

            auto computeShadowMaskIoU = [](const std::vector<uint8_t>& unlit,
                                           const std::vector<uint8_t>& refImg,
                                           const std::vector<uint8_t>& testImg,
                                           size_t& outRefDarkCount,
                                           size_t& outTestDarkCount) -> double {
                size_t interCount = 0u, unionCount = 0u;
                outRefDarkCount = 0u;
                outTestDarkCount = 0u;
                if (unlit.size() != refImg.size() || unlit.size() != testImg.size()) return 0.0;
                for (size_t i = 0; i < unlit.size(); i += 4u) {
                    const int baseSum = static_cast<int>(unlit[i]) + unlit[i + 1] + unlit[i + 2];
                    const int refSum = static_cast<int>(refImg[i]) + refImg[i + 1] + refImg[i + 2];
                    const int testSum = static_cast<int>(testImg[i]) + testImg[i + 1] + testImg[i + 2];
                    const bool refDark = (baseSum > refSum + 24);
                    const bool testDark = (baseSum > testSum + 24);
                    if (refDark) ++outRefDarkCount;
                    if (testDark) ++outTestDarkCount;
                    if (refDark && testDark) ++interCount;
                    if (refDark || testDark) ++unionCount;
                }
                return unionCount > 0u ? (static_cast<double>(interCount) / static_cast<double>(unionCount)) : 0.0;
            };

            RenderWorld shadowWorld;
            shadowWorld.SceneInstanceID = 9003ull;
            shadowWorld.SceneRevision = 1ull;
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.25f, 0.45f, 0.86f));
            sun.Intensity = 2.0f;
            sun.AmbientIntensity = 0.15f;
            sun.CastsShadows = true;
            sun.ShadowQuality = 0; // 1024 per cascade -> clear outer-cascade texel scaling
            sun.MaxShadowDistance = 60.0f;
            shadowWorld.DirectionalLight = sun;

            RenderMeshInstance floorInst{};
            floorInst.EntityID = 300u;
            floorInst.StableUUID = UUID(100300ull);
            floorInst.NativeMesh = floorMesh;
            floorInst.NativeView = floorMesh->CaptureView();
            floorInst.Material.RHIMaterialAsset = floorMat;
            floorInst.CastsShadows = false;
            shadowWorld.Meshes.push_back(floorInst);

            auto addSphereCaster = [&](uint32_t eid, const glm::vec3& pos, const std::shared_ptr<RHIMaterial>& mat) {
                RenderMeshInstance inst{};
                inst.EntityID = eid;
                inst.StableUUID = UUID(100000ull + eid);
                inst.NativeMesh = sphere4LOD;
                inst.NativeView = sphere4LOD->CaptureView();
                inst.WorldTransform = glm::translate(glm::mat4(1.0f), pos);
                inst.Material.RHIMaterialAsset = mat;
                inst.CastsShadows = true;
                shadowWorld.Meshes.push_back(inst);
            };
            addSphereCaster(301u, { -2.2f, 1.0f, -2.0f }, floorMat);   // near cascade solid
            addSphereCaster(302u, {  2.2f, 1.0f, -4.0f }, shadowCutoutMat); // near cutout
            addSphereCaster(303u, {  0.0f, 1.0f, -15.0f }, floorMat);  // mid cascade solid
            addSphereCaster(304u, { -3.0f, 1.1f, -28.0f }, floorMat);  // far cascade solid
            addSphereCaster(305u, {  2.5f, 1.1f, -34.0f }, floorMat);  // far cascade solid
            // Off-camera caster placed strictly behind camPos=(0, 8, 10) whose shadow falls onto visible floor near (-1.2, 0, -2.5)
            addSphereCaster(306u, {  2.6f, 6.8f, 12.2f }, floorMat);
            const size_t offCameraMeshIdx = shadowWorld.Meshes.size() - 1u;

            PerspectiveCamera camShadow(55.0f, 1.0f, 0.2f, 120.0f);
            camShadow.SetViewMatrix(
                glm::lookAtRH(glm::vec3(0.0f, 8.0f, 10.0f), glm::vec3(0.0f, 0.0f, -10.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(0.0f, 8.0f, 10.0f));
            LOD_GPU_CHECK(!FrustumIntersectsBounds(
                              camShadow.GetViewProjectionMatrixZO(),
                              shadowWorld.Meshes[offCameraMeshIdx].WorldTransform,
                              sphere4LOD->GetBoundingMin(), sphere4LOD->GetBoundingMax()),
                          "Off-camera caster is strictly outside main camera frustum");

            SceneRenderSettings shadowSettings{};
            shadowSettings.EnableSkybox = false;
            shadowSettings.EnableParticles = false;
            shadowSettings.EnableTAA = false;
            shadowSettings.EnableGTAO = false;
            shadowSettings.ShadowCascadeCount = 4u;
            shadowSettings.EnableMeshLOD = true;
            shadowSettings.EnableLODTemporalDither = false;
            shadowSettings.ClearColor = { 0.02f, 0.02f, 0.04f, 1.0f };

            auto vtShadow = MakeViewTargets(device, shadowSettings, kWidth, kHeight);
            LOD_GPU_CHECK(vtShadow != nullptr, "Allocate RHIViewTargets for CSM shadow LOD test");

            shadowSettings.EnableShadows = false;
            renderer.RenderWorldView(shadowWorld, camShadow, &color, &depth, shadowSettings, nullptr, vtShadow, true);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Render CSM baseline without shadows");
            const std::vector<uint8_t> csmUnlit = ReadTextureBytes(color);

            shadowSettings.EnableShadows = true;
            shadowSettings.EnableShadowLOD = false;
            ++shadowWorld.SceneRevision;
            renderer.RenderWorldView(shadowWorld, camShadow, &color, &depth, shadowSettings, nullptr, vtShadow, false);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Render CSM with EnableShadowLOD=false reference");
            const std::vector<uint8_t> csmRef = ReadTextureBytes(color);

            shadowSettings.EnableShadowLOD = true;
            shadowSettings.ShadowLODMaxTexelError = 1.5f;
            ++shadowWorld.SceneRevision;
            renderer.RenderWorldView(shadowWorld, camShadow, &color, &depth, shadowSettings, nullptr, vtShadow, false);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Render CSM with EnableShadowLOD=true");
            const auto csmStats = renderer.GetCascadedShadows().GetLastShadowLODStats();
            const std::vector<uint8_t> csmLOD = ReadTextureBytes(color);

            LOD_GPU_CHECK(csmStats.EvaluatedCasters > 0u && csmStats.LOD0BaselineTriangles > 0ull &&
                          csmStats.SubmittedTriangles < csmStats.LOD0BaselineTriangles,
                          "CSM shadow LOD reduces submitted shadow-caster triangles across cascades");
            const uint32_t coarseDraws = csmStats.PerLODDrawCounts[1] + csmStats.PerLODDrawCounts[2] + csmStats.PerLODDrawCounts[3];
            LOD_GPU_CHECK(coarseDraws > 0u, "CSM selects coarser shadow LODs in outer cascades");

            size_t csmRefDark = 0u, csmLODDark = 0u;
            const double csmIoU = computeShadowMaskIoU(csmUnlit, csmRef, csmLOD, csmRefDark, csmLODDark);
            std::cout << "  CSM Shadow LOD tris: " << csmStats.SubmittedTriangles << " / " << csmStats.LOD0BaselineTriangles
                      << " (IoU=" << csmIoU << ", refDark=" << csmRefDark << ", lodDark=" << csmLODDark << ")\n";
            LOD_GPU_CHECK(csmRefDark > 40u && csmLODDark > 40u && csmIoU >= 0.85,
                          "CSM shadow LOD silhouette/contact parity matches LOD0 reference");

            // Verify off-camera caster independently contributes shadows onto the visible floor
            shadowWorld.Meshes[offCameraMeshIdx].CastsShadows = false;
            ++shadowWorld.SceneRevision;
            renderer.RenderWorldView(shadowWorld, camShadow, &color, &depth, shadowSettings, nullptr, vtShadow, false);
            const std::vector<uint8_t> csmNoOffCam = ReadTextureBytes(color);
            size_t offCamShadowPixels = 0u;
            for (size_t i = 0; i < csmLOD.size(); i += 4u) {
                const int sNo = static_cast<int>(csmNoOffCam[i]) + csmNoOffCam[i + 1] + csmNoOffCam[i + 2];
                const int sOn = static_cast<int>(csmLOD[i]) + csmLOD[i + 1] + csmLOD[i + 2];
                if (sNo > sOn + 24) ++offCamShadowPixels;
            }
            LOD_GPU_CHECK(offCamShadowPixels > 10u, "Off-camera caster casts shadow onto visible floor independently of camera frustum");
            shadowWorld.Meshes[offCameraMeshIdx].CastsShadows = true;

            // Light + camera movement parity
            shadowWorld.DirectionalLight->Direction = glm::normalize(glm::vec3(-0.35f, 0.72f, 0.59f));
            camShadow.SetViewMatrix(
                glm::lookAtRH(glm::vec3(1.5f, 8.5f, 11.0f), glm::vec3(0.0f, 0.0f, -12.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(1.5f, 8.5f, 11.0f));
            ++shadowWorld.SceneRevision;
            renderer.RenderWorldView(shadowWorld, camShadow, &color, &depth, shadowSettings, nullptr, vtShadow, false);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "CSM shadow LOD remains valid under light & camera motion");

            // -----------------------------------------------------------------
            // Subtest 6: Batch 3 Local Shadow (Spot Light) LOD Reduction,
            //            Cache Invalidation & Solid+Cutout Parity
            // -----------------------------------------------------------------
            shadowWorld.DirectionalLight->CastsShadows = false;
            shadowWorld.DirectionalLight->Intensity = 0.0f;
            shadowWorld.DirectionalLight->AmbientIntensity = 0.05f;
            shadowWorld.Meshes.clear();
            shadowWorld.Meshes.push_back(floorInst);
            addSphereCaster(401u, { -1.2f, 1.0f,  0.0f }, floorMat);   // close to spot
            addSphereCaster(402u, { -2.2f, 1.0f, -9.0f }, floorMat);   // further from spot

            RenderSpotLight spot{};
            spot.EntityID = 500u;
            spot.Position = { 2.0f, 12.0f, 8.0f };
            spot.Direction = glm::normalize(glm::vec3(-0.5f, 0.0f, -6.0f) - spot.Position);
            spot.Range = 50.0f;
            spot.Intensity = 6500.0f;
            spot.InnerAngle = 25.0f;
            spot.OuterAngle = 45.0f;
            shadowWorld.SpotLights = { spot };

            PerspectiveCamera camSpot(55.0f, 1.0f, 0.2f, 120.0f);
            camSpot.SetViewMatrix(
                glm::lookAtRH(glm::vec3(4.0f, 10.0f, 12.0f), glm::vec3(-0.5f, 0.0f, -6.0f), glm::vec3(0.0f, 1.0f, 0.0f)),
                glm::vec3(4.0f, 10.0f, 12.0f));
            shadowSettings.LocalShadowResolution = 512u;

            shadowSettings.EnableShadows = false;
            ++shadowWorld.SceneRevision;
            renderer.RenderWorldView(shadowWorld, camSpot, &color, &depth, shadowSettings, nullptr, vtShadow, true);
            const std::vector<uint8_t> spotUnlit = ReadTextureBytes(color);

            shadowSettings.EnableShadows = true;
            shadowSettings.EnableShadowLOD = false;
            ++shadowWorld.SceneRevision;
            renderer.RenderWorldView(shadowWorld, camSpot, &color, &depth, shadowSettings, nullptr, vtShadow, false);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetLocalShadows().GetDrawCount() > 0u,
                          "Local shadow renders LOD0 reference");

            shadowSettings.EnableShadowLOD = true;
            ++shadowWorld.SceneRevision;
            renderer.RenderWorldView(shadowWorld, camSpot, &color, &depth, shadowSettings, nullptr, vtShadow, false);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetLocalShadows().GetDrawCount() > 0u,
                          "Toggling EnableShadowLOD invalidates local shadow cache and redraws");

            // Second identical render with solid casters hits local shadow cache
            renderer.RenderWorldView(shadowWorld, camSpot, &color, &depth, shadowSettings, nullptr, vtShadow, false);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetLocalShadows().GetDrawCount() == 0u,
                          "Steady local shadow LOD frame reuses cached atlas");

            // Add textured cutout caster and verify solid + cutout local shadow parity & triangle reduction
            addSphereCaster(403u, {  1.5f, 1.0f, -11.0f }, shadowCutoutMat);
            shadowSettings.EnableShadowLOD = false;
            ++shadowWorld.SceneRevision;
            renderer.RenderWorldView(shadowWorld, camSpot, &color, &depth, shadowSettings, nullptr, vtShadow, false);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful(), "Local shadow solid+cutout LOD0 reference");
            const std::vector<uint8_t> spotRef = ReadTextureBytes(color);

            shadowSettings.EnableShadowLOD = true;
            ++shadowWorld.SceneRevision;
            renderer.RenderWorldView(shadowWorld, camSpot, &color, &depth, shadowSettings, nullptr, vtShadow, false);
            LOD_GPU_CHECK(renderer.WasLastRenderSuccessful() && renderer.GetLocalShadows().GetDrawCount() > 0u,
                          "Local shadow solid+cutout with EnableShadowLOD=true");
            const auto localStats = renderer.GetLocalShadows().GetLastShadowLODStats();
            const std::vector<uint8_t> spotLOD = ReadTextureBytes(color);

            LOD_GPU_CHECK(localStats.EvaluatedCasters > 0u && localStats.SubmittedTriangles < localStats.LOD0BaselineTriangles,
                          "Local spot shadow LOD reduces submitted caster triangles");
            size_t spotRefDark = 0u, spotLODDark = 0u;
            const double spotIoU = computeShadowMaskIoU(spotUnlit, spotRef, spotLOD, spotRefDark, spotLODDark);
            std::cout << "  Local Shadow LOD tris: " << localStats.SubmittedTriangles << " / " << localStats.LOD0BaselineTriangles
                      << " (IoU=" << spotIoU << ", refDark=" << spotRefDark << ", lodDark=" << spotLODDark << ")\n";
            LOD_GPU_CHECK(spotRefDark > 20u && spotLODDark > 20u && spotIoU >= 0.85,
                          "Local shadow LOD silhouette/contact parity matches LOD0 reference");
        }

        LOD_GPU_CHECK(GetRHIValidationErrorCount() == initialValidationErrors,
                      "Zero new RHI/API validation errors across all Batch 2 and Batch 3 GPU LOD tests");
        return true;
    }
} // namespace

int main(int argc, char** argv) {
    const Axle::RHI::RHIType backend = ParseBackendArg(argc, argv);
    const char* name = (backend == Axle::RHI::RHIType::Vulkan) ? "Vulkan" : "D3D12";
    std::cout << "Running Test_LODRenderingGPU on " << name << "...\n";
    if (!RunBatch2Tests(backend)) {
        std::cerr << "Test_LODRenderingGPU FAILED on " << name << ".\n";
        return 1;
    }
    std::cout << "Test_LODRenderingGPU PASSED on " << name << ".\n";
    return 0;
}
