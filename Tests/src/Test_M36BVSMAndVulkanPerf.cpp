#include <Kite/AssetSerializer.hpp>
#include <Kite/ClusterDAGData.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/VirtualShadowMapData.hpp>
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
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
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
                              const RHI::RHITexture& tex,
                              RHI::RHIResourceLayout curLayout,
                              std::vector<uint32_t>& outPixels) {
        using namespace Kite::RHI;
        const uint32_t w = tex.GetWidth();
        const uint32_t h = tex.GetHeight();
        const uint32_t align = std::max<uint32_t>(
            256u,
            device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        const uint32_t rawRowBytes = w * 4u;
        const uint32_t rowPitch = (rawRowBytes + align - 1u) & ~(align - 1u);
        const uint64_t byteSize = static_cast<uint64_t>(rowPitch) * h;

        RHIBuffer rb;
        RHIBufferDesc rbDesc{};
        rbDesc.Size = byteSize;
        rbDesc.MemoryLocation = RHIMemoryLocation::HostReadback;
        rbDesc.DebugName = "M36BVSMPerfReadback";
        if (!rb.Init(rbDesc)) {
            return false;
        }
        RHICommandBuffer cmd;
        if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(tex.AcquireLease());
        cmd.KeepAlive(rb.AcquireLease());
        if (curLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), curLayout, RHIResourceLayout::CopySource);
        }
        nri::TextureDataLayoutDesc dl{};
        dl.offset = 0ull;
        dl.rowPitch = rowPitch;
        dl.slicePitch = static_cast<uint32_t>(byteSize);
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(w);
        region.height = static_cast<nri::Dim_t>(h);
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
        if (curLayout != RHIResourceLayout::CopySource) {
            cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, curLayout);
        }
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
            return false;
        }
        const auto* mapped = static_cast<const uint8_t*>(rb.Map());
        if (!mapped) return false;
        outPixels.resize(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w,
                        mapped + static_cast<size_t>(y) * rowPitch,
                        rawRowBytes);
        }
        rb.Unmap();
        return true;
    }

    double ComputePSNR(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        if (a.empty() || a.size() != b.size()) return 0.0;
        double sumSq = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            const uint32_t pa = a[i];
            const uint32_t pb = b[i];
            for (uint32_t c = 0u; c < 3u; ++c) {
                const double da = static_cast<double>((pa >> (c * 8u)) & 0xFFu);
                const double db = static_cast<double>((pb >> (c * 8u)) & 0xFFu);
                const double d = da - db;
                sumSq += d * d;
            }
        }
        const double mse = sumSq / static_cast<double>(a.size() * 3u);
        if (mse <= 1e-12) return 120.0;
        return 10.0 * std::log10((255.0 * 255.0) / mse);
    }

    double Percentile(std::vector<double> values, double q) {
        if (values.empty()) return 0.0;
        std::sort(values.begin(), values.end());
        const double pos = q * static_cast<double>(values.size() - 1u);
        const size_t lo = static_cast<size_t>(std::floor(pos));
        const size_t hi = std::min(values.size() - 1u, lo + 1u);
        const double t = pos - static_cast<double>(lo);
        return values[lo] * (1.0 - t) + values[hi] * t;
    }

    KiteMeshSource MakeWaveTerrainMesh(uint32_t gridN, const std::string& name) {
        KiteMeshSource src{};
        src.Name = name;
        const uint32_t stride = gridN + 1u;
        src.Vertices.resize(static_cast<size_t>(stride) * stride);
        src.Normals.resize(static_cast<size_t>(stride) * stride);
        src.UVs.resize(static_cast<size_t>(stride) * stride);

        constexpr float kExtent = 4.6f;
        for (uint32_t z = 0u; z <= gridN; ++z) {
            const float v = static_cast<float>(z) / static_cast<float>(gridN);
            const float wz = (v - 0.5f) * kExtent;
            for (uint32_t x = 0u; x <= gridN; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(gridN);
                const float wx = (u - 0.5f) * kExtent;
                const float wy = 0.42f * std::sin(wx * 1.4f) * std::cos(wz * 1.3f);
                const float dX = 0.42f * 1.4f * std::cos(wx * 1.4f) * std::cos(wz * 1.3f);
                const float dZ = -0.42f * 1.3f * std::sin(wx * 1.4f) * std::sin(wz * 1.3f);
                const size_t idx = static_cast<size_t>(z) * stride + x;
                src.Vertices[idx] = { wx, wy, wz };
                src.Normals[idx] = glm::normalize(glm::vec3(-dX, 1.0f, -dZ));
                src.UVs[idx] = { u * 4.0f, v * 4.0f };
            }
        }
        src.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6ull);
        for (uint32_t z = 0u; z < gridN; ++z) {
            for (uint32_t x = 0u; x < gridN; ++x) {
                const uint32_t i00 = z * stride + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + stride;
                const uint32_t i11 = i01 + 1u;
                src.Indices.insert(src.Indices.end(), { i00, i01, i10, i10, i01, i11 });
            }
        }
        src.BoundingSize = { kExtent, 1.0f, kExtent };
        src.HalfExtent = { kExtent * 0.5f, 0.5f, kExtent * 0.5f };
        return src;
    }

    KiteMeshSource MakeTorusMesh(uint32_t majorSegs, uint32_t minorSegs, float majorR, float minorR, const std::string& name) {
        KiteMeshSource src{};
        src.Name = name;
        const uint32_t rowStride = minorSegs + 1u;
        src.Vertices.reserve(static_cast<size_t>(majorSegs + 1u) * rowStride);
        src.Normals.reserve(static_cast<size_t>(majorSegs + 1u) * rowStride);
        src.UVs.reserve(static_cast<size_t>(majorSegs + 1u) * rowStride);

        constexpr float kTwoPi = 6.28318530718f;
        for (uint32_t i = 0u; i <= majorSegs; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(majorSegs);
            const float theta = u * kTwoPi;
            const float ct = std::cos(theta);
            const float st = std::sin(theta);
            for (uint32_t j = 0u; j <= minorSegs; ++j) {
                const float v = static_cast<float>(j) / static_cast<float>(minorSegs);
                const float phi = v * kTwoPi;
                const float cp = std::cos(phi);
                const float sp = std::sin(phi);
                const float r = majorR + minorR * cp;
                src.Vertices.push_back({ r * ct, minorR * sp, r * st });
                src.Normals.push_back(glm::normalize(glm::vec3(cp * ct, sp, cp * st)));
                src.UVs.push_back({ u * 4.0f, v * 2.0f });
            }
        }
        src.Indices.reserve(static_cast<size_t>(majorSegs) * minorSegs * 6ull);
        for (uint32_t i = 0u; i < majorSegs; ++i) {
            for (uint32_t j = 0u; j < minorSegs; ++j) {
                const uint32_t i00 = i * rowStride + j;
                const uint32_t i10 = (i + 1u) * rowStride + j;
                const uint32_t i01 = i00 + 1u;
                const uint32_t i11 = i10 + 1u;
                src.Indices.insert(src.Indices.end(), { i00, i10, i01, i01, i10, i11 });
            }
        }
        const float outer = majorR + minorR;
        src.BoundingSize = { outer * 2.0f, minorR * 2.0f, outer * 2.0f };
        src.HalfExtent = { outer, minorR, outer };
        return src;
    }

    KiteMeshSource MakeArchDomeMesh(uint32_t gridN, const std::string& name) {
        KiteMeshSource src{};
        src.Name = name;
        const uint32_t stride = gridN + 1u;
        src.Vertices.resize(static_cast<size_t>(stride) * stride);
        src.Normals.resize(static_cast<size_t>(stride) * stride);
        src.UVs.resize(static_cast<size_t>(stride) * stride);

        constexpr float kRadius = 2.2f;
        for (uint32_t z = 0u; z <= gridN; ++z) {
            const float v = static_cast<float>(z) / static_cast<float>(gridN);
            const float dz = (v - 0.5f) * 2.0f;
            for (uint32_t x = 0u; x <= gridN; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(gridN);
                const float dx = (u - 0.5f) * 2.0f;
                const float r2 = std::min(1.0f, dx * dx + dz * dz);
                const float y = (1.0f - r2) * 1.4f + 0.15f * std::cos(dx * 6.0f) * std::cos(dz * 6.0f);
                const size_t idx = static_cast<size_t>(z) * stride + x;
                src.Vertices[idx] = { dx * kRadius, y, dz * kRadius };
                src.Normals[idx] = glm::normalize(glm::vec3(2.8f * dx / kRadius, 1.0f, 2.8f * dz / kRadius));
                src.UVs[idx] = { u * 2.0f, v * 2.0f };
            }
        }
        src.Indices.reserve(static_cast<size_t>(gridN) * gridN * 6ull);
        for (uint32_t z = 0u; z < gridN; ++z) {
            for (uint32_t x = 0u; x < gridN; ++x) {
                const uint32_t i00 = z * stride + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + stride;
                const uint32_t i11 = i01 + 1u;
                src.Indices.insert(src.Indices.end(), { i00, i01, i10, i10, i01, i11 });
            }
        }
        src.BoundingSize = { kRadius * 2.0f, 1.7f, kRadius * 2.0f };
        src.HalfExtent = { kRadius, 0.85f, kRadius };
        return src;
    }

    struct CookedStaticAsset {
        std::string Name;
        KiteMeshSource Source;
        StaticMeshLODChain LODChain;
        StaticMeshletData Meshlets;
        StaticClusterDAGData ClusterDAG;
        std::vector<uint8_t> CBVHBlob;
    };

    bool BuildCookedStaticAssets(std::vector<CookedStaticAsset>& outAssets) {
        outAssets.clear();
        std::array<KiteMeshSource, 3> sources = {
            MakeWaveTerrainMesh(96u, "M36BPerfTerrain"),
            MakeTorusMesh(96u, 48u, 1.9f, 0.72f, "M36BPerfTorus"),
            MakeArchDomeMesh(64u, "M36BPerfDome")
        };

        for (size_t i = 0; i < sources.size(); ++i) {
            CookedStaticAsset asset{};
            asset.Name = sources[i].Name;
            asset.Source = std::move(sources[i]);
            std::vector<uint8_t> kitebinBytes;
            if (!Check(AssetSerializer::SerializeKiteBinaryWithDerived(
                           asset.Source,
                           kitebinBytes,
                           SHA256Digest{},
                           StaticMeshLODProfile{}, true,
                           StaticMeshletProfile{}, true,
                           {},
                           &asset.LODChain,
                           &asset.Meshlets,
                           StaticClusterDAGProfile{}, true, &asset.ClusterDAG),
                       "SerializeKiteBinaryWithDerived failed for " + asset.Name)) {
                return false;
            }
            std::string err;
            if (!Check(StaticClusterDAGBuilder::PackGPUBVHBlob(asset.ClusterDAG, asset.CBVHBlob, &err, true),
                       "PackGPUBVHBlob failed for " + asset.Name + ": " + err)) {
                return false;
            }
            outAssets.push_back(std::move(asset));
        }
        return true;
    }

    struct PerfOptions {
        uint32_t ActiveFrames = 8u;
        bool EnableValidation = true;
        bool RunD3D12 = true;
        bool RunVulkan = true;
    };

    struct BackendPerfResult {
        bool Ran = false;
        bool GpuValid = false;
        double VsmMarkP50Ms = 0.0;
        double VsmDirtyP50Ms = 0.0;
        double VsmCullP50Ms = 0.0;
        double VsmRasterP50Ms = 0.0;
        double VsmTotalP50Ms = 0.0;
        double GpuFrameP50Ms = 0.0;
        std::vector<uint32_t> CleanFramePixels;
    };

    bool RunBackendPerf(RHI::RHIType backend,
                        const std::vector<CookedStaticAsset>& staticAssets,
                        const PerfOptions& opts,
                        BackendPerfResult& outResult) {
        outResult = {};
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
        devDesc.EnableValidation = opts.EnableValidation;
        if (!device.Init(devDesc)) {
            std::cout << "[WARN] Headless " << tag << " unavailable; skipping M36B perf backend.\n";
            return true;
        }

        const auto& caps = device.GetCapabilities();
        if (!caps.SupportsR32UIntStorageAtomics || !caps.SupportsMeshShaderInterface) {
            std::cout << "[WARN] " << tag << " lacks VSM/MeshShader capabilities; skipping.\n";
            RHI::RHIDevice::Get().Shutdown();
            return true;
        }

        struct DeviceCleanupGuard {
            ~DeviceCleanupGuard() {
                RHI::RHIBindlessRegistry::Get().Shutdown();
                RHI::RHIPipelineCache::Get().Clear();
                RHI::RHIDevice::Get().Shutdown();
                if (RHI::RHIShaderCompiler::Get().IsInitialized()) {
                    RHI::RHIShaderCompiler::Get().Shutdown();
                }
            }
        } devGuard;

        bool ok = true;
        const uint64_t valErrorsStart = RHI::GetRHIValidationErrorCount();

        RHISceneRenderer renderer;
        if (!Check(renderer.Init(device, false), std::string(tag) + ": RHISceneRenderer::Init failed")) {
            return false;
        }
        struct RendererGuard {
            RHI::RHIDevice* Dev = nullptr;
            RHISceneRenderer* Renderer = nullptr;
            ~RendererGuard() {
                if (Dev) Dev->WaitIdle();
                if (Renderer) Renderer->Shutdown();
            }
        } rendererGuard{ &device, &renderer };

        std::vector<std::shared_ptr<RHI::RHIMesh>> rhiMeshes;
        std::vector<std::shared_ptr<const RHI::RHIMeshView>> rhiViews;
        for (size_t aIdx = 0u; aIdx < staticAssets.size(); ++aIdx) {
            const auto& asset = staticAssets[aIdx];
            std::vector<RHI::RHIRawMeshLODInput> lodInputs;
            lodInputs.reserve(asset.LODChain.Levels.size());
            for (const auto& lvl : asset.LODChain.Levels) {
                RHI::RHIRawMeshLODInput raw{};
                raw.Positions = lvl.Positions;
                raw.Normals = lvl.Normals;
                raw.UVs = lvl.UVs;
                raw.Indices = lvl.Indices;
                raw.RelativeError = lvl.RelativeError;
                raw.ObjectSpaceError = lvl.ObjectSpaceError;
                lodInputs.push_back(std::move(raw));
            }
            auto mesh = RHI::RHIMesh::CreateFromRawWithLODs(lodInputs, glm::vec4(1.0f), asset.Name, 45.0f);
            if (!Check(mesh && mesh->IsValid(), std::string(tag) + ": CreateFromRawWithLODs failed")) {
                return false;
            }
            auto view = mesh->CaptureView();
            AssetGeometryAdmissionRequest req{};
            req.AssetKey = 99001ull + aIdx;
            req.AssetName = asset.Name;
            req.FallbackMeshView = view;
            req.OptionalMeshlets = &asset.Meshlets;
            req.OptionalHierarchyData = asset.CBVHBlob.data();
            req.OptionalHierarchyBytes = asset.CBVHBlob.size();
            AssetAdmissionReport admRep{};
            const ArenaGeometryHandle h = renderer.GetGeometryArena()->AdmitAssetGeneration(req, nullptr, &admRep);
            ok &= Check(h.Valid && admRep.Status == GeometryAdmissionStatus::AdmittedFallbackAndMeshlets,
                        std::string(tag) + ": AdmitAssetGeneration failed: " + admRep.Reason);
            rhiMeshes.push_back(std::move(mesh));
            rhiViews.push_back(std::move(view));
        }

        std::vector<std::shared_ptr<RHI::RHIMaterial>> materials;
        for (uint32_t m = 0u; m < 4u; ++m) {
            RHI::RHIMaterialDesc md{};
            md.Name = "M36BPerfMat_" + std::to_string(m);
            md.ShadingModel = RHI::RHIShadingModel::SolidColor;
            md.BaseColor = {
                0.30f + 0.14f * static_cast<float>(m),
                0.70f - 0.10f * static_cast<float>(m),
                0.42f + 0.10f * static_cast<float>((m + 1u) % 4u),
                1.0f
            };
            md.Roughness = 0.3f + 0.15f * static_cast<float>(m);
            md.Metallic = (m % 2u == 0u) ? 0.15f : 0.75f;
            materials.push_back(std::make_shared<RHI::RHIMaterial>(md));
        }

        RenderWorld world{};
        {
            RenderDirectionalLight sun{};
            sun.Direction = glm::normalize(glm::vec3(0.42f, 0.86f, 0.30f));
            sun.Color = { 1.0f, 0.96f, 0.90f };
            sun.Intensity = 3.2f;
            sun.AmbientIntensity = 0.22f;
            sun.CastsShadows = true;
            sun.MaxShadowDistance = 120.0f;
            world.DirectionalLight = sun;

            for (uint32_t s = 0u; s < 3u; ++s) {
                RenderSpotLight spot{};
                spot.EntityID = 4200u + s;
                const float x = (static_cast<float>(s) - 1.0f) * 6.0f;
                spot.Position = { x, 8.5f, -10.0f - static_cast<float>(s % 2u) * 6.0f };
                spot.Direction = glm::normalize(glm::vec3(0.0f, -1.0f, -0.25f));
                spot.Color = { 1.0f, 0.92f, 0.80f };
                spot.Intensity = 12.0f;
                spot.Range = 18.0f;
                spot.InnerAngle = 18.0f;
                spot.OuterAngle = 32.0f;
                spot.Shadows.CastShadows = true;
                world.SpotLights.push_back(spot);
            }

            for (uint32_t l = 0u; l < 13u; ++l) {
                RenderPointLight pt{};
                pt.EntityID = 5200u + l;
                pt.Position = { (static_cast<float>(l % 4u) - 1.5f) * 8.0f, 5.5f, -8.0f - static_cast<float>(l / 4u) * 14.0f };
                pt.Color = { 0.8f, 0.85f, 0.95f };
                pt.Intensity = (l == 0u) ? 8.0f : 4.0f;
                pt.Radius = (l == 0u) ? 14.0f : 18.0f;
                pt.Shadows.CastShadows = (l == 0u);
                world.PointLights.push_back(pt);
            }

            uint32_t entID = 200u;
            const std::array<uint32_t, 3> counts = { 40u, 30u, 30u };
            uint32_t globalIdx = 0u;
            for (size_t aIdx = 0u; aIdx < counts.size(); ++aIdx) {
                for (uint32_t k = 0u; k < counts[aIdx]; ++k) {
                    const uint32_t colIdx = globalIdx % 10u;
                    const uint32_t rowIdx = globalIdx / 10u;
                    const float depthFrac = static_cast<float>(rowIdx) / 9.0f;
                    const float z = -4.0f - depthFrac * 44.0f;
                    const float x = (static_cast<float>(colIdx) - 4.5f) * (2.2f + depthFrac * 1.4f);
                    const float y = (aIdx == 1u) ? 2.4f : ((aIdx == 2u) ? 4.4f : 0.0f);
                    const float sc = (aIdx == 0u) ? 0.95f : 0.75f;
                    glm::mat4 xf = glm::scale(glm::translate(glm::mat4(1.0f), { x, y, z }), glm::vec3(sc));

                    RenderMeshInstance inst{};
                    inst.EntityID = entID++;
                    inst.StableUUID = static_cast<uint64_t>(inst.EntityID);
                    inst.WorldTransform = xf;
                    inst.PrevWorldTransform = xf;
                    inst.CastsShadows = true;

                    RenderMeshRecord meshRec{};
                    meshRec.NativeMesh = rhiMeshes[aIdx];
                    meshRec.NativeView = rhiViews[aIdx];

                    const auto& mat = materials[globalIdx % materials.size()];
                    RenderMaterialRecord matRec{};
                    matRec.RHIMaterialAsset = mat;
                    matRec.MaterialUUID = 72000ull + (globalIdx % materials.size());
                    matRec.AlbedoColor = mat->GetDesc().BaseColor;
                    matRec.Roughness = mat->GetDesc().Roughness;
                    matRec.Metallic = mat->GetDesc().Metallic;
                    world.EmplaceMeshInstance(inst, meshRec, matRec);
                    ++globalIdx;
                }
            }
        }

        constexpr uint32_t kW = 1920u;
        constexpr uint32_t kH = 1080u;
        RHI::RHITexture col, dep;
        auto colDesc = RHI::RHITextureDesc::RenderTarget2D(kW, kH, RHI::RHITextureFormat::RGBA8_UNORM, "M36BPerfCol");
        colDesc.Usage = colDesc.Usage | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        if (!Check(col.Init(colDesc) &&
                   dep.Init(RHI::RHITextureDesc::DepthStencil2D(kW, kH, RHI::RHITextureFormat::D32_FLOAT, "M36BPerfDep")),
                   std::string(tag) + ": Failed allocating 1080p render targets")) {
            return false;
        }

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, static_cast<float>(kW) / static_cast<float>(kH), 0.25f, 250.0f);
        const glm::vec3 eye{ 0.0f, 9.5f, 12.0f };
        cam.SetViewMatrix(glm::lookAt(eye, glm::vec3(0.0f, 1.5f, -20.0f), glm::vec3(0.0f, 1.0f, 0.0f)), eye);

        SceneRenderSettings settings{};
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityMeshShader;
        settings.NaniteSWThresholdPx = 8.0f;
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = true;
        settings.EnableVirtualShadowMaps = true;
        settings.VSMDirectionalClipmapCount = 4u;
        settings.VSMClipmap0WorldExtent = 32.0f;
        settings.VSMPhysicalPoolBudgetMB = 64u;
        settings.VSMFilter = VSMFilterMode::SoftPCF;
        settings.EnableMeshLOD = true;
        settings.EnableShadowLOD = true;
        settings.EnableSkybox = false;
        settings.EnableTAA = false;
        settings.EnableToneMapping = false;

        // Phase 1: Clean static convergence + bypass verification
        constexpr uint32_t kCleanWarmup = 12u;
        for (uint32_t f = 0u; f < kCleanWarmup; ++f) {
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, f == 0u);
            ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": clean frame failed");
        }
        const auto cleanVsm = renderer.GetDiagnostics().GetFrame().VSMTelemetry;
        VSMCullTelemetry cleanCull{};
        const bool cleanCullOk = renderer.ReadbackLastVSMCullTelemetryForTest(cleanCull);
        ok &= Check(cleanVsm.Active && cleanVsm.DirtyPagesInvalidated == 0u && cleanVsm.CacheHitRate >= 0.90f,
                    std::string(tag) + ": expected 0 dirty pages & >= 90% cache hit on clean static frame");
        ok &= Check(cleanCullOk && cleanCull.SWBinnedTiles == 0u && cleanCull.HWBinnedTiles == 0u,
                    std::string(tag) + ": expected VSMClusterCull bypassed (0 bins) on clean static frame");

        {
            const auto lease = device.GetResources().AcquireNative(col.GetNative());
            const auto state = lease
                ? device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::COLOR)
                : std::nullopt;
            const auto curLayout = state.has_value()
                ? FromNRILayout(state->layout)
                : RHI::RHIResourceLayout::ShaderResource;
            ok &= Check(ReadbackRGBA8Texture(device, col, curLayout, outResult.CleanFramePixels),
                        std::string(tag) + ": Clean frame RGBA8 readback failed");
        }

        // Phase 2: Active dirty-caster frames (P50 pass timings under moving foreground casters)
        const size_t moverA = 45u;
        const size_t moverB = 72u;
        const glm::mat4 baseA = world.Meshes[moverA].WorldTransform;
        const glm::mat4 baseB = world.Meshes[moverB].WorldTransform;

        // Warmup active dirty pipeline
        for (uint32_t w = 0u; w < 4u; ++w) {
            const float dx = std::sin(static_cast<float>(w + 1u) * 0.35f) * 2.5f;
            world.Meshes[moverA].PrevWorldTransform = world.Meshes[moverA].WorldTransform;
            world.Meshes[moverB].PrevWorldTransform = world.Meshes[moverB].WorldTransform;
            world.Meshes[moverA].WorldTransform = glm::translate(baseA, { dx, 0.0f, 0.0f });
            world.Meshes[moverB].WorldTransform = glm::translate(baseB, { -dx, 0.0f, 0.0f });
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
        }

        std::vector<double> gpuSamples;
        std::map<std::string, std::vector<double>> passSamples;
        for (uint32_t f = 0u; f < opts.ActiveFrames; ++f) {
            const float dx = std::sin(static_cast<float>(f + 5u) * 0.35f) * 2.5f;
            world.Meshes[moverA].PrevWorldTransform = world.Meshes[moverA].WorldTransform;
            world.Meshes[moverB].PrevWorldTransform = world.Meshes[moverB].WorldTransform;
            world.Meshes[moverA].WorldTransform = glm::translate(baseA, { dx, 0.0f, 0.0f });
            world.Meshes[moverB].WorldTransform = glm::translate(baseB, { -dx, 0.0f, 0.0f });
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, false);
            ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": active dirty frame failed");

            if (renderer.IsLastGPUTimestampValid()) {
                const auto& gf = renderer.GetLastGPUTimingFrame();
                if (gf.Milliseconds > 0.0) {
                    gpuSamples.push_back(gf.Milliseconds);
                }
                for (const auto& gp : gf.Passes) {
                    if (gp.Validity == DiagnosticValidity::Valid) {
                        passSamples[gp.Name].push_back(gp.Milliseconds);
                    }
                }
            }
        }
        device.WaitIdle();

        auto p50Of = [&](const char* name) -> double {
            auto it = passSamples.find(name);
            return (it != passSamples.end() && !it->second.empty()) ? Percentile(it->second, 0.50) : 0.0;
        };

        outResult.Ran = true;
        outResult.GpuValid = !gpuSamples.empty();
        outResult.VsmMarkP50Ms = p50Of("VSMMarkPages");
        outResult.VsmDirtyP50Ms = p50Of("VSMDirtyPyramid");
        outResult.VsmCullP50Ms = p50Of("VSMClusterCull");
        outResult.VsmRasterP50Ms = p50Of("VSMShadowRaster");
        outResult.VsmTotalP50Ms = outResult.VsmMarkP50Ms + outResult.VsmDirtyP50Ms +
                                  outResult.VsmCullP50Ms + outResult.VsmRasterP50Ms;
        outResult.GpuFrameP50Ms = Percentile(gpuSamples, 0.50);

        const uint64_t valErrors = RHI::GetRHIValidationErrorCount() - valErrorsStart;
        if (opts.EnableValidation) {
            ok &= Check(valErrors == 0ull, std::string(tag) + ": validation error count = " + std::to_string(valErrors));
        }
        ok &= Check(!device.GetFirstError().has_value(), std::string(tag) + ": RHIDevice reported error");

        std::cout << std::fixed << std::setprecision(3)
                  << "[M36B-PERF] " << tag
                  << " | CleanDirty=" << cleanVsm.DirtyPagesInvalidated
                  << " CleanBins=" << (cleanCull.SWBinnedTiles + cleanCull.HWBinnedTiles)
                  << " Req=" << cleanVsm.RequestedPages
                  << " Alloc=" << cleanVsm.PhysicalPagesAllocated << "/" << cleanVsm.PhysicalPoolCapacityPages
                  << " Overflow=" << cleanVsm.OverflowDowngradedPages
                  << " HitRate=" << std::setprecision(3) << cleanVsm.CacheHitRate
                  << " | Active(" << opts.ActiveFrames << "f) P50:"
                  << " Mark=" << outResult.VsmMarkP50Ms << "ms"
                  << " Dirty=" << outResult.VsmDirtyP50Ms << "ms"
                  << " Cull=" << outResult.VsmCullP50Ms << "ms"
                  << " Raster=" << outResult.VsmRasterP50Ms << "ms"
                  << " VSMTotal=" << outResult.VsmTotalP50Ms << "ms"
                  << " GpuFrame=" << outResult.GpuFrameP50Ms << "ms\n" << std::flush;

        return ok;
    }

} // namespace

int main(int argc, char** argv) {
    PerfOptions opts{};
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--frames" && i + 1 < argc) {
            opts.ActiveFrames = std::max<uint32_t>(2u, static_cast<uint32_t>(std::stoul(argv[++i])));
        } else if (arg == "--no-validation") {
            opts.EnableValidation = false;
        } else if (arg == "--d3d12-only") {
            opts.RunD3D12 = true;
            opts.RunVulkan = false;
        } else if (arg == "--vulkan-only") {
            opts.RunD3D12 = false;
            opts.RunVulkan = true;
        }
    }

    RegisterCoreEngineSubsystems();
    auto& subsystems = EngineSubsystemRegistry::Get();
    std::string dagErr;
    if (!subsystems.InitAll(&dagErr)) {
        std::cerr << "[FAIL] EngineSubsystemRegistry::InitAll failed: " << dagErr << "\n";
        return 1;
    }

    std::vector<CookedStaticAsset> staticAssets;
    if (!BuildCookedStaticAssets(staticAssets)) {
        subsystems.ShutdownAll();
        return 1;
    }

    BackendPerfResult dx12Res{};
    BackendPerfResult vkRes{};
    bool ok = true;
    if (opts.RunD3D12) {
        ok &= RunBackendPerf(RHI::RHIType::Direct3D12, staticAssets, opts, dx12Res);
    }
    if (opts.RunVulkan) {
        ok &= RunBackendPerf(RHI::RHIType::Vulkan, staticAssets, opts, vkRes);
    }

    if (dx12Res.Ran && vkRes.Ran) {
        const double psnr = ComputePSNR(dx12Res.CleanFramePixels, vkRes.CleanFramePixels);
        const double vsmRatio = vkRes.VsmTotalP50Ms / std::max(dx12Res.VsmTotalP50Ms, 0.05);
        std::cout << std::fixed << std::setprecision(2)
                  << "[M36B-PARITY] D3D12 vs Vulkan PSNR = " << psnr << " dB"
                  << " | VSM Total: D3D12=" << std::setprecision(3) << dx12Res.VsmTotalP50Ms << " ms"
                  << ", Vulkan=" << vkRes.VsmTotalP50Ms << " ms"
                  << ", Ratio=" << std::setprecision(2) << vsmRatio << "x\n" << std::flush;

        ok &= Check(psnr >= 40.0, "D3D12 vs Vulkan VSM PSNR must be >= 40.0 dB (got " + std::to_string(psnr) + ")");

#if !defined(_DEBUG)
        if (!opts.EnableValidation) {
            ok &= Check(!dx12Res.GpuValid || dx12Res.VsmTotalP50Ms <= 4.0,
                        "Release D3D12 VSM Total P50 must be <= 4.0 ms (got " + std::to_string(dx12Res.VsmTotalP50Ms) + ")");
            ok &= Check(!vkRes.GpuValid || vkRes.VsmTotalP50Ms <= 5.5,
                        "Release Vulkan VSM Total P50 must be <= 5.5 ms (got " + std::to_string(vkRes.VsmTotalP50Ms) + ")");
            ok &= Check(!dx12Res.GpuValid || !vkRes.GpuValid || vsmRatio <= 1.25,
                        "Release Vulkan/D3D12 VSM ratio must be <= 1.25x (got " + std::to_string(vsmRatio) + ")");
        }
#endif
    }

    subsystems.ShutdownAll();
    if (!ok) {
        std::cerr << "KiteM36BVSMAndVulkanPerfTests FAILED\n";
        return 1;
    }
    std::cout << "KiteM36BVSMAndVulkanPerfTests PASSED\n";
    return 0;
}
