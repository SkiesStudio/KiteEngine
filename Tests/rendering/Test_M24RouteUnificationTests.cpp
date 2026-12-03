#include <Kite/AssetSerializer.hpp>
#include <Kite/Components.hpp>
#include <Kite/DecalData.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GeometryVisibilityPolicy.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/PerspectiveCamera.hpp>
#include <Kite/RenderContracts.hpp>
#include <Kite/RenderDiagnostics.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneRenderSettings.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VFXRenderTypes.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHITexture.hpp>
#include <Kite/RHI/RHIViewTargets.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#define M24_RU_CHECK(cond, msg)                                                                \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::cerr << "FAIL (" << __FILE__ << ":" << __LINE__ << "): " << (msg) << "\n";    \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

namespace {
    using namespace Kite;
    using namespace Kite::RHI;

    constexpr uint32_t kWidth = 192u;
    constexpr uint32_t kHeight = 144u;

    bool WriteSolidOrGradientTGA(const std::filesystem::path& path,
                                 uint32_t w,
                                 uint32_t h,
                                 bool splitCutout = false,
                                 bool gradientTint = false,
                                 glm::u8vec4 baseBGRA = { 210, 210, 210, 255 }) {
        std::array<uint8_t, 18> hdr{};
        hdr[2] = 2u;
        hdr[12] = static_cast<uint8_t>(w & 0xFFu);
        hdr[13] = static_cast<uint8_t>((w >> 8u) & 0xFFu);
        hdr[14] = static_cast<uint8_t>(h & 0xFFu);
        hdr[15] = static_cast<uint8_t>((h >> 8u) & 0xFFu);
        hdr[16] = 32u;
        hdr[17] = 0x08u;

        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return false;
        f.write(reinterpret_cast<const char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
        for (uint32_t y = 0u; y < h; ++y) {
            for (uint32_t x = 0u; x < w; ++x) {
                uint8_t px[4] = { baseBGRA[0], baseBGRA[1], baseBGRA[2], baseBGRA[3] };
                if (splitCutout) {
                    px[3] = (y >= (h / 2u)) ? 255u : 0u;
                }
                if (gradientTint) {
                    const float fx = static_cast<float>(x) / static_cast<float>(std::max(1u, w - 1u));
                    const float fy = static_cast<float>(y) / static_cast<float>(std::max(1u, h - 1u));
                    px[2] = static_cast<uint8_t>(std::clamp(static_cast<int>(baseBGRA[2] * (0.6f + 0.4f * fx)), 0, 255));
                    px[1] = static_cast<uint8_t>(std::clamp(static_cast<int>(baseBGRA[1] * (0.6f + 0.4f * fy)), 0, 255));
                }
                f.write(reinterpret_cast<const char*>(px), 4);
            }
        }
        return f.good();
    }

    MaterialGraphPin MakePinF(std::string n, float v) {
        return { std::move(n), MaterialValueType::Float, MaterialValue{ MaterialValueType::Float, { v } }, {} };
    }

    MaterialGraphPin MakePinV2(std::string n, std::vector<float> v) {
        return { std::move(n), MaterialValueType::Float2, MaterialValue{ MaterialValueType::Float2, std::move(v) }, {} };
    }

    MaterialGraphPin MakePinV3(std::string n, std::vector<float> v) {
        return { std::move(n), MaterialValueType::Float3, MaterialValue{ MaterialValueType::Float3, std::move(v) }, {} };
    }

    void PromoteMasterToOptical(MaterialGraphDocument& doc) {
        if (doc.Nodes.empty()) return;
        if (const auto* def = MaterialNodeRegistry::Builtins().Find("PBRMasterOutput");
            def && !def->Signatures.empty()) {
            doc.Nodes[0].Inputs.clear();
            for (const auto& pin : def->Signatures.back().Inputs) {
                doc.Nodes[0].Inputs.push_back({ pin.Name, *pin.Type, pin.Default, {} });
            }
        }
    }

    void SetMasterFloat(MaterialGraphDocument& doc, const std::string& name, float value) {
        if (doc.Nodes.empty()) return;
        for (auto& pin : doc.Nodes[0].Inputs) {
            if (pin.Name == name) {
                pin.Default = MaterialValue{ MaterialValueType::Float, { value } };
                return;
            }
        }
    }

    void SetMasterVec3(MaterialGraphDocument& doc, const std::string& name, const glm::vec3& value) {
        if (doc.Nodes.empty()) return;
        for (auto& pin : doc.Nodes[0].Inputs) {
            if (pin.Name == name) {
                pin.Default = MaterialValue{ MaterialValueType::Float3, { value.r, value.g, value.b } };
                return;
            }
        }
    }

    MaterialGraphNode MakeSampleTexNode(uint64_t id,
                                          const std::string& relPath,
                                          const std::string& colorSpace = "sRGB",
                                          const std::string& fallback = "White") {
        MaterialGraphNode tex{};
        tex.ID = id;
        tex.Type = "SampleTexture2D";
        tex.Inputs.push_back(MakePinV2("uv", { 0.0f, 0.0f }));
        tex.Outputs.push_back({ "rgba", MaterialValueType::Float4, {}, {} });
        tex.Outputs.push_back({ "rgb", MaterialValueType::Float3, {}, {} });
        tex.Outputs.push_back({ "a", MaterialValueType::Float, {}, {} });
        tex.Properties.push_back({ "texturePath", relPath, {} });
        tex.Properties.push_back({ "colorSpace", colorSpace, {} });
        tex.Properties.push_back({ "sampler", std::string("LinearRepeat"), {} });
        tex.Properties.push_back({ "fallback", fallback, {} });
        return tex;
    }

    struct SurfaceGraphFamilySpec {
        std::string Name;
        uint64_t Identity = 0ull;
        std::string SurfaceType = "Opaque";
        std::string TextureRel;
        glm::vec3 Tint{ 1.0f };
        float Metallic = 0.0f;
        float Roughness = 0.45f;
        float Clearcoat = 0.0f;
        float ClearcoatRoughness = 0.04f;
        float Anisotropy = 0.0f;
        float AnisotropyRotation = 0.0f;
        glm::vec3 SheenColor{ 0.0f };
        float SheenRoughness = -1.0f;
        glm::vec3 SubsurfaceColor{ 0.0f };
        float SubsurfaceRadius = 0.0f;
        float Opacity = 1.0f;
        float RefractionStrength = 0.0f;
        float IOR = 1.5f;
        float Thickness = 0.1f;
        glm::vec3 RefractionTint{ 1.0f };
        glm::vec3 AbsorptionColor{ 0.0f };
        bool UseCutoutTextureAlpha = false;
    };

    MaterialGraphDocument BuildSurfaceGraphDoc(const SurfaceGraphFamilySpec& spec) {
        MaterialGraphDocument doc = MaterialGraph::Create(spec.Name);
        doc.Identity = spec.Identity;
        doc.SurfaceType = spec.SurfaceType;
        doc.CullMode = "None";
        doc.DepthWrite = (spec.SurfaceType != "Transparent" && spec.SurfaceType != "Additive");
        PromoteMasterToOptical(doc);

        SetMasterFloat(doc, "Metallic", spec.Metallic);
        SetMasterFloat(doc, "Roughness", spec.Roughness);
        SetMasterFloat(doc, "Clearcoat", spec.Clearcoat);
        SetMasterFloat(doc, "ClearcoatRoughness", spec.ClearcoatRoughness);
        SetMasterFloat(doc, "Anisotropy", spec.Anisotropy);
        SetMasterFloat(doc, "AnisotropyRotation", spec.AnisotropyRotation);
        SetMasterVec3(doc, "SheenColor", spec.SheenColor);
        SetMasterFloat(doc, "SheenRoughness", spec.SheenRoughness);
        SetMasterVec3(doc, "SubsurfaceColor", spec.SubsurfaceColor);
        SetMasterFloat(doc, "SubsurfaceRadius", spec.SubsurfaceRadius);
        SetMasterFloat(doc, "Opacity", spec.Opacity);
        SetMasterFloat(doc, "RefractionStrength", spec.RefractionStrength);
        SetMasterFloat(doc, "IOR", spec.IOR);
        SetMasterFloat(doc, "Thickness", spec.Thickness);
        SetMasterVec3(doc, "RefractionTint", spec.RefractionTint);
        SetMasterVec3(doc, "AbsorptionColor", spec.AbsorptionColor);

        if (!spec.TextureRel.empty()) {
            doc.Nodes.push_back(MakeSampleTexNode(2ull, spec.TextureRel));
            MaterialGraphNode mul{};
            mul.ID = 3ull;
            mul.Type = "Multiply";
            mul.Inputs.push_back(MakePinV3("a", { 1.0f, 1.0f, 1.0f }));
            mul.Inputs.push_back(MakePinV3("b", { spec.Tint.r, spec.Tint.g, spec.Tint.b }));
            mul.Outputs.push_back({ "result", MaterialValueType::Float3, {}, {} });
            doc.Nodes.push_back(std::move(mul));
            doc.Connections.push_back({ { 2ull, "rgb" }, { 3ull, "a" }, {} });
            doc.Connections.push_back({ { 3ull, "result" }, { 1ull, "BaseColor" }, {} });
            if (spec.UseCutoutTextureAlpha) {
                doc.Connections.push_back({ { 2ull, "a" }, { 1ull, "Opacity" }, {} });
            }
        } else {
            SetMasterVec3(doc, "BaseColor", spec.Tint);
        }
        return doc;
    }

    MaterialGraphDocument BuildParticleGraphDoc(const std::string& name,
                                                uint64_t identity,
                                                const std::string& texRel) {
        MaterialGraphDocument doc = MaterialGraph::Create(name);
        doc.Identity = identity;
        doc.SurfaceType = "Transparent";
        doc.CullMode = "None";
        doc.DepthWrite = false;
        PromoteMasterToOptical(doc);
        SetMasterFloat(doc, "Metallic", 0.9f);
        SetMasterFloat(doc, "Roughness", 0.12f);

        MaterialGraphNode pc{};
        pc.ID = 2ull;
        pc.Type = "ParticleColor";
        pc.Outputs.push_back({ "rgba", MaterialValueType::Float4, {}, {} });
        pc.Outputs.push_back({ "rgb", MaterialValueType::Float3, {}, {} });
        pc.Outputs.push_back({ "a", MaterialValueType::Float, {}, {} });

        MaterialGraphNode flip{};
        flip.ID = 3ull;
        flip.Type = "FlipbookUV";
        flip.Outputs.push_back({ "uv0", MaterialValueType::Float2, {}, {} });
        flip.Outputs.push_back({ "uv1", MaterialValueType::Float2, {}, {} });
        flip.Outputs.push_back({ "blend", MaterialValueType::Float, {}, {} });

        MaterialGraphNode age{};
        age.ID = 4ull;
        age.Type = "ParticleAge";
        age.Outputs.push_back({ "age", MaterialValueType::Float2, {}, {} });
        age.Outputs.push_back({ "normalized", MaterialValueType::Float, {}, {} });
        age.Outputs.push_back({ "seconds", MaterialValueType::Float, {}, {} });

        MaterialGraphNode soft{};
        soft.ID = 5ull;
        soft.Type = "SoftParticleFade";
        soft.Inputs.push_back(MakePinF("depthDistance", 0.5f));
        soft.Outputs.push_back({ "fade", MaterialValueType::Float, {}, {} });

        MaterialGraphNode camDist{};
        camDist.ID = 6ull;
        camDist.Type = "CameraDistanceFade";
        camDist.Inputs.push_back(MakePinF("nearStart", 0.1f));
        camDist.Inputs.push_back(MakePinF("nearEnd", 0.25f));
        camDist.Inputs.push_back(MakePinF("farStart", 100.0f));
        camDist.Inputs.push_back(MakePinF("farEnd", 200.0f));
        camDist.Outputs.push_back({ "fade", MaterialValueType::Float, {}, {} });

        auto tex = MakeSampleTexNode(7ull, texRel);

        MaterialGraphNode mulCol{};
        mulCol.ID = 8ull;
        mulCol.Type = "Multiply";
        mulCol.Inputs.push_back(MakePinV3("a", { 1.0f, 1.0f, 1.0f }));
        mulCol.Inputs.push_back(MakePinV3("b", { 1.0f, 1.0f, 1.0f }));
        mulCol.Outputs.push_back({ "result", MaterialValueType::Float3, {}, {} });

        MaterialGraphNode mulAlpha0{};
        mulAlpha0.ID = 9ull;
        mulAlpha0.Type = "Multiply";
        mulAlpha0.Inputs.push_back(MakePinF("a", 1.0f));
        mulAlpha0.Inputs.push_back(MakePinF("b", 1.0f));
        mulAlpha0.Outputs.push_back({ "result", MaterialValueType::Float, {}, {} });

        MaterialGraphNode mulAlpha1{};
        mulAlpha1.ID = 10ull;
        mulAlpha1.Type = "Multiply";
        mulAlpha1.Inputs.push_back(MakePinF("a", 1.0f));
        mulAlpha1.Inputs.push_back(MakePinF("b", 1.0f));
        mulAlpha1.Outputs.push_back({ "result", MaterialValueType::Float, {}, {} });

        doc.Nodes.push_back(std::move(pc));
        doc.Nodes.push_back(std::move(flip));
        doc.Nodes.push_back(std::move(age));
        doc.Nodes.push_back(std::move(soft));
        doc.Nodes.push_back(std::move(camDist));
        doc.Nodes.push_back(std::move(tex));
        doc.Nodes.push_back(std::move(mulCol));
        doc.Nodes.push_back(std::move(mulAlpha0));
        doc.Nodes.push_back(std::move(mulAlpha1));

        doc.Connections = {
            { { 3ull, "uv0" }, { 7ull, "uv" }, {} },
            { { 7ull, "rgb" }, { 8ull, "a" }, {} },
            { { 2ull, "rgb" }, { 8ull, "b" }, {} },
            { { 8ull, "result" }, { 1ull, "BaseColor" }, {} },
            { { 2ull, "a" }, { 9ull, "a" }, {} },
            { { 5ull, "fade" }, { 9ull, "b" }, {} },
            { { 9ull, "result" }, { 10ull, "a" }, {} },
            { { 6ull, "fade" }, { 10ull, "b" }, {} },
            { { 10ull, "result" }, { 1ull, "Opacity" }, {} },
            { { 4ull, "normalized" }, { 1ull, "Clearcoat" }, {} }
        };
        return doc;
    }

    struct MeshletAdmittedMesh {
        std::shared_ptr<RHIMesh> Mesh;
        ArenaGeometryHandle ArenaHandle{};
    };

    bool CreateAndAdmitMeshletBox(UnifiedGeometryArena* arena,
                                  uint64_t assetKey,
                                  const std::string& name,
                                  const glm::vec3& halfExtents,
                                  MeshletAdmittedMesh& outMesh) {
        std::vector<glm::vec3> positions;
        std::vector<glm::vec3> normals;
        std::vector<glm::vec2> uvs;
        std::vector<uint32_t> indices;

        struct FaceDesc {
            glm::vec3 N, U, V;
        };
        const std::array<FaceDesc, 6> faces = {{
            { { 0, 0,  1}, { 1, 0, 0}, {0, 1, 0} },
            { { 0, 0, -1}, {-1, 0, 0}, {0, 1, 0} },
            { { 1, 0,  0}, { 0, 0,-1}, {0, 1, 0} },
            { {-1, 0,  0}, { 0, 0, 1}, {0, 1, 0} },
            { { 0, 1,  0}, { 1, 0, 0}, {0, 0,-1} },
            { { 0,-1,  0}, { 1, 0, 0}, {0, 0, 1} }
        }};
        constexpr int kDiv = 4;
        for (const auto& f : faces) {
            const uint32_t base = static_cast<uint32_t>(positions.size());
            for (int y = 0; y <= kDiv; ++y) {
                for (int x = 0; x <= kDiv; ++x) {
                    const float fx = static_cast<float>(x) / static_cast<float>(kDiv);
                    const float fy = static_cast<float>(y) / static_cast<float>(kDiv);
                    const glm::vec3 p = (f.N + f.U * (fx * 2.0f - 1.0f) + f.V * (fy * 2.0f - 1.0f)) * halfExtents;
                    positions.push_back(p);
                    normals.push_back(f.N);
                    uvs.emplace_back(fx, fy);
                }
            }
            const int stride = kDiv + 1;
            for (int y = 0; y < kDiv; ++y) {
                for (int x = 0; x < kDiv; ++x) {
                    const uint32_t i0 = base + static_cast<uint32_t>(y * stride + x);
                    const uint32_t i1 = i0 + 1u;
                    const uint32_t i2 = i0 + static_cast<uint32_t>(stride);
                    const uint32_t i3 = i2 + 1u;
                    indices.insert(indices.end(), { i0, i1, i3, i0, i3, i2 });
                }
            }
        }

        KiteMeshSource src{};
        src.Name = name;
        src.Vertices = positions;
        src.Normals = normals;
        src.UVs = uvs;
        src.Indices = indices;
        src.HalfExtent = halfExtents;
        src.BoundingSize = halfExtents * 2.0f;

        StaticMeshletProfile mProf{};
        mProf.MaxVertices = 64u;
        mProf.MaxTriangles = 64u;
        const StaticMeshletBuildResult mBuild = StaticMeshletBuilder::Build(src, mProf);
        if (!mBuild.Success || mBuild.Data.Empty()) return false;

        StaticClusterDAGProfile dagProfile{};
        dagProfile.BaseMeshletProfile = mProf;
        dagProfile.TargetClustersPerGroup = 4u;
        dagProfile.SimplifyTargetRatio = 0.5f;
        const StaticClusterDAGBuildResult dagBuild = StaticClusterDAGBuilder::Build(src, dagProfile);
        if (!dagBuild.Success || dagBuild.Data.Nodes.empty()) return false;
        std::vector<uint8_t> gpuBlob;
        std::string blobErr;
        if (!StaticClusterDAGBuilder::PackGPUHierarchyBlob(dagBuild.Data, gpuBlob, &blobErr)) return false;

        outMesh.Mesh = RHIMesh::CreateFromRaw(positions, indices, normals, uvs, glm::vec4(1.0f), name);
        if (!outMesh.Mesh || !outMesh.Mesh->IsValid() || !arena || !arena->IsValid()) return false;

        AssetGeometryAdmissionRequest adm{};
        adm.AssetKey = assetKey;
        adm.AssetName = name;
        adm.FallbackMeshView = outMesh.Mesh->CaptureView();
        adm.OptionalMeshlets = &mBuild.Data;
        adm.OptionalHierarchyData = gpuBlob.data();
        adm.OptionalHierarchyBytes = gpuBlob.size();
        outMesh.ArenaHandle = arena->AdmitAssetGeneration(adm);
        return outMesh.ArenaHandle.Valid && outMesh.ArenaHandle.HasMeshlets && outMesh.ArenaHandle.MeshletCount > 0u;
    }

    std::vector<glm::vec4> ReadbackRGBA8(const RHITexture& tex,
                                         RHIResourceLayout currentLayout = RHIResourceLayout::ShaderResource) {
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
        region.depth = 1u;
        cmd.ReadbackTextureToBuffer(*rb.GetNative(), layout, *tex.GetNative(), region);
        cmd.TransitionTexture(tex.GetNative(), RHIResourceLayout::CopySource, currentLayout);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return {};
        const auto* ptr = static_cast<const uint8_t*>(rb.Map());
        if (!ptr) return {};
        std::vector<glm::vec4> out(static_cast<size_t>(w) * h);
        for (uint32_t y = 0u; y < h; ++y) {
            const uint8_t* row = ptr + static_cast<size_t>(y) * rowPitch;
            for (uint32_t x = 0u; x < w; ++x) {
                const uint8_t* p = row + x * 4u;
                out[static_cast<size_t>(y) * w + x] = {
                    p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f, p[3] / 255.0f
                };
            }
        }
        rb.Unmap();
        return out;
    }

    double ComputePSNR(const std::vector<glm::vec4>& a, const std::vector<glm::vec4>& b) {
        if (a.size() != b.size() || a.empty()) return 0.0;
        double mse = 0.0;
        for (size_t i = 0u; i < a.size(); ++i) {
            for (int c = 0; c < 3; ++c) {
                const double d = static_cast<double>(a[i][c]) - static_cast<double>(b[i][c]);
                mse += d * d;
            }
        }
        mse /= static_cast<double>(a.size() * 3u);
        if (mse <= 1e-12) return 99.0;
        return 10.0 * std::log10(1.0 / mse);
    }

    uint32_t CountNonFinite(const std::vector<glm::vec4>& img) {
        uint32_t count = 0u;
        for (const auto& p : img) {
            if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b) || !std::isfinite(p.a)) {
                ++count;
            }
        }
        return count;
    }

    bool ProjectWorldPoint(const PerspectiveCamera& cam,
                           uint32_t w,
                           uint32_t h,
                           const glm::vec3& wp,
                           uint32_t& outX,
                           uint32_t& outY) {
        const glm::vec4 clip = cam.GetViewProjectionMatrixZO() * glm::vec4(wp, 1.0f);
        if (clip.w <= 1e-5f) return false;
        const float u = (clip.x / clip.w) * 0.5f + 0.5f;
        const float v = 0.5f - (clip.y / clip.w) * 0.5f;
        if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f) return false;
        outX = std::min(w - 1u, static_cast<uint32_t>(u * static_cast<float>(w)));
        outY = std::min(h - 1u, static_cast<uint32_t>(v * static_cast<float>(h)));
        return true;
    }

    std::shared_ptr<RHIViewTargets> BuildViewTargets(const RHIDevice& device,
                                                     const SceneRenderSettings& reqSettings,
                                                     uint32_t width,
                                                     uint32_t height,
                                                     bool wantsSubsurface = false) {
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
        ti.WantsSubsurface = wantsSubsurface;
        RHIViewTargetDesc desc = ViewTargetContract::BuildViewTargetDesc(effective, ti);
        auto vt = std::make_shared<RHIViewTargets>();
        if (!vt->Configure(desc, nullptr, nullptr, FroxelHistoryPolicy::AllowStaticFog)) {
            return nullptr;
        }
        return vt;
    }

    void SetCameraLookAt(PerspectiveCamera& cam, const glm::vec3& eye, const glm::vec3& target) {
        cam.SetPosition(eye);
        cam.SetViewMatrix(glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f)), eye);
    }

    bool SettingsEqual(const SceneRenderSettings& a, const SceneRenderSettings& b) {
        return a.GeometryRouteMode == b.GeometryRouteMode &&
               a.EnableBindlessMaterials == b.EnableBindlessMaterials &&
               a.EnableClusteredLighting == b.EnableClusteredLighting &&
               a.EnableDecals == b.EnableDecals &&
               a.EnableSubsurfaceScattering == b.EnableSubsurfaceScattering &&
               a.ProbeStorageMode == b.ProbeStorageMode &&
               a.EnableSSR == b.EnableSSR &&
               a.EnableToneMapping == b.EnableToneMapping &&
               a.EnableShadows == b.EnableShadows &&
               a.EnableGTAO == b.EnableGTAO &&
               a.EnableParticles == b.EnableParticles;
    }

    std::string FormatPx(const glm::vec4& v) {
        std::ostringstream ss;
        ss << "(" << v.r << "," << v.g << "," << v.b << "," << v.a << ")";
        return ss.str();
    }

    MaterialGraphDocument BuildDecalGraphDoc(const std::string& name,
                                             uint64_t identity,
                                             const glm::vec3& baseColor,
                                             float roughness) {
        MaterialGraphDocument doc = MaterialGraph::Create(name);
        doc.Identity = identity;
        doc.SurfaceType = "Opaque";
        doc.ShadingModel = "DefaultLit";
        doc.CullMode = "None";
        SetMasterVec3(doc, "BaseColor", baseColor);
        SetMasterFloat(doc, "Roughness", roughness);
        SetMasterFloat(doc, "Metallic", 0.0f);
        SetMasterFloat(doc, "Opacity", 1.0f);
        return doc;
    }

    bool InitRenderPair(uint32_t w, uint32_t h, RHITexture& outColor, RHITexture& outDepth) {
        auto cd = RHITextureDesc::RenderTarget2D(w, h, RHITextureFormat::RGBA8_UNORM, "M24RouteUnifColor");
        cd.Usage = RHITextureUsage::ColorAttachment | RHITextureUsage::ShaderResource | RHITextureUsage::CopySource;
        auto dd = RHITextureDesc::DepthStencil2D(w, h, RHITextureFormat::D32_FLOAT, "M24RouteUnifDepth");
        dd.Usage = RHITextureUsage::DepthStencil | RHITextureUsage::ShaderResource;
        return outColor.Init(cd) && outDepth.Init(dd);
    }

    std::shared_ptr<RHIMesh> CreateVerticalQuad(float width, float height, const std::string& name) {
        const float hw = width * 0.5f;
        const float hh = height * 0.5f;
        const std::vector<glm::vec3> pos = {
            { -hw, -hh, 0.0f },
            {  hw, -hh, 0.0f },
            {  hw,  hh, 0.0f },
            { -hw,  hh, 0.0f }
        };
        const std::vector<glm::vec3> nrm(4u, glm::vec3(0.0f, 0.0f, 1.0f));
        const std::vector<glm::vec2> uvs = {
            { 0.0f, 0.0f },
            { 1.0f, 0.0f },
            { 1.0f, 1.0f },
            { 0.0f, 1.0f }
        };
        const std::vector<uint32_t> idx = { 0u, 1u, 2u, 0u, 2u, 3u };
        return RHIMesh::CreateFromRaw(pos, idx, nrm, uvs, glm::vec4(1.0f), name);
    }

    void SetupLitWorldBase(RenderWorld& world) {
        world.Skybox.Enabled = true;
        world.Skybox.Authored = true;
        world.Skybox.Type = 0;
        world.Skybox.ZenithColor = { 0.10f, 0.14f, 0.22f, 1.0f };
        world.Skybox.HorizonColor = { 0.05f, 0.06f, 0.09f, 1.0f };
        world.Skybox.Intensity = 0.6f;

        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(-0.35f, -0.75f, -0.55f));
        sun.Color = { 1.0f, 0.97f, 0.92f };
        sun.Intensity = 3.2f;
        sun.AmbientIntensity = 0.45f;
        sun.CastsShadows = false;
        world.DirectionalLight = sun;
    }

    // -------------------------------------------------------------------------
    // CPU Checks: C24-07.1 Route Policy, Eligibility & MaterialGraph Lowering
    // -------------------------------------------------------------------------
    bool RunCPUTests() {
        const std::filesystem::path assetRoot = std::filesystem::path(KITE_TEST_WORKSPACE_DIR);
        const std::filesystem::path tempDir = assetRoot / "m24_route_unif_cpu";
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        std::filesystem::create_directories(tempDir, ec);
        FileSystem::SetAssetDirectory(assetRoot);
        M24_RU_CHECK(WriteSolidOrGradientTGA(tempDir / "test_albedo.tga", 16u, 16u), "Write CPU albedo TGA");
        M24_RU_CHECK(WriteSolidOrGradientTGA(tempDir / "test_cutout.tga", 16u, 16u, true), "Write CPU cutout TGA");

        // 1. Auto route without vs with HasAdmittedMeshletProducts + EffectiveRouteReport reasons
        RHIDeviceCapabilities caps{};
        caps.ActiveBackend = RHIType::Direct3D12;
        caps.SupportsComputeShaders = true;
        caps.SupportsTimestampQueries = true;
        caps.SupportsDescriptorSets = true;
        caps.SupportsStorageTextures = true;
        caps.SupportsHDRFormats = true;
        caps.SupportsMSAATargets = true;
        caps.MaxDrawIndirectCount = 4096u;
        caps.SupportsDrawIndirectCount = true;
        caps.SupportsVisibilityBufferFormats = true;
        caps.IsMeshShaderSupported = true;
        caps.SupportsMeshShaderInterface = true;
        caps.IsBindlessSupported = true;
        caps.BindlessTier = 2;
        const auto policy = RenderBackendPolicy::FromDevice(caps);

        SceneRenderSettings authored{};
        authored.GeometryRouteMode = GeometryVisibilityMode::Auto;
        authored.EnableBindlessMaterials = true;
        authored.EnableDecals = true;
        const SceneRenderSettings snapshotAuthored = authored;

        ViewRoutePolicyInput noMeshletIn{};
        noMeshletIn.HasDepth = true;
        noMeshletIn.HasAdmittedMeshletProducts = false;
        noMeshletIn.BindlessTier = 2u;
        noMeshletIn.ActiveDecalCount = 0u;
        const auto noMeshletRoute = ResolveEffectiveViewRoute(policy, authored, noMeshletIn);
        M24_RU_CHECK(SettingsEqual(authored, snapshotAuthored), "CPU: ResolveEffectiveViewRoute must not mutate authored SceneRenderSettings");
        M24_RU_CHECK(!noMeshletRoute.VisibilityBufferActive &&
                     noMeshletRoute.GeometryRoute == EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD &&
                     noMeshletRoute.GeometryReason == "meshlet_products_absent_using_indirect_lod" &&
                     noMeshletRoute.DecalRoute == EffectiveDecalRoute::BypassedIdle &&
                     noMeshletRoute.DecalRouteReason == "zero_active_decals_bypassed",
                     "CPU: Auto without admitted meshlets resolves GPUCulledIndexedIndirectLOD + BypassedIdle");

        ViewRoutePolicyInput meshletIn = noMeshletIn;
        meshletIn.HasAdmittedMeshletProducts = true;
        meshletIn.ActiveDecalCount = 2u;
        const auto visRoute = ResolveEffectiveViewRoute(policy, authored, meshletIn);
        M24_RU_CHECK(visRoute.VisibilityBufferActive &&
                     visRoute.GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh &&
                     visRoute.GeometryReason == "task_mesh_cluster_visibility" &&
                     visRoute.MaterialRoute == EffectiveMaterialBindingRoute::BindlessSpace9 &&
                     visRoute.DecalRoute == EffectiveDecalRoute::NativeDBuffer,
                     "CPU: Auto with admitted meshlets resolves VisibilityTaskMesh + BindlessSpace9 + NativeDBuffer");

        const EffectiveRouteReport report = BuildEffectiveRouteReport(visRoute, "Octahedral");
        M24_RU_CHECK(report.EffectiveGeometryRoute == "VisibilityTaskMesh" &&
                     report.GeometryReason == "task_mesh_cluster_visibility" &&
                     report.EffectiveMaterialRoute == "BindlessSpace9" &&
                     report.MaterialReason == "tier2_bindless_space9_tables" &&
                     report.EffectiveDecalRoute == "NativeDBuffer" &&
                     report.DecalRouteReason == "native_compute_tiled_dbuffer_space4" &&
                     report.ProbeStorageSummary == "Octahedral",
                     "CPU: BuildEffectiveRouteReport preserves exact route names and reasons");

        // 2. Hybrid SSS + Visibility eligibility: SSS goes ForwardOpaque, non-SSS built-in stays Visibility*
        M24_RU_CHECK(ClassifyMaterialVisibilityEligibility(visRoute, SurfaceType::Opaque, false, false, false, false, false) ==
                     MaterialVisibilityEligibility::EligibleBuiltInOpaque &&
                     ClassifyMaterialVisibilityEligibility(visRoute, SurfaceType::Opaque, false, false, false, false, true) ==
                     MaterialVisibilityEligibility::FallbackForwardSubsurface,
                     "CPU: Built-in SSS opaque falls back to Forward while non-SSS built-in opaque stays on Visibility");

        // 3. M16/M20 MaterialGraph compilation for every C24-07.1 family (Opaque, Cutout, Sheen, SSS, Clearcoat/Aniso, Refractive, Particle*)
        const std::vector<SurfaceGraphFamilySpec> families = {
            { "CPU_Opaque",    910001ull, "Opaque",      "m24_route_unif_cpu/test_albedo.tga", { 0.8f, 0.4f, 0.3f }, 0.1f, 0.4f },
            { "CPU_Cutout",    910002ull, "Cutout",      "m24_route_unif_cpu/test_cutout.tga", { 0.2f, 0.9f, 0.4f }, 0.0f, 0.5f, 0, 0.04f, 0, 0, {0,0,0}, -1.0f, {0,0,0}, 0.0f, 1.0f, 0.0f, 1.5f, 0.1f, {1,1,1}, {0,0,0}, true },
            { "CPU_Sheen",     910003ull, "Opaque",      "m24_route_unif_cpu/test_albedo.tga", { 0.2f, 0.3f, 0.7f }, 0.0f, 0.7f, 0, 0.04f, 0, 0, { 0.95f, 0.75f, 0.3f }, 0.35f },
            { "CPU_SSS",       910004ull, "Opaque",      "m24_route_unif_cpu/test_albedo.tga", { 0.9f, 0.7f, 0.6f }, 0.0f, 0.4f, 0, 0.04f, 0, 0, {0,0,0}, -1.0f, { 1.0f, 0.25f, 0.2f }, 0.75f },
            { "CPU_CoatAniso", 910005ull, "Opaque",      "m24_route_unif_cpu/test_albedo.tga", { 0.7f, 0.2f, 0.2f }, 0.85f, 0.25f, 0.9f, 0.08f, 0.75f, 0.25f },
            { "CPU_Refract",   910006ull, "Transparent", "",                                   { 0.9f, 0.95f, 1.0f }, 0.0f, 0.08f, 0, 0.04f, 0, 0, {0,0,0}, -1.0f, {0,0,0}, 0.0f, 0.35f, 0.35f, 1.45f, 0.25f, { 0.85f, 0.96f, 1.0f }, { 0.05f, 0.15f, 0.25f } }
        };
        for (const auto& f : families) {
            const auto doc = BuildSurfaceGraphDoc(f);
            MaterialGraphDiagnostic diag{};
            MaterialHLSLSource src{};
            M24_RU_CHECK(MaterialGraphHLSL::Lower(doc, src, &diag),
                         "Lower failed for " + f.Name + ": " + diag.Message);
            if (f.Name == "CPU_Refract") {
                M24_RU_CHECK(src.UsesRefraction, "CPU_Refract must report UsesRefraction = true");
            }
            if (f.Name == "CPU_SSS") {
                M24_RU_CHECK(src.UsesSubsurface, "CPU_SSS must report UsesSubsurface = true");
            }
            if (!f.TextureRel.empty()) {
                MaterialGraphBindlessEligibility elig{};
                M24_RU_CHECK(MaterialGraphHLSL::EvaluateBindlessEligibility(doc, elig, &diag) && elig.Eligible,
                             f.Name + " must be Bindless-eligible: " + diag.Message);
            }
        }
        {
            const auto pDoc = BuildParticleGraphDoc("CPU_Particle", 910007ull, "m24_route_unif_cpu/test_albedo.tga");
            MaterialGraphDiagnostic diag{};
            MaterialHLSLSource src{};
            M24_RU_CHECK(MaterialGraphHLSL::Lower(pDoc, src, &diag),
                         "Particle graph Lower failed: " + diag.Message);
            MaterialGraphBindlessEligibility elig{};
            M24_RU_CHECK(!MaterialGraphHLSL::EvaluateBindlessEligibility(pDoc, elig, &diag) && !elig.Eligible && !elig.Reason.empty(),
                         "Particle* graph must mark Bindless ineligible so VFX uses vertex-pulling path");
        }

        std::filesystem::remove_all(tempDir, ec);
        std::cout << "PASS M24RouteUnificationCPU\n";
        return true;
    }

    // -------------------------------------------------------------------------
    // GPU Subtest A: Auto Visibility Real Meshlet Admission + RenderFrameDiagnostics
    // -------------------------------------------------------------------------
    bool RunSubtestA_AutoVisibilityAndDiagnostics(RHIDevice& device,
                                                  RHISceneRenderer& renderer,
                                                  const std::filesystem::path& tempDir,
                                                  const std::string& tempRelPrefix) {
        RHITexture colorTex, depthTex;
        M24_RU_CHECK(InitRenderPair(kWidth, kHeight, colorTex, depthTex), "SubA init targets");

        M24_RU_CHECK(MaterialGraph::Save(
                         tempDir / "sub_a_decal.kiteasset",
                         BuildDecalGraphDoc("M24_SubA_Decal", 740099ull, { 0.1f, 0.35f, 0.95f }, 0.25f)),
                     "SubA save decal graph");

        auto cubeMesh = RHIMesh::CreateCube(1.2f);
        M24_RU_CHECK(cubeMesh && cubeMesh->IsValid(), "SubA create cube mesh");
        MeshletAdmittedMesh meshletBox{};
        M24_RU_CHECK(CreateAndAdmitMeshletBox(
                         renderer.GetGeometryArena(), 740001ull, "M24_AutoVisMeshletBox", { 0.65f, 0.65f, 0.65f }, meshletBox),
                     "SubA CreateAndAdmitMeshletBox failed");

        RHIMaterialDesc matDesc{};
        matDesc.BaseColor = { 0.78f, 0.35f, 0.25f, 1.0f };
        matDesc.Roughness = 0.4f;
        matDesc.Metallic = 0.1f;
        auto mat = std::make_shared<RHIMaterial>(matDesc);

        PerspectiveCamera cam(50.0f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f, 100.0f);
        SetCameraLookAt(cam, { 0.0f, 0.0f, 4.0f }, { 0.0f, 0.0f, 0.0f });

        SceneRenderSettings s{};
        s.GeometryRouteMode = GeometryVisibilityMode::Auto;
        s.EnableBindlessMaterials = true;
        s.EnableClusteredLighting = true;
        s.EnableDecals = true;
        s.EnableShadows = false;
        s.EnableGTAO = false;
        s.EnableSSR = false;
        s.EnableToneMapping = true;
        const SceneRenderSettings authoredCopy = s;

        auto vt = BuildViewTargets(device, s, kWidth, kHeight, false);
        M24_RU_CHECK(vt != nullptr, "SubA BuildViewTargets");

        // 1. Auto WITHOUT admitted meshlets -> GPUCulledIndexedIndirectLOD
        {
            RenderWorld wNoMeshlets{};
            SetupLitWorldBase(wNoMeshlets);
            RenderMeshInstance inst{};
            inst.EntityID = 101u;
            inst.StableUUID = 101ull;
            inst.NativeView = cubeMesh->CaptureView();
            inst.WorldTransform = glm::mat4(1.0f);
            inst.Material.RHIMaterialAsset = mat;
            wNoMeshlets.Meshes.push_back(inst);

            renderer.RenderWorldView(wNoMeshlets, cam, &colorTex, &depthTex, s, nullptr, vt, true);
            M24_RU_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubA no-meshlet render failed");
            M24_RU_CHECK(SettingsEqual(s, authoredCopy), "SubA authored SceneRenderSettings mutated!");

            const auto& route = renderer.GetLastEffectiveViewRoute();
            const auto& diag = renderer.GetDiagnostics().GetFrame();
            M24_RU_CHECK(!route.VisibilityBufferActive &&
                         route.GeometryRoute == EffectiveGeometryRoute::GPUCulledIndexedIndirectLOD &&
                         route.GeometryReason == "meshlet_products_absent_using_indirect_lod",
                         "SubA expected GPUCulledIndexedIndirectLOD (meshlet_products_absent_using_indirect_lod), got " +
                         diag.EffectiveRoute.EffectiveGeometryRoute + " (" + diag.EffectiveRoute.GeometryReason + ")");
            M24_RU_CHECK(diag.EffectiveRoute.EffectiveGeometryRoute == "GPUCulledIndexedIndirectLOD" &&
                         diag.EffectiveRoute.GeometryReason == "meshlet_products_absent_using_indirect_lod" &&
                         diag.EffectiveRoute.EffectiveDecalRoute == "BypassedIdle" &&
                         diag.EffectiveRoute.DecalRouteReason == "zero_active_decals_bypassed",
                         "SubA RenderFrameDiagnostics::EffectiveRoute mismatch for non-meshlet Auto scene");
        }

        // 2. Auto WITH real admitted meshlets -> VisibilityTaskMesh / VisibilityIndexedIndirect + Decal transition
        {
            RenderWorld wMeshlets{};
            SetupLitWorldBase(wMeshlets);
            RenderMeshInstance inst{};
            inst.EntityID = 102u;
            inst.StableUUID = 102ull;
            inst.NativeView = meshletBox.Mesh->CaptureView();
            inst.WorldTransform = glm::mat4(1.0f);
            inst.Material.RHIMaterialAsset = mat;
            wMeshlets.Meshes.push_back(inst);

            renderer.RenderWorldView(wMeshlets, cam, &colorTex, &depthTex, s, nullptr, vt, true);
            M24_RU_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubA meshlet Auto render failed");

            const bool supportsMesh = RenderBackendPolicy::FromDevice(device.GetCapabilities()).Supports(BackendFeature::MeshShaders);
            const auto expectedGeoRoute = supportsMesh
                ? EffectiveGeometryRoute::VisibilityTaskMesh
                : EffectiveGeometryRoute::VisibilityIndexedIndirect;
            const char* expectedGeoName = supportsMesh ? "VisibilityTaskMesh" : "VisibilityIndexedIndirect";
            const auto& route = renderer.GetLastEffectiveViewRoute();
            const auto& stats = renderer.GetLastReceiverSurfaceStats();
            const auto& diag = renderer.GetDiagnostics().GetFrame();

            M24_RU_CHECK(route.VisibilityBufferActive &&
                         route.GeometryRoute == expectedGeoRoute &&
                         route.MaterialRoute == EffectiveMaterialBindingRoute::BindlessSpace9 &&
                         stats.EligibleVisDrawCount >= 1u,
                         "SubA expected Auto with real meshlets to activate " + std::string(expectedGeoName) +
                         ", got " + diag.EffectiveRoute.EffectiveGeometryRoute + " (" + diag.EffectiveRoute.GeometryReason + ")");
            M24_RU_CHECK(diag.EffectiveRoute.EffectiveGeometryRoute == expectedGeoName &&
                         !diag.EffectiveRoute.GeometryReason.empty() &&
                         diag.EffectiveRoute.EffectiveMaterialRoute == "BindlessSpace9" &&
                         diag.EffectiveRoute.MaterialReason == "tier2_bindless_space9_tables" &&
                         diag.EffectiveRoute.EffectiveDecalRoute == "BypassedIdle",
                         "SubA RenderFrameDiagnostics::EffectiveRoute mismatch for admitted-meshlet Auto scene");

            // Add an active decal volume and verify BypassedIdle -> NativeDBuffer
            RenderDecalVolume dec{};
            dec.EntityID = 103u;
            dec.StableUUID = 103ull;
            dec.BoundsCenter = { 0.0f, 0.0f, 0.65f };
            dec.BoundsRadius = 1.0f;
            dec.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.65f)) *
                                 glm::scale(glm::mat4(1.0f), glm::vec3(0.75f, 0.75f, 0.75f));
            dec.WorldToLocal = glm::inverse(dec.WorldTransform);
            dec.Opacity = 1.0f;
            dec.RoughnessOverride = 0.25f;
            dec.TintColor = { 0.1f, 0.35f, 0.95f, 1.0f };
            dec.ChannelMask = DecalChannelMask::BaseColor | DecalChannelMask::Normal | DecalChannelMask::Roughness;
            dec.MaterialPath = tempRelPrefix + "/sub_a_decal.kiteasset";
            wMeshlets.Decals.push_back(dec);

            renderer.RenderWorldView(wMeshlets, cam, &colorTex, &depthTex, s, nullptr, vt, false);
            M24_RU_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubA meshlet+decal render failed");
            const auto& decDiag = renderer.GetDiagnostics().GetFrame();
            M24_RU_CHECK(decDiag.EffectiveRoute.EffectiveDecalRoute == "NativeDBuffer" &&
                         decDiag.EffectiveRoute.DecalRouteReason == "native_compute_tiled_dbuffer_space4" &&
                         decDiag.DecalTelemetry.ActiveDecalCount == 1u,
                         "SubA expected NativeDBuffer + ActiveDecalCount==1, got " + decDiag.EffectiveRoute.EffectiveDecalRoute);
        }

        std::cout << "  PASS SubtestA Auto Visibility Real Meshlets + RenderFrameDiagnostics Routes & Reasons\n";
        return true;
    }

    bool RunRenderServiceRouteCheck(RHIDevice& device) {
        RHITexture colorTex, depthTex;
        M24_RU_CHECK(InitRenderPair(kWidth, kHeight, colorTex, depthTex), "RenderServiceCheck init targets");

        auto cubeMesh = RHIMesh::CreateCube(1.2f);
        M24_RU_CHECK(cubeMesh && cubeMesh->IsValid(), "RenderServiceCheck cube mesh");

        PerspectiveCamera cam(50.0f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f, 100.0f);
        SetCameraLookAt(cam, { 0.0f, 0.0f, 4.0f }, { 0.0f, 0.0f, 0.0f });

        SceneRenderSettings s{};
        s.GeometryRouteMode = GeometryVisibilityMode::Auto;
        s.EnableBindlessMaterials = true;
        s.EnableClusteredLighting = true;
        s.EnableDecals = true;
        s.EnableShadows = false;
        s.EnableGTAO = false;
        s.EnableSSR = false;
        s.EnableToneMapping = true;

        auto vt = BuildViewTargets(device, s, kWidth, kHeight, false);
        M24_RU_CHECK(vt != nullptr, "RenderServiceCheck BuildViewTargets");

        M24_RU_CHECK(RenderService::Get().Init(), "RenderServiceCheck Init");
        Scene svcScene;
        auto camEnt = svcScene.CreateEntity("Camera");
        camEnt.AddComponent<CameraComponent>();
        auto meshEnt = svcScene.CreateEntity("AutoBox");
        meshEnt.AddComponent<MeshComponent>().RHIMeshAsset = cubeMesh;
        ViewRequest req{};
        req.Width = kWidth;
        req.Height = kHeight;
        req.Camera = cam;
        req.Settings = s;
        req.ColorTarget = &colorTex;
        req.DepthTarget = &depthTex;
        req.ViewTargets = vt;
        req.CameraCut = true;
        const RenderResult rr = RenderService::Get().RenderView(svcScene, req);
        const auto svcDiag = RenderService::Get().GetLastFrameDiagnostics();
        RenderService::Get().Shutdown();
        M24_RU_CHECK(rr.Success &&
                     rr.EffectiveRoute.EffectiveGeometryRoute == "GPUCulledIndexedIndirectLOD" &&
                     rr.EffectiveRoute.GeometryReason == "meshlet_products_absent_using_indirect_lod" &&
                     svcDiag.EffectiveRoute.EffectiveGeometryRoute == rr.EffectiveRoute.EffectiveGeometryRoute &&
                     svcDiag.EffectiveRoute.GeometryReason == rr.EffectiveRoute.GeometryReason,
                     "RenderServiceCheck Result & GetLastFrameDiagnostics must report exact routes & reasons");
        std::cout << "  PASS RenderService EffectiveRoute + Reasons Propagation\n";
        return true;
    }

    // -------------------------------------------------------------------------
    // GPU Subtest B: Hybrid SSS + Visibility Scene (!useSSS global disable lifted)
    // -------------------------------------------------------------------------
    bool RunSubtestB_HybridSSSAndVisibility(RHIDevice& device,
                                            RHISceneRenderer& renderer,
                                            const std::filesystem::path& tempDir,
                                            const std::string& tempRelPrefix) {
        RHITexture colorTex, depthTex;
        M24_RU_CHECK(InitRenderPair(kWidth, kHeight, colorTex, depthTex), "SubB init targets");

        M24_RU_CHECK(WriteSolidOrGradientTGA(tempDir / "sss_albedo.tga", 16u, 16u, false, false, { 225, 225, 225, 255 }),
                     "SubB write sss TGA");

        SurfaceGraphFamilySpec sssGraphSpec{};
        sssGraphSpec.Name = "M24_Hybrid_SSSGraph";
        sssGraphSpec.Identity = 741001ull;
        sssGraphSpec.TextureRel = tempRelPrefix + "/sss_albedo.tga";
        sssGraphSpec.Tint = { 0.85f, 0.55f, 0.45f };
        sssGraphSpec.Roughness = 0.42f;
        sssGraphSpec.SubsurfaceColor = { 1.0f, 0.30f, 0.22f };
        sssGraphSpec.SubsurfaceRadius = 0.85f;
        const std::filesystem::path sssGraphPath = tempDir / "mg_hybrid_sss.kiteasset";
        M24_RU_CHECK(MaterialGraph::Save(sssGraphPath, BuildSurfaceGraphDoc(sssGraphSpec)), "SubB save SSS graph");

        MeshletAdmittedMesh leftVisBox{}, rightSSSBox{}, centerGraphBox{};
        M24_RU_CHECK(CreateAndAdmitMeshletBox(renderer.GetGeometryArena(), 741010ull, "SubB_VisNonSSS", { 0.52f, 0.65f, 0.52f }, leftVisBox) &&
                     CreateAndAdmitMeshletBox(renderer.GetGeometryArena(), 741011ull, "SubB_BuiltinSSS", { 0.52f, 0.65f, 0.52f }, rightSSSBox) &&
                     CreateAndAdmitMeshletBox(renderer.GetGeometryArena(), 741012ull, "SubB_GraphSSS", { 0.45f, 0.45f, 0.45f }, centerGraphBox),
                     "SubB CreateAndAdmitMeshletBox failed");

        RHIMaterialDesc nonSSSMatDesc{};
        nonSSSMatDesc.BaseColor = { 0.22f, 0.55f, 0.88f, 1.0f };
        nonSSSMatDesc.Roughness = 0.35f;
        nonSSSMatDesc.SubsurfaceEnabled = false;
        auto nonSSSMat = std::make_shared<RHIMaterial>(nonSSSMatDesc);

        RHIMaterialDesc builtinSSSMatDesc{};
        builtinSSSMatDesc.BaseColor = { 0.92f, 0.48f, 0.36f, 1.0f };
        builtinSSSMatDesc.Roughness = 0.42f;
        builtinSSSMatDesc.SubsurfaceEnabled = true;
        builtinSSSMatDesc.SubsurfaceColor = { 1.0f, 0.28f, 0.20f };
        builtinSSSMatDesc.SubsurfaceRadius = 0.85f;
        auto builtinSSSMat = std::make_shared<RHIMaterial>(builtinSSSMatDesc);

        RenderWorld world{};
        SetupLitWorldBase(world);

        RenderMeshInstance iLeft{};
        iLeft.EntityID = 201u;
        iLeft.StableUUID = 201ull;
        iLeft.NativeView = leftVisBox.Mesh->CaptureView();
        iLeft.WorldTransform = glm::translate(glm::mat4(1.0f), { -1.25f, 0.0f, 0.0f });
        iLeft.Material.RHIMaterialAsset = nonSSSMat;
        world.Meshes.push_back(iLeft);

        RenderMeshInstance iRight{};
        iRight.EntityID = 202u;
        iRight.StableUUID = 202ull;
        iRight.NativeView = rightSSSBox.Mesh->CaptureView();
        iRight.WorldTransform = glm::translate(glm::mat4(1.0f), { +1.25f, 0.0f, 0.0f });
        iRight.Material.RHIMaterialAsset = builtinSSSMat;
        world.Meshes.push_back(iRight);

        RenderMeshInstance iCenter{};
        iCenter.EntityID = 203u;
        iCenter.StableUUID = 203ull;
        iCenter.NativeView = centerGraphBox.Mesh->CaptureView();
        iCenter.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, -0.35f, 0.35f });
        iCenter.Material.UseMaterialGraph = true;
        iCenter.Material.MaterialPath = tempRelPrefix + "/mg_hybrid_sss.kiteasset";
        world.Meshes.push_back(iCenter);

        PerspectiveCamera cam(50.0f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f, 100.0f);
        SetCameraLookAt(cam, { 0.0f, 0.25f, 4.4f }, { 0.0f, 0.0f, 0.0f });

        SceneRenderSettings hybridSet{};
        hybridSet.GeometryRouteMode = GeometryVisibilityMode::Auto;
        hybridSet.EnableBindlessMaterials = true;
        hybridSet.EnableClusteredLighting = true;
        hybridSet.EnableSubsurfaceScattering = true;
        hybridSet.EnableDecals = false;
        hybridSet.EnableShadows = false;
        hybridSet.EnableGTAO = false;
        hybridSet.EnableSSR = false;
        hybridSet.EnableToneMapping = true;

        auto vt = BuildViewTargets(device, hybridSet, kWidth, kHeight, true);
        M24_RU_CHECK(vt != nullptr, "SubB BuildViewTargets failed");

        SceneRenderSettings fwdSet = hybridSet;
        fwdSet.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, fwdSet, nullptr, vt, true);
        M24_RU_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubB CPUForward SSS reference failed");
        const auto fwdRefImg = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
        M24_RU_CHECK(CountNonFinite(fwdRefImg) == 0u, "SubB CPUForward ref non-finite pixels");

        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, hybridSet, nullptr, vt, true);
        M24_RU_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubB Hybrid Auto Vis+SSS failed");
        const auto& route = renderer.GetLastEffectiveViewRoute();
        const auto& stats = renderer.GetLastReceiverSurfaceStats();
        M24_RU_CHECK(route.VisibilityBufferActive &&
                     (route.GeometryRoute == EffectiveGeometryRoute::VisibilityTaskMesh ||
                      route.GeometryRoute == EffectiveGeometryRoute::VisibilityIndexedIndirect),
                     "SubB expected Visibility* active alongside SSS (!useSSS disable lifted)");
        M24_RU_CHECK(stats.EligibleVisDrawCount == 1u && stats.FallbackForwardDrawCount >= 2u,
                     "SubB expected 1 non-SSS item on Visibility* and >=2 SSS items on ForwardOpaquePass, got vis=" +
                     std::to_string(stats.EligibleVisDrawCount) + " fwd=" + std::to_string(stats.FallbackForwardDrawCount));

        const auto hybridImg = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
        M24_RU_CHECK(CountNonFinite(hybridImg) == 0u, "SubB hybrid Vis+SSS non-finite pixels");
        const double psnr = ComputePSNR(hybridImg, fwdRefImg);
        M24_RU_CHECK(psnr >= 40.0,
                     "SubB Hybrid Vis+SSS vs CPUForward SSS PSNR below 40.0 dB threshold: " + std::to_string(psnr));

        // Verify distinct non-SSS cube (left) vs warm SSS cube (right) & non-zero projected center SSS graph
        uint32_t lx = 0u, ly = 0u, rx = 0u, ry = 0u, cx = 0u, cy = 0u;
        M24_RU_CHECK(ProjectWorldPoint(cam, kWidth, kHeight, { -1.25f, 0.0f, 0.52f }, lx, ly) &&
                     ProjectWorldPoint(cam, kWidth, kHeight, { +1.25f, 0.0f, 0.52f }, rx, ry) &&
                     ProjectWorldPoint(cam, kWidth, kHeight, { 0.0f, -0.35f, 0.80f }, cx, cy),
                     "SubB pixel projection failed");
        const auto& pxLeft = hybridImg[static_cast<size_t>(ly) * kWidth + lx];
        const auto& pxRight = hybridImg[static_cast<size_t>(ry) * kWidth + rx];
        const auto& pxCenter = hybridImg[static_cast<size_t>(cy) * kWidth + cx];
        const auto& refLeft = fwdRefImg[static_cast<size_t>(ly) * kWidth + lx];
        const auto& refRight = fwdRefImg[static_cast<size_t>(ry) * kWidth + rx];
        const auto& refCenter = fwdRefImg[static_cast<size_t>(cy) * kWidth + cx];
        M24_RU_CHECK(pxLeft.b > pxLeft.r + 0.08f && pxRight.r > pxRight.b + 0.05f && pxCenter.r > pxCenter.b + 0.04f,
                     "SubB expected blue Vis non-SSS left and warm Forward SSS right/center pixels; hyb L=" +
                     FormatPx(pxLeft) + " R=" + FormatPx(pxRight) + " C=" + FormatPx(pxCenter) +
                     " ref L=" + FormatPx(refLeft) + " R=" + FormatPx(refRight) + " C=" + FormatPx(refCenter));

        std::cout << "  PASS SubtestB Hybrid SSS + Visibility (visDraws=" << stats.EligibleVisDrawCount
                  << ", fwdDraws=" << stats.FallbackForwardDrawCount << ", PSNR=" << psnr << " dB)\n";
        return true;
    }

    // -------------------------------------------------------------------------
    // GPU Subtest C: All M16 Graph Families across BindlessSpace9 vs FixedSlotSpace1,
    //                Cutout, Decals, Refractive Decal-Lit Backdrop, Reflection Fallback
    // -------------------------------------------------------------------------
    bool RunSubtestC_AllMaterialGraphFamiliesAndRefraction(RHIDevice& device,
                                                            RHISceneRenderer& renderer,
                                                            const std::filesystem::path& tempDir,
                                                            const std::string& tempRelPrefix) {
        RHITexture colorTex, depthTex;
        M24_RU_CHECK(InitRenderPair(kWidth, kHeight, colorTex, depthTex), "SubC init targets");

        M24_RU_CHECK(WriteSolidOrGradientTGA(tempDir / "c_albedo.tga", 16u, 16u, false, true, { 235, 235, 235, 255 }) &&
                     WriteSolidOrGradientTGA(tempDir / "c_cutout.tga", 16u, 16u, true, false, { 90, 220, 40, 255 }),
                     "SubC write texture inputs");

        const std::vector<SurfaceGraphFamilySpec> specs = {
            { "M24_G_Opaque",   742001ull, "Opaque",      tempRelPrefix + "/c_albedo.tga", { 0.85f, 0.35f, 0.25f }, 0.1f, 0.38f },
            { "M24_G_Cutout",   742002ull, "Cutout",      tempRelPrefix + "/c_cutout.tga", { 0.45f, 0.90f, 0.40f }, 0.0f, 0.45f, 0, 0.04f, 0, 0, {0,0,0}, -1.0f, {0,0,0}, 0.0f, 1.0f, 0.0f, 1.5f, 0.1f, {1,1,1}, {0,0,0}, true },
            { "M24_G_Sheen",    742003ull, "Opaque",      tempRelPrefix + "/c_albedo.tga", { 0.22f, 0.30f, 0.65f }, 0.0f, 0.72f, 0, 0.04f, 0, 0, { 0.95f, 0.78f, 0.32f }, 0.30f },
            { "M24_G_CoatAnis", 742004ull, "Opaque",      tempRelPrefix + "/c_albedo.tga", { 0.75f, 0.25f, 0.20f }, 0.82f, 0.22f, 0.92f, 0.06f, 0.80f, 0.35f },
            { "M24_G_SSS",      742005ull, "Opaque",      tempRelPrefix + "/c_albedo.tga", { 0.88f, 0.68f, 0.58f }, 0.0f, 0.45f, 0, 0.04f, 0, 0, {0,0,0}, -1.0f, { 1.0f, 0.28f, 0.20f }, 0.65f },
            { "M24_G_Refract",  742006ull, "Transparent", "",                              { 0.95f, 0.98f, 1.00f }, 0.0f, 0.06f, 0, 0.04f, 0, 0, {0,0,0}, -1.0f, {0,0,0}, 0.0f, 0.25f, 0.35f, 1.45f, 0.25f, { 0.85f, 0.96f, 1.0f }, { 0.04f, 0.08f, 0.12f } }
        };
        const std::array<const char*, 6> fileNames = {
            "g_opaque.kiteasset", "g_cutout.kiteasset", "g_sheen.kiteasset",
            "g_coatanis.kiteasset", "g_sss.kiteasset", "g_refract.kiteasset"
        };
        for (size_t i = 0u; i < specs.size(); ++i) {
            M24_RU_CHECK(MaterialGraph::Save(tempDir / fileNames[i], BuildSurfaceGraphDoc(specs[i])),
                         std::string("SubC save ") + fileNames[i]);
        }

        // First compare all Bindless-eligible graph families (Opaque, Cutout, Sheen, CoatAniso, Refract) BindlessSpace9 vs FixedSlotSpace1
        auto tileQuad = CreateVerticalQuad(0.95f, 0.95f, "SubC_TileQuad");
        auto backdropQuad = CreateVerticalQuad(4.5f, 2.2f, "SubC_BackdropQuad");
        M24_RU_CHECK(tileQuad && tileQuad->IsValid() && backdropQuad && backdropQuad->IsValid(), "SubC meshes");

        RHIMaterialDesc backMatDesc{};
        backMatDesc.BaseColor = { 0.55f, 0.55f, 0.55f, 1.0f };
        backMatDesc.Roughness = 0.65f;
        auto backMat = std::make_shared<RHIMaterial>(backMatDesc);

        M24_RU_CHECK(MaterialGraph::Save(
                         tempDir / "sub_c_decal.kiteasset",
                         BuildDecalGraphDoc("M24_SubC_Decal", 742099ull, { 0.08f, 0.30f, 0.98f }, 0.30f)),
                     "SubC save decal graph");

        RenderWorld parityWorld{};
        SetupLitWorldBase(parityWorld);

        RenderMeshInstance wallInst{};
        wallInst.EntityID = 301u;
        wallInst.StableUUID = 301ull;
        wallInst.NativeView = backdropQuad->CaptureView();
        wallInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -1.2f });
        wallInst.Material.RHIMaterialAsset = backMat;
        parityWorld.Meshes.push_back(wallInst);

        const std::array<glm::vec3, 5> positions = {{
            { -1.6f,  0.55f, -0.3f }, // Opaque
            { -0.5f,  0.55f, -0.3f }, // Cutout
            {  0.6f,  0.55f, -0.3f }, // Sheen
            {  1.65f, 0.55f, -0.3f }, // Coat+Aniso
            {  0.0f, -0.55f,  0.2f }  // Refractive over decal-lit backdrop
        }};
        const std::array<size_t, 5> tileFileIdx = { 0u, 1u, 2u, 3u, 5u };
        for (size_t i = 0u; i < 5u; ++i) {
            RenderMeshInstance inst{};
            inst.EntityID = static_cast<uint32_t>(310u + i);
            inst.StableUUID = 310ull + i;
            inst.NativeView = tileQuad->CaptureView();
            inst.WorldTransform = glm::translate(glm::mat4(1.0f), positions[i]);
            inst.Material.UseMaterialGraph = true;
            inst.Material.MaterialPath = tempRelPrefix + "/" + fileNames[tileFileIdx[i]];
            parityWorld.Meshes.push_back(inst);
        }

        // Decal projected onto backdrop wall right behind Refractive tile + Cutout tile (Z=-1.2)
        // AND intentionally deep enough along -Z to intersect Z=0.2 (proving Refractive does NOT receive DBuffer writes)
        RenderDecalVolume dec{};
        dec.EntityID = 399u;
        dec.StableUUID = 399ull;
        dec.BoundsCenter = { 0.0f, -0.25f, -0.5f };
        dec.BoundsRadius = 2.0f;
        dec.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -0.25f, -0.5f)) *
                             glm::scale(glm::mat4(1.0f), glm::vec3(1.4f, 1.4f, 1.8f));
        dec.WorldToLocal = glm::inverse(dec.WorldTransform);
        dec.Opacity = 1.0f;
        dec.RoughnessOverride = 0.30f;
        dec.TintColor = { 0.08f, 0.30f, 0.98f, 1.0f };
        dec.ChannelMask = DecalChannelMask::BaseColor | DecalChannelMask::Roughness;
        dec.MaterialPath = tempRelPrefix + "/sub_c_decal.kiteasset";

        RenderWorld decalWorld = parityWorld;
        decalWorld.Decals.push_back(dec);

        PerspectiveCamera cam(50.0f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f, 100.0f);
        SetCameraLookAt(cam, { 0.0f, 0.0f, 4.2f }, { 0.0f, 0.0f, -0.3f });

        SceneRenderSettings baseSet{};
        baseSet.GeometryRouteMode = GeometryVisibilityMode::Auto;
        baseSet.EnableClusteredLighting = true;
        baseSet.EnableDecals = true;
        baseSet.EnableSubsurfaceScattering = false;
        baseSet.EnableShadows = false;
        baseSet.EnableGTAO = false;
        baseSet.EnableSSR = false;
        baseSet.EnableToneMapping = true;

        auto vtNoSSS = BuildViewTargets(device, baseSet, kWidth, kHeight, false);
        M24_RU_CHECK(vtNoSSS != nullptr, "SubC BuildViewTargets");

        SceneRenderSettings bindlessSet = baseSet;
        bindlessSet.EnableBindlessMaterials = true;
        renderer.RenderWorldView(decalWorld, cam, &colorTex, &depthTex, bindlessSet, nullptr, vtNoSSS, true);
        M24_RU_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubC BindlessSpace9 render failed");
        const auto bindlessStats = renderer.GetLastReceiverSurfaceStats();
        const auto bindlessImg = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
        M24_RU_CHECK(CountNonFinite(bindlessImg) == 0u && bindlessStats.MaterialGraphBindlessDrawCount >= 4u,
                     "SubC expected >=4 BindlessSpace9 graph draws, got " +
                     std::to_string(bindlessStats.MaterialGraphBindlessDrawCount));

        SceneRenderSettings fixedSet = baseSet;
        fixedSet.EnableBindlessMaterials = false;
        renderer.RenderWorldView(decalWorld, cam, &colorTex, &depthTex, fixedSet, nullptr, vtNoSSS, true);
        M24_RU_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubC FixedSlotSpace1 render failed");
        const auto fixedStats = renderer.GetLastReceiverSurfaceStats();
        const auto fixedImg = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
        M24_RU_CHECK(CountNonFinite(fixedImg) == 0u && fixedStats.MaterialGraphBindlessDrawCount == 0u,
                     "SubC FixedSlotSpace1 reference expected 0 bindless draws");

        const double graphParityPSNR = ComputePSNR(bindlessImg, fixedImg);
        M24_RU_CHECK(graphParityPSNR >= 40.0,
                     "SubC BindlessSpace9 vs FixedSlotSpace1 MaterialGraph parity PSNR < 40.0 dB: " +
                     std::to_string(graphParityPSNR));

        // Verify Refractive tile samples finished DECAL-LIT opaque color vs un-decaled backdrop
        renderer.RenderWorldView(parityWorld, cam, &colorTex, &depthTex, bindlessSet, nullptr, vtNoSSS, true);
        M24_RU_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubC no-decal control failed");
        const auto noDecalImg = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
        uint32_t rx = 0u, ry = 0u, cxCutLowX = 0u, cxCutLowY = 0u, cxCutHighX = 0u, cxCutHighY = 0u;
        M24_RU_CHECK(ProjectWorldPoint(cam, kWidth, kHeight, { 0.0f, -0.55f, 0.2f }, rx, ry) &&
                     ProjectWorldPoint(cam, kWidth, kHeight, { -0.5f, 0.55f - 0.22f, -0.3f }, cxCutLowX, cxCutLowY) &&
                     ProjectWorldPoint(cam, kWidth, kHeight, { -0.5f, 0.55f + 0.22f, -0.3f }, cxCutHighX, cxCutHighY),
                     "SubC point projection failed");
        const auto& pxRefrDecal = bindlessImg[static_cast<size_t>(ry) * kWidth + rx];
        const auto& pxRefrNoDecal = noDecalImg[static_cast<size_t>(ry) * kWidth + rx];
        M24_RU_CHECK(pxRefrDecal.b > pxRefrNoDecal.b + 0.08f,
                     "SubC Refractive MaterialGraph did not sample decal-lit opaque scene color behind it; decal=" +
                     FormatPx(pxRefrDecal) + " noDecal=" + FormatPx(pxRefrNoDecal));

        // Verify Cutout discards one half (gray backdrop visible) vs keeps opaque green half
        const auto& pxCutLow = bindlessImg[static_cast<size_t>(cxCutLowY) * kWidth + cxCutLowX];
        const auto& pxCutHigh = bindlessImg[static_cast<size_t>(cxCutHighY) * kWidth + cxCutHighX];
        M24_RU_CHECK(std::abs(pxCutHigh.g - pxCutLow.g) > 0.06f && std::max(pxCutHigh.g, pxCutLow.g) > std::max(pxCutHigh.r, pxCutLow.r),
                     "SubC Cutout MaterialGraph expected discarded half showing backdrop vs opaque green half; low=" +
                     FormatPx(pxCutLow) + " high=" + FormatPx(pxCutHigh));

        // Verify SSS MaterialGraph + Reflection Fallback (SSR + Octahedral -> FixedSlotSpace1 + PSSSSMain + t9..t12 space4)
        {
            RenderWorld full6World = decalWorld;
            RenderMeshInstance sssInst{};
            sssInst.EntityID = 360u;
            sssInst.StableUUID = 360ull;
            sssInst.NativeView = tileQuad->CaptureView();
            sssInst.WorldTransform = glm::translate(glm::mat4(1.0f), { -1.6f, -0.55f, -0.25f });
            sssInst.Material.UseMaterialGraph = true;
            sssInst.Material.MaterialPath = tempRelPrefix + "/g_sss.kiteasset";
            full6World.Meshes.push_back(sssInst);

            SceneRenderSettings ssrSSS = bindlessSet;
            ssrSSS.EnableSubsurfaceScattering = true;
            ssrSSS.EnableSSR = true;
            ssrSSS.ProbeStorageMode = ReflectionProbeStorageMode::Octahedral;
            auto vtSSROct = BuildViewTargets(device, ssrSSS, kWidth, kHeight, true);
            M24_RU_CHECK(vtSSROct != nullptr, "SubC BuildViewTargets SSS+SSR failed");

            renderer.RenderWorldView(full6World, cam, &colorTex, &depthTex, ssrSSS, nullptr, vtSSROct, true);
            M24_RU_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubC 6-family SSR+SSS+Oct render failed");
            const auto reflImg = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
            M24_RU_CHECK(CountNonFinite(reflImg) == 0u, "SubC SSR+SSS+Oct non-finite pixels");
            const auto& diag = renderer.GetDiagnostics().GetFrame();
            const auto reflStats = renderer.GetLastReceiverSurfaceStats();
            M24_RU_CHECK(diag.EffectiveRoute.EffectiveProbeStorageMode == "Octahedral" &&
                         reflStats.MaterialGraphFixedFallbackCount >= 1u,
                         "SubC expected Octahedral + FixedSlotSpace1 fallback under reflectionMRT/sssMRT; probe=" +
                         diag.EffectiveRoute.EffectiveProbeStorageMode +
                         " fixedFallback=" + std::to_string(reflStats.MaterialGraphFixedFallbackCount) +
                         " bindlessDraws=" + std::to_string(reflStats.MaterialGraphBindlessDrawCount));
        }

        std::cout << "  PASS SubtestC All 6 M16 Graph Families Bindless vs FixedSlot (PSNR=" << graphParityPSNR
                  << " dB) + Refractive Decal-Lit Color + Reflection Fallback\n";
        return true;
    }

    // -------------------------------------------------------------------------
    // GPU Subtest D: M20 Particle* MaterialGraphs (space4 t0..t15, Cubemap & Octahedral)
    //                + VFXTranslucentPass (no DBuffer writes)
    // -------------------------------------------------------------------------
    bool RunSubtestD_ParticleGraphsAndOctahedralProbes(RHIDevice& device,
                                                        RHISceneRenderer& renderer,
                                                        const std::filesystem::path& tempDir,
                                                        const std::string& tempRelPrefix) {
        RHITexture colorTex, depthTex;
        M24_RU_CHECK(InitRenderPair(kWidth, kHeight, colorTex, depthTex), "SubD init targets");

        {
            std::error_code mkEc;
            std::filesystem::create_directories(tempDir, mkEc);
        }
        M24_RU_CHECK(WriteSolidOrGradientTGA(tempDir / "p_white.tga", 16u, 16u, false, false, { 250, 250, 250, 255 }),
                     "SubD write particle TGA: " + tempDir.string());
        const std::filesystem::path pGraphPath = tempDir / "mg_particle_pbr.kiteasset";
        M24_RU_CHECK(MaterialGraph::Save(
                         pGraphPath,
                         BuildParticleGraphDoc("M24_ParticlePBR", 743001ull, tempRelPrefix + "/p_white.tga")),
                     "SubD save Particle* graph");

        auto wallQuad = CreateVerticalQuad(4.0f, 3.0f, "SubD_WallQuad");
        auto greenCube = RHIMesh::CreateCube(1.8f);
        M24_RU_CHECK(wallQuad && wallQuad->IsValid() && greenCube && greenCube->IsValid(), "SubD meshes");

        RHIMaterialDesc wallMatDesc{};
        wallMatDesc.BaseColor = { 0.12f, 0.12f, 0.12f, 1.0f };
        wallMatDesc.Roughness = 0.95f;
        auto wallMat = std::make_shared<RHIMaterial>(wallMatDesc);

        RHIMaterialDesc probeEnvMatDesc{};
        probeEnvMatDesc.BaseColor = { 0.05f, 0.95f, 0.25f, 1.0f };
        probeEnvMatDesc.EmissiveColor = { 0.08f, 1.80f, 0.20f }; // Bright green bounce for probe capture
        probeEnvMatDesc.EmissiveIntensity = 1.6f;
        auto probeEnvMat = std::make_shared<RHIMaterial>(probeEnvMatDesc);

        M24_RU_CHECK(MaterialGraph::Save(
                         tempDir / "sub_d_decal.kiteasset",
                         BuildDecalGraphDoc("M24_SubD_Decal", 743099ull, { 0.98f, 0.08f, 0.72f }, 0.95f)),
                     "SubD save decal graph");

        RenderWorld world{};
        SetupLitWorldBase(world);

        RenderMeshInstance wallInst{};
        wallInst.EntityID = 401u;
        wallInst.StableUUID = 401ull;
        wallInst.NativeView = wallQuad->CaptureView();
        wallInst.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, -1.6f });
        wallInst.Material.RHIMaterialAsset = wallMat;
        world.Meshes.push_back(wallInst);

        // Compact bright green emissive box behind camera inside probe capture radius:
        // Low-roughness metallic particle reflects it strongly along +Z while rough matte wall keeps decal magenta!
        RenderMeshInstance envBox{};
        envBox.EntityID = 402u;
        envBox.StableUUID = 402ull;
        envBox.NativeView = greenCube->CaptureView();
        envBox.WorldTransform = glm::translate(glm::mat4(1.0f), { 0.0f, 0.0f, 4.5f }) *
                                glm::scale(glm::mat4(1.0f), { 1.6f, 1.6f, 0.4f });
        envBox.Material.RHIMaterialAsset = probeEnvMat;
        world.Meshes.push_back(envBox);

        RenderReflectionProbe probe{};
        probe.EntityID = 403u;
        probe.StableUUID = 403ull;
        probe.Position = { 0.0f, 0.0f, 0.5f };
        probe.WorldTransform = glm::translate(glm::mat4(1.0f), probe.Position);
        probe.BoxExtents = { 12.0f, 12.0f, 12.0f };
        probe.Radius = 12.0f;
        probe.Shape = 0;
        probe.DynamicCapture = true;
        probe.CaptureMode = ReflectionProbeCaptureMode::Automatic;
        probe.StorageMode = ReflectionProbeStorageMode::Auto;
        probe.BlendDistance = 0.0f;
        probe.Intensity = 1.0f;
        probe.CaptureResolution = 64u;
        world.ReflectionProbes.push_back(probe);

        RenderDecalVolume dec{};
        dec.EntityID = 404u;
        dec.StableUUID = 404ull;
        dec.BoundsCenter = { 0.0f, 0.0f, -0.4f };
        dec.BoundsRadius = 2.0f;
        dec.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -0.4f)) *
                             glm::scale(glm::mat4(1.0f), glm::vec3(2.5f, 2.5f, 3.0f));
        dec.WorldToLocal = glm::inverse(dec.WorldTransform);
        dec.Opacity = 1.0f;
        dec.RoughnessOverride = 0.95f;
        dec.TintColor = { 0.98f, 0.08f, 0.72f, 1.0f };
        dec.ChannelMask = DecalChannelMask::BaseColor | DecalChannelMask::Roughness;
        dec.MaterialPath = tempRelPrefix + "/sub_d_decal.kiteasset";
        world.Decals.push_back(dec);

        // Translucent metallic particle billboard using M20 Particle* MaterialGraph
        VFXEmitterHeader pHdr{};
        pHdr.LocalToWorld = glm::mat4(1.0f);
        pHdr.AtlasAndSoftParams = { 1.0f, 1.0f, 0.0f, 0.0f };
        pHdr.FadeParams = { 0.0f, 0.0f, 0.0f, 0.0f };
        pHdr.LightingAndStretch = { 0.0f, 0.0f, 1.0f, 0.0f };
        pHdr.ModeFlags = {
            0u,
            0u,
            static_cast<uint32_t>(VFXBlendMode::AlphaBlend),
            (static_cast<uint32_t>(VFXShadingModel::StandardPBR) & 0xFFFFu) |
                (static_cast<uint32_t>(VFXFloatToHalf(1.0f)) << 16u)
        };
        world.VFX.EmitterHeaders.push_back(pHdr);

        VFXRenderParticle p{};
        p.Position = { 0.0f, 0.0f, 0.45f };
        p.Velocity = { 0.0f, 0.5f, 0.0f };
        p.ScaleX = 0.70f;
        p.ScaleY = 0.70f;
        p.ScaleZ = 0.70f;
        VFXPackQuatFrom2DRotation(0.0f, p.QuatSnorm16_XY, p.QuatSnorm16_ZW);
        p.ColorRG_Half = VFXPackHalf2(0.85f, 0.85f);
        p.ColorBA_Half = VFXPackHalf2(0.85f, 0.90f); // Alpha ~ 0.90
        p.AgeAndSubBlend_Half2 = VFXPackHalf2(0.25f, 0.0f);
        p.ParticleUID = 77u;
        world.VFX.Particles.push_back(p);

        RenderVFXEmitterBatch batch{};
        batch.HeaderIndex = 0u;
        batch.ParticleOffset = 0u;
        batch.ParticleCount = 1u;
        batch.SortLayer = 0;
        batch.GeometryMode = VFXGeometryMode::Billboard;
        batch.BlendMode = VFXBlendMode::AlphaBlend;
        batch.ShadingModel = VFXShadingModel::StandardPBR;
        batch.LightingEnabled = true;
        batch.Material.BlendMode = VFXBlendMode::AlphaBlend;
        batch.Material.ShadingModel = VFXShadingModel::StandardPBR;
        batch.Material.LightingEnabled = true;
        batch.Material.BaseColor = { 0.85f, 0.85f, 0.85f, 0.92f };
        batch.Material.UseMaterialGraph = true;
        batch.Material.MaterialPath = tempRelPrefix + "/mg_particle_pbr.kiteasset";
        batch.MaterialResolved = true;
        world.VFX.Batches.push_back(batch);

        PerspectiveCamera cam(50.0f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f, 100.0f);
        SetCameraLookAt(cam, { 0.0f, 0.0f, 3.6f }, { 0.0f, 0.0f, 0.0f });

        SceneRenderSettings s{};
        s.GeometryRouteMode = GeometryVisibilityMode::Auto;
        s.EnableBindlessMaterials = true;
        s.EnableClusteredLighting = true;
        s.EnableDecals = true;
        s.EnableParticles = true;
        s.EnableShadows = false;
        s.EnableGTAO = false;
        s.EnableSSR = false;
        s.EnableToneMapping = true;

        auto vt = BuildViewTargets(device, s, kWidth, kHeight, false);
        M24_RU_CHECK(vt != nullptr, "SubD BuildViewTargets failed");

        SceneRenderSettings cubemapSet = s;
        cubemapSet.ProbeStorageMode = ReflectionProbeStorageMode::Cubemap;
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, cubemapSet, nullptr, vt, true);
        M24_RU_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubD Cubemap particle render failed");
        const auto cubeImg = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
        M24_RU_CHECK(CountNonFinite(cubeImg) == 0u, "SubD Cubemap non-finite pixels");
        for (const auto& fb : renderer.GetDiagnostics().GetFrame().Fallbacks) {
            M24_RU_CHECK(fb.find("vfx_material_graph_fallback") == std::string::npos,
                         "SubD Particle* MaterialGraph hit fallback on Cubemap: " + fb);
        }

        SceneRenderSettings octSet = s;
        octSet.ProbeStorageMode = ReflectionProbeStorageMode::Octahedral;
        renderer.RenderWorldView(world, cam, &colorTex, &depthTex, octSet, nullptr, vt, true);
        M24_RU_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubD Octahedral particle render failed");
        const auto octImg = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
        M24_RU_CHECK(CountNonFinite(octImg) == 0u, "SubD Octahedral non-finite pixels");
        M24_RU_CHECK(renderer.GetDiagnostics().GetFrame().EffectiveRoute.EffectiveProbeStorageMode == "Octahedral",
                     "SubD expected Octahedral effective probe storage");
        for (const auto& fb : renderer.GetDiagnostics().GetFrame().Fallbacks) {
            M24_RU_CHECK(fb.find("vfx_material_graph_fallback") == std::string::npos,
                         "SubD Particle* MaterialGraph hit fallback on Octahedral: " + fb);
        }

        uint32_t cornerX = 16u, cornerY = 16u;
        // (-1.0, -0.7, -1.6) projects to (-0.606, -0.424) at particle plane z=0.45:
        // strictly OUTSIDE [-0.35, +0.35] particle quad, strictly INSIDE [-1.25, +1.25] decal box!
        M24_RU_CHECK(ProjectWorldPoint(cam, kWidth, kHeight, { -1.0f, -0.7f, -1.6f }, cornerX, cornerY),
                     "SubD backdrop corner projection failed");
        uint32_t farCornerX = 4u, farCornerY = 4u;
        (void)ProjectWorldPoint(cam, kWidth, kHeight, { -1.8f, -1.2f, -1.6f }, farCornerX, farCornerY);

        const uint32_t midX = kWidth / 2u;
        const uint32_t midY = kHeight / 2u;
        const auto& pxCubeCenter = cubeImg[static_cast<size_t>(midY) * kWidth + midX];
        const auto& pxCubeCorner = cubeImg[static_cast<size_t>(cornerY) * kWidth + cornerX];
        const auto& pxParticleCenter = octImg[static_cast<size_t>(midY) * kWidth + midX];
        const auto& pxWallDecal = octImg[static_cast<size_t>(cornerY) * kWidth + cornerX];
        const auto octDiag = renderer.GetDiagnostics().GetFrame();
        const double probePSNR = ComputePSNR(octImg, cubeImg);
        std::cout << "  [SubD] probePSNR=" << probePSNR
                  << " dB cube(C=" << FormatPx(pxCubeCenter) << ", W=" << FormatPx(pxCubeCorner) << ")"
                  << " oct(C=" << FormatPx(pxParticleCenter) << ", W=" << FormatPx(pxWallDecal) << ")"
                  << " decCount=" << octDiag.DecalTelemetry.ActiveDecalCount
                  << " octProbes=" << octDiag.EffectiveRoute.EffectiveProbeStorageMode
                  << " fallbacks=" << octDiag.Fallbacks.size() << "\n";
        M24_RU_CHECK(probePSNR >= 40.0,
                     "SubD Particle* MaterialGraph Cubemap vs Octahedral PSNR < 40.0 dB: " + std::to_string(probePSNR));

        const uint32_t vfxTotalDraws = octDiag.DrawCalls;

        RenderWorld noVfxWorld = world;
        noVfxWorld.VFX.Clear();
        renderer.RenderWorldView(noVfxWorld, cam, &colorTex, &depthTex, octSet, nullptr, vt, true);
        M24_RU_CHECK(renderer.WasLastRenderSuccessful() && device.WaitIdle(), "SubD no-VFX control render failed");
        const auto noVfxDiag = renderer.GetDiagnostics().GetFrame();
        const uint32_t noVfxTotalDraws = noVfxDiag.DrawCalls;
        const auto noVfxImg = ReadbackRGBA8(colorTex, RHIResourceLayout::ShaderResource);
        const auto& pxNoVfxCenter = noVfxImg[static_cast<size_t>(midY) * kWidth + midX];
        const auto& pxNoVfxCorner = noVfxImg[static_cast<size_t>(cornerY) * kWidth + cornerX];
        const auto& pxNoVfxOuter = noVfxImg[static_cast<size_t>(farCornerY) * kWidth + farCornerX];
        const auto& pxOctOuter = octImg[static_cast<size_t>(farCornerY) * kWidth + farCornerX];
        const double vfxDiffPSNR = ComputePSNR(octImg, noVfxImg);
        std::cout << "  [SubD] draws(withVFX=" << vfxTotalDraws << ", noVFX=" << noVfxTotalDraws
                  << ") dec(withVFX=" << octDiag.DecalTelemetry.ActiveDecalCount
                  << ", noVFX=" << noVfxDiag.DecalTelemetry.ActiveDecalCount
                  << ") vfxDiffPSNR=" << vfxDiffPSNR << " dB"
                  << " noVfx(C=" << FormatPx(pxNoVfxCenter) << ", W=" << FormatPx(pxNoVfxCorner)
                  << ", O=" << FormatPx(pxNoVfxOuter) << ") octO=" << FormatPx(pxOctOuter) << "\n";
        M24_RU_CHECK(vfxTotalDraws > noVfxTotalDraws && vfxDiffPSNR < 38.0,
                     "SubD expected Particle* MaterialGraph to draw visible pixels over backdrop");

        // Verify Particle* center pixel reflects green probe (no DBuffer decal!) while wall corner shows decal magenta
        M24_RU_CHECK(pxWallDecal.r > pxWallDecal.g * 1.5f &&
                     pxParticleCenter.g > pxNoVfxCenter.g + 0.10f &&
                     pxParticleCenter.g > pxParticleCenter.r * 1.15f,
                     "SubD expected decal-lit magenta wall outside particle and non-decaled metallic particle over center; wall=" +
                     FormatPx(pxWallDecal) + " octCenter=" + FormatPx(pxParticleCenter) + " noVfxCenter=" + FormatPx(pxNoVfxCenter));

        // Validate M24 pass order contract cleanly
        {
            using P4 = M23GraphContract::M24PassKind;
            std::string orderErr;
            const std::vector<P4> order = {
                P4::PreOpaqueReceiverPrep, P4::DecalTileCull, P4::DecalProject,
                P4::ForwardOpaque, P4::VisibilityResolve, P4::TransparentAndRefraction, P4::PostProcess
            };
            M24_RU_CHECK(M23GraphContract::ValidateM24PassOrder(order, renderer.GetLastEffectiveViewRoute(), orderErr),
                         "SubD ValidateM24PassOrder failed: " + orderErr);
        }

        std::cout << "  PASS SubtestD M20 Particle* Graphs (space4 Cubemap vs Octahedral PSNR=" << probePSNR
                  << " dB) + VFXTranslucentPass No-DBuffer Isolation\n";
        return true;
    }

    bool RunBackend(RHIType backend, std::string_view subtestFilter = {}) {
        const std::filesystem::path assetRoot = std::filesystem::path(KITE_TEST_WORKSPACE_DIR);
        const std::string tempRelPrefix = std::string("m24_route_unif_") + (backend == RHIType::Vulkan ? "vk" : "dx12");
        const std::filesystem::path tempDir = assetRoot / tempRelPrefix;
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        std::filesystem::create_directories(tempDir, ec);
        FileSystem::SetAssetDirectory(assetRoot);

        RHIDeviceDesc devDesc{};
        devDesc.PreferredBackend = backend;
        devDesc.Headless = true;
        devDesc.EnableValidation = true;
        devDesc.EnableNRIValidation = true;
        auto& device = RHIDevice::Get();
        M24_RU_CHECK(device.Init(devDesc), "RHIDevice::Init failed");

        const uint64_t valBefore = GetRHIValidationErrorCount();
        bool ok = true;
        const bool runAll = subtestFilter.empty();
        {
            RHISceneRenderer renderer;
            ok = renderer.Init(device);
            if (ok && (runAll || subtestFilter == "A")) ok = RunSubtestA_AutoVisibilityAndDiagnostics(device, renderer, tempDir, tempRelPrefix);
            if (ok && (runAll || subtestFilter == "B")) ok = RunSubtestB_HybridSSSAndVisibility(device, renderer, tempDir, tempRelPrefix);
            if (ok && (runAll || subtestFilter == "C")) ok = RunSubtestC_AllMaterialGraphFamiliesAndRefraction(device, renderer, tempDir, tempRelPrefix);
            if (ok && (runAll || subtestFilter == "D")) ok = RunSubtestD_ParticleGraphsAndOctahedralProbes(device, renderer, tempDir, tempRelPrefix);
            renderer.Shutdown();
        }
        if (ok && runAll) {
            ok = RunRenderServiceRouteCheck(device);
        }
        RHIBindlessRegistry::Get().Shutdown();
        const uint64_t valAfter = GetRHIValidationErrorCount();
        device.Shutdown();

        std::filesystem::remove_all(tempDir, ec);

        M24_RU_CHECK(valAfter == valBefore,
                     "Expected 0 new RHI validation errors, saw " + std::to_string(valAfter - valBefore));
        M24_RU_CHECK(ok, "M24RouteUnificationTests failed");
        std::cout << "PASS M24RouteUnification (" << (backend == RHIType::Vulkan ? "vulkan" : "dx12") << ")\n";
        return true;
    }
} // namespace

int main(int argc, char** argv) {
    const std::string mode = (argc > 1) ? argv[1] : "cpu";
    const std::string filter = (argc > 2) ? argv[2] : "";
    try {
        if (mode == "cpu") {
            return RunCPUTests() ? 0 : 1;
        }
        if (mode == "dx12") {
            return RunBackend(RHIType::Direct3D12, filter) ? 0 : 1;
        }
        if (mode == "vulkan") {
            return RunBackend(RHIType::Vulkan, filter) ? 0 : 1;
        }
        std::cerr << "Unknown mode: " << mode << "\n";
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "Exception: " << e.what() << "\n";
        return 1;
    }
}
