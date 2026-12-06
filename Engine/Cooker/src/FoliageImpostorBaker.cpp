#include <Kite/FoliageImpostorBaker.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/ImageSource.hpp>
#include <Kite/Material.hpp>
#include <Kite/MaterialCache.hpp>
#include <Kite/Path.hpp>
#include <Kite/RHI/RHIBarrier.hpp>
#include <Kite/RHI/RHIBuffer.hpp>
#include <Kite/RHI/RHICommandBuffer.hpp>
#include <Kite/RHI/RHIDescriptorPool.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHISampler.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace Kite {
namespace {

struct RasterMesh {
    std::vector<glm::vec3> Positions;
    std::vector<glm::vec3> Normals;
    std::vector<glm::vec2> UVs;
    std::vector<glm::vec4> Colors;
    std::vector<uint32_t> Indices;
    bool HasUVs = false;
};

struct LoadedTextures {
    std::vector<uint8_t> AlbedoRGBA;
    uint32_t AlbedoWidth = 0u;
    uint32_t AlbedoHeight = 0u;
    std::vector<uint8_t> NormalRGBA;
    uint32_t NormalWidth = 0u;
    uint32_t NormalHeight = 0u;
    float AlphaCutoff = 0.5f;
    glm::vec4 AlbedoTint{ 1.0f };
};

void AppendProceduralTreeProxy(const std::array<float, 3>& baseColor, RasterMesh& out) {
    auto pushTri = [&](glm::vec3 p0, glm::vec3 p1, glm::vec3 p2, glm::vec4 col) {
        const glm::vec3 n = glm::cross(p1 - p0, p2 - p0);
        const float l = glm::length(n);
        const glm::vec3 nrm = (l > 1e-6f) ? (n / l) : glm::vec3(0.0f, 1.0f, 0.0f);
        const uint32_t baseIdx = static_cast<uint32_t>(out.Positions.size());
        out.Positions.push_back(p0);
        out.Positions.push_back(p1);
        out.Positions.push_back(p2);
        out.Normals.push_back(nrm);
        out.Normals.push_back(nrm);
        out.Normals.push_back(nrm);
        out.UVs.push_back({ 0.0f, 0.0f });
        out.UVs.push_back({ 1.0f, 0.0f });
        out.UVs.push_back({ 0.5f, 1.0f });
        out.Colors.push_back(col);
        out.Colors.push_back(col);
        out.Colors.push_back(col);
        out.Indices.push_back(baseIdx);
        out.Indices.push_back(baseIdx + 1u);
        out.Indices.push_back(baseIdx + 2u);
    };

    const glm::vec4 bark(0.32f, 0.22f, 0.14f, 1.0f);
    constexpr int kTrunkSides = 8;
    const float trunkR = 0.22f;
    for (int i = 0; i < kTrunkSides; ++i) {
        const float a0 = (static_cast<float>(i) / kTrunkSides) * 6.2831853f;
        const float a1 = (static_cast<float>((i + 1) % kTrunkSides) / kTrunkSides) * 6.2831853f;
        const glm::vec3 b0(std::cos(a0) * trunkR, 0.0f, std::sin(a0) * trunkR);
        const glm::vec3 b1(std::cos(a1) * trunkR, 0.0f, std::sin(a1) * trunkR);
        const glm::vec3 t0(std::cos(a0) * trunkR * 0.7f, 1.8f, std::sin(a0) * trunkR * 0.7f);
        const glm::vec3 t1(std::cos(a1) * trunkR * 0.7f, 1.8f, std::sin(a1) * trunkR * 0.7f);
        pushTri(b0, t0, t1, bark);
        pushTri(b0, t1, b1, bark);
    }

    const glm::vec4 leaf(baseColor[0], baseColor[1], baseColor[2], 1.0f);
    for (int tier = 0; tier < 2; ++tier) {
        const float yBase = (tier == 0) ? 1.2f : 2.1f;
        const float yApex = (tier == 0) ? 3.2f : 4.2f;
        const float rad = (tier == 0) ? 1.45f : 1.05f;
        constexpr int kSegs = 12;
        const glm::vec3 apex(0.0f, yApex, 0.0f);
        const glm::vec3 center(0.0f, yBase, 0.0f);
        for (int i = 0; i < kSegs; ++i) {
            const float a0 = (static_cast<float>(i) / kSegs) * 6.2831853f;
            const float a1 = (static_cast<float>((i + 1) % kSegs) / kSegs) * 6.2831853f;
            const glm::vec3 r0(std::cos(a0) * rad, yBase, std::sin(a0) * rad);
            const glm::vec3 r1(std::cos(a1) * rad, yBase, std::sin(a1) * rad);
            pushTri(r0, apex, r1, leaf);
            pushTri(r1, center, r0, leaf);
        }
    }
}

bool TryLoadMeshFromDisk(const std::filesystem::path& meshPath,
                         const std::array<float, 3>& baseColor,
                         RasterMesh& out) {
    if (meshPath.empty() || !FileSystem::Exists(meshPath)) {
        return false;
    }
    KiteMeshSource src{};
    bool loaded = AssetSerializer::LoadFromKiteText(meshPath, src);
    if (!loaded) {
        loaded = AssetSerializer::LoadFromKiteBinary(meshPath, src);
    }
    if (loaded && !src.Vertices.empty() && !src.Indices.empty()) {
        const size_t n = src.Vertices.size();
        out.Positions = std::move(src.Vertices);
        out.Normals.assign(n, glm::vec3(0.0f, 1.0f, 0.0f));
        for (size_t i = 0; i < std::min(n, src.Normals.size()); ++i) {
            out.Normals[i] = src.Normals[i];
        }
        out.UVs.assign(n, glm::vec2(0.0f));
        if (src.UVs.size() >= n) {
            out.UVs = std::move(src.UVs);
            out.HasUVs = true;
        }
        out.Colors.assign(n, glm::vec4(baseColor[0], baseColor[1], baseColor[2], 1.0f));
        out.Indices = std::move(src.Indices);
        return true;
    }
    const KiteLoadedPackage pkg = AssetSerializer::LoadPackage(meshPath);
    if (!pkg.Success || pkg.Parts.empty()) {
        return false;
    }
    for (const auto& part : pkg.Parts) {
        const auto& p = part.LoadedMesh.SourceData;
        if (p.Vertices.empty() || p.Indices.empty()) continue;
        const uint32_t baseV = static_cast<uint32_t>(out.Positions.size());
        const size_t n = p.Vertices.size();
        const glm::mat3 rotMat = glm::mat3_cast(part.LocalRotation);
        for (size_t i = 0; i < n; ++i) {
            out.Positions.push_back(part.LocalTranslation + part.LocalRotation * (p.Vertices[i] * part.LocalScale));
            const glm::vec3 rawN = (i < p.Normals.size()) ? p.Normals[i] : glm::vec3(0.0f, 1.0f, 0.0f);
            const glm::vec3 trN = rotMat * rawN;
            const float nl = glm::length(trN);
            out.Normals.push_back(nl > 1e-6f ? (trN / nl) : glm::vec3(0.0f, 1.0f, 0.0f));
            out.UVs.push_back((i < p.UVs.size()) ? p.UVs[i] : glm::vec2(0.0f));
            if (i < p.UVs.size()) out.HasUVs = true;
            out.Colors.push_back(glm::vec4(baseColor[0], baseColor[1], baseColor[2], 1.0f));
        }
        for (uint32_t idx : p.Indices) {
            out.Indices.push_back(baseV + idx);
        }
    }
    return !out.Positions.empty() && !out.Indices.empty();
}

RasterMesh BuildRasterMesh(const FoliageImpostorBakeRequest& req) {
    RasterMesh mesh;
    const size_t vertCount = req.VerticesXYZ.size() / 3u;
    if (vertCount >= 3u && req.Indices.size() >= 3u) {
        mesh.Positions.resize(vertCount);
        mesh.Normals.assign(vertCount, glm::vec3(0.0f, 1.0f, 0.0f));
        mesh.UVs.assign(vertCount, glm::vec2(0.0f));
        mesh.HasUVs = req.UVs.size() >= vertCount * 2u;
        mesh.Colors.assign(vertCount, glm::vec4(req.BaseColorRGB[0], req.BaseColorRGB[1], req.BaseColorRGB[2], 1.0f));
        for (size_t i = 0; i < vertCount; ++i) {
            mesh.Positions[i] = glm::vec3(req.VerticesXYZ[i * 3u], req.VerticesXYZ[i * 3u + 1u], req.VerticesXYZ[i * 3u + 2u]);
            if (req.NormalsXYZ.size() >= (i + 1u) * 3u) {
                const glm::vec3 n(req.NormalsXYZ[i * 3u], req.NormalsXYZ[i * 3u + 1u], req.NormalsXYZ[i * 3u + 2u]);
                const float l = glm::length(n);
                mesh.Normals[i] = (l > 1e-6f) ? (n / l) : glm::vec3(0.0f, 1.0f, 0.0f);
            }
            if (mesh.HasUVs) {
                mesh.UVs[i] = glm::vec2(req.UVs[i * 2u], req.UVs[i * 2u + 1u]);
            }
            if (req.ColorsRGBA.size() >= (i + 1u) * 4u) {
                mesh.Colors[i] = glm::vec4(
                    req.ColorsRGBA[i * 4u], req.ColorsRGBA[i * 4u + 1u],
                    req.ColorsRGBA[i * 4u + 2u], req.ColorsRGBA[i * 4u + 3u]);
            }
        }
        mesh.Indices = req.Indices;
        return mesh;
    }

    if (!req.MeshPath.empty()) {
        const std::filesystem::path resolved = FileSystem::ResolveAssetPath(PathFromUtf8(req.MeshPath));
        const std::filesystem::path candidate = (!resolved.empty() && FileSystem::Exists(resolved))
            ? resolved
            : PathFromUtf8(req.MeshPath);
        if (TryLoadMeshFromDisk(candidate, req.BaseColorRGB, mesh)) {
            return mesh;
        }
    }

    AppendProceduralTreeProxy(req.BaseColorRGB, mesh);
    return mesh;
}

LoadedTextures ResolveBakeTextures(const FoliageImpostorBakeRequest& req) {
    LoadedTextures out{};
    out.AlphaCutoff = std::clamp(req.AlphaCutoff, 0.0f, 0.99f);

    if (!req.AlbedoTextureRGBA.empty() &&
        req.AlbedoTextureWidth > 0u &&
        req.AlbedoTextureHeight > 0u &&
        req.AlbedoTextureRGBA.size() >= static_cast<size_t>(req.AlbedoTextureWidth) * req.AlbedoTextureHeight * 4u) {
        out.AlbedoRGBA = req.AlbedoTextureRGBA;
        out.AlbedoWidth = req.AlbedoTextureWidth;
        out.AlbedoHeight = req.AlbedoTextureHeight;
    }
    if (!req.NormalTextureRGBA.empty() &&
        req.NormalTextureWidth > 0u &&
        req.NormalTextureHeight > 0u &&
        req.NormalTextureRGBA.size() >= static_cast<size_t>(req.NormalTextureWidth) * req.NormalTextureHeight * 4u) {
        out.NormalRGBA = req.NormalTextureRGBA;
        out.NormalWidth = req.NormalTextureWidth;
        out.NormalHeight = req.NormalTextureHeight;
    }

    if (out.AlbedoRGBA.empty() && !req.MaterialPath.empty()) {
        const std::filesystem::path resolvedMat = FileSystem::ResolveAssetPath(PathFromUtf8(req.MaterialPath));
        const std::filesystem::path matDisk = (!resolvedMat.empty() && FileSystem::Exists(resolvedMat))
            ? resolvedMat
            : PathFromUtf8(req.MaterialPath);
        if (!matDisk.empty() && FileSystem::Exists(matDisk)) {
            if (auto mat = MaterialCache::GetMaterial(matDisk)) {
                out.AlbedoTint = mat->GetAlbedoColor();
                out.AlphaCutoff = std::clamp(mat->GetAlphaCutoff(), 0.0f, 0.99f);
                if (!mat->GetAlbedoPath().empty()) {
                    const std::filesystem::path albPath = FileSystem::ResolveAssetPath(PathFromUtf8(mat->GetAlbedoPath()));
                    if (!albPath.empty() && FileSystem::Exists(albPath)) {
                        ImageDecodeOptions opt{};
                        opt.SRGB = false;
                        opt.GenerateMips = false;
                        ImageSourceData src = LoadImageSource(albPath, opt);
                        if (src.Image && !src.Image->Mips.empty() && src.Image->BytesPerPixel() == 4u) {
                            out.AlbedoWidth = src.Image->Mips[0].Width;
                            out.AlbedoHeight = src.Image->Mips[0].Height;
                            out.AlbedoRGBA = src.Image->Mips[0].Pixels;
                        }
                    }
                }
                if (out.NormalRGBA.empty() && !mat->GetNormalPath().empty()) {
                    const std::filesystem::path nrmPath = FileSystem::ResolveAssetPath(PathFromUtf8(mat->GetNormalPath()));
                    if (!nrmPath.empty() && FileSystem::Exists(nrmPath)) {
                        ImageDecodeOptions opt{};
                        opt.SRGB = false;
                        opt.GenerateMips = false;
                        ImageSourceData src = LoadImageSource(nrmPath, opt);
                        if (src.Image && !src.Image->Mips.empty() && src.Image->BytesPerPixel() == 4u) {
                            out.NormalWidth = src.Image->Mips[0].Width;
                            out.NormalHeight = src.Image->Mips[0].Height;
                            out.NormalRGBA = src.Image->Mips[0].Pixels;
                        }
                    }
                }
            }
        }
    }
    return out;
}

glm::vec4 SampleRGBABilinear(const std::vector<uint8_t>& rgba,
                             uint32_t w,
                             uint32_t h,
                             const glm::vec2& uv) noexcept {
    if (rgba.empty() || w == 0u || h == 0u) return glm::vec4(1.0f);
    const float fu = uv.x - std::floor(uv.x);
    const float fv = uv.y - std::floor(uv.y);
    const float fx = std::clamp(fu * static_cast<float>(w) - 0.5f, 0.0f, static_cast<float>(w - 1u));
    const float fy = std::clamp(fv * static_cast<float>(h) - 0.5f, 0.0f, static_cast<float>(h - 1u));
    const uint32_t x0 = static_cast<uint32_t>(std::floor(fx));
    const uint32_t y0 = static_cast<uint32_t>(std::floor(fy));
    const uint32_t x1 = std::min(x0 + 1u, w - 1u);
    const uint32_t y1 = std::min(y0 + 1u, h - 1u);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    auto load = [&](uint32_t x, uint32_t y) -> glm::vec4 {
        const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
        return glm::vec4(rgba[idx], rgba[idx + 1u], rgba[idx + 2u], rgba[idx + 3u]) * (1.0f / 255.0f);
    };
    const glm::vec4 c00 = load(x0, y0);
    const glm::vec4 c10 = load(x1, y0);
    const glm::vec4 c01 = load(x0, y1);
    const glm::vec4 c11 = load(x1, y1);
    return glm::mix(glm::mix(c00, c10, tx), glm::mix(c01, c11, tx), ty);
}

uint8_t FloatToByte01(float v) noexcept {
    return static_cast<uint8_t>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0l, 255l));
}

std::vector<uint8_t> EncodeUncompressedTgaRGBA(uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba) {
    std::vector<uint8_t> out(18u + static_cast<size_t>(width) * height * 4u, 0u);
    out[2] = 2u;
    out[12] = static_cast<uint8_t>(width & 0xFFu);
    out[13] = static_cast<uint8_t>((width >> 8u) & 0xFFu);
    out[14] = static_cast<uint8_t>(height & 0xFFu);
    out[15] = static_cast<uint8_t>((height >> 8u) & 0xFFu);
    out[16] = 32u;
    out[17] = 0x28u;
    const size_t pixelCount = static_cast<size_t>(width) * height;
    for (size_t i = 0; i < pixelCount; ++i) {
        out[18u + i * 4u + 0u] = rgba[i * 4u + 2u];
        out[18u + i * 4u + 1u] = rgba[i * 4u + 1u];
        out[18u + i * 4u + 2u] = rgba[i * 4u + 0u];
        out[18u + i * 4u + 3u] = rgba[i * 4u + 3u];
    }
    return out;
}

bool WriteBytesFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes, std::string& outErr) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        outErr = "IMPOSTOR_IO: failed to open '" + path.string() + "' for writing";
        return false;
    }
    if (!bytes.empty()) {
        ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    if (!ofs.good()) {
        outErr = "IMPOSTOR_IO: failed while writing '" + path.string() + "'";
        return false;
    }
    return true;
}

bool CookImpostorAtlases(const FoliageImpostorBakeRequest& request,
                         uint32_t atlasW,
                         uint32_t atlasH,
                         const std::vector<uint8_t>& albedoRGBA,
                         const std::vector<uint8_t>& normalRGBA,
                         const std::vector<uint8_t>& depthRGBA,
                         FoliageImpostorBakeResult& result) {
    auto cookAtlas = [&](const std::vector<uint8_t>& rgba,
                         const char* usage,
                         const char* compression,
                         const char* suffix,
                         std::vector<uint8_t>& outBytes) -> bool {
        const std::vector<uint8_t> tga = EncodeUncompressedTgaRGBA(atlasW, atlasH, rgba);
        TextureCookRequest treq{};
        treq.AuthoredRef = "impostors/" + request.SpeciesId + suffix;
        treq.UsageTag = usage;
        treq.CompressionHint = compression;
        treq.GenerateMips = true;
        treq.AlphaWeightedMips = true;
        treq.HighQualityBC7 = request.HighQualityBC7;
        treq.Profile = request.Profile;
        treq.SourceUUID = request.SourceUUID;
        const TextureCookResult cres = TextureCooker::CookImageBytes(tga, treq);
        if (!cres.Success || cres.KiteTexBytes.empty()) {
            result.ErrorMessage = cres.ErrorMessage.empty()
                ? ("FoliageImpostorBaker: failed to cook " + treq.AuthoredRef)
                : cres.ErrorMessage;
            return false;
        }
        outBytes = cres.KiteTexBytes;
        return true;
    };

    return cookAtlas(albedoRGBA, "Color_sRGB", "BC7", "_albedo.kitetex", result.AlbedoKiteTex) &&
           cookAtlas(normalRGBA, "NormalMap", "BC5", "_normal.kitetex", result.NormalKiteTex) &&
           cookAtlas(depthRGBA, "Data_Linear", "BC7", "_depth.kitetex", result.DepthKiteTex);
}

struct alignas(16) GPUImpostorBakeVertex {
    glm::vec4 PosU{ 0.0f };    // xyz = pos, w = u
    glm::vec4 NrmV{ 0.0f };    // xyz = normal, w = v
    glm::vec4 Color{ 1.0f };   // rgba
};
static_assert(sizeof(GPUImpostorBakeVertex) == 48);

struct alignas(16) GPUImpostorBakePush {
    glm::mat4 ViewProj{ 1.0f };
    glm::vec4 ViewDirAndCutoff{ 0.0f, 1.0f, 0.0f, 0.5f };
    glm::vec4 CenterAndInvDiam{ 0.0f, 0.0f, 0.0f, 0.5f };
    glm::vec4 TintAndUseTex{ 1.0f, 1.0f, 1.0f, 0.0f };
};
static_assert(sizeof(GPUImpostorBakePush) == 112);

const char* kImpostorCaptureHLSL = R"(
#if defined(__spirv__)
struct BakePush_t {
    float4x4 ViewProj;
    float4 ViewDirAndCutoff;
    float4 CenterAndInvDiam;
    float4 TintAndUseTex;
};
[[vk::push_constant]] BakePush_t BakePush;
#define u_ViewProj         (BakePush.ViewProj)
#define u_ViewDirAndCutoff (BakePush.ViewDirAndCutoff)
#define u_CenterAndInvDiam (BakePush.CenterAndInvDiam)
#define u_TintAndUseTex    (BakePush.TintAndUseTex)
#else
cbuffer BakePush : register(b0, space0) {
    float4x4 u_ViewProj;
    float4 u_ViewDirAndCutoff;
    float4 u_CenterAndInvDiam;
    float4 u_TintAndUseTex;
};
#endif

struct BakeVertex {
    float4 PosU;
    float4 NrmV;
    float4 Color;
};

Texture2D<float4>            g_AlbedoTex : register(t0, space1);
StructuredBuffer<BakeVertex> g_Verts     : register(t1, space1);
StructuredBuffer<uint>       g_Indices   : register(t2, space1);
SamplerState                 g_LinearSmp : register(s3, space1);

struct PSIn {
    float4 Pos      : SV_Position;
    float3 WorldPos : TEXCOORD0;
    float3 Normal   : TEXCOORD1;
    float2 UV       : TEXCOORD2;
    float4 Color    : COLOR0;
};

struct PSOut {
    float4 Albedo : SV_Target0;
    float4 Normal : SV_Target1;
    float4 Depth  : SV_Target2;
};

PSIn VSMain(uint vid : SV_VertexID) {
    const uint idx = g_Indices[vid];
    const BakeVertex v = g_Verts[idx];
    PSIn o;
    o.Pos = mul(u_ViewProj, float4(v.PosU.xyz, 1.0));
    o.WorldPos = v.PosU.xyz;
    o.Normal = v.NrmV.xyz;
    o.UV = float2(v.PosU.w, v.NrmV.w);
    o.Color = v.Color;
    return o;
}

PSOut PSMain(PSIn i) {
    float4 texSample = (u_TintAndUseTex.w > 0.5)
        ? g_AlbedoTex.Sample(g_LinearSmp, i.UV)
        : float4(1.0, 1.0, 1.0, 1.0);
    const float4 col = float4(i.Color.rgb * texSample.rgb * u_TintAndUseTex.rgb,
                              i.Color.a * texSample.a);
    if (col.a < u_ViewDirAndCutoff.w) {
        discard;
    }
    const float nLen = length(i.Normal);
    const float3 n = (nLen > 1e-5) ? (i.Normal / nLen) : normalize(u_ViewDirAndCutoff.xyz);
    const float relDepth = dot(i.WorldPos - u_CenterAndInvDiam.xyz, u_ViewDirAndCutoff.xyz);
    const float depth01 = saturate(0.5 - relDepth * u_CenterAndInvDiam.w);
    PSOut o;
    o.Albedo = float4(saturate(col.rgb), 1.0);
    o.Normal = float4(n * 0.5 + 0.5, 1.0);
    o.Depth = float4(depth01, depth01, depth01, 1.0);
    return o;
}
)";

bool ReadbackTextureRGBA8(RHI::RHIDevice& device,
                          const RHI::RHITexture& tex,
                          uint32_t width,
                          uint32_t height,
                          std::vector<uint8_t>& outRGBA) {
    const uint64_t rawRowPitch = static_cast<uint64_t>(width) * 4ull;
    const uint64_t rowPitch = (rawRowPitch + 255ull) & ~255ull;
    const uint64_t bytes = rowPitch * height;

    RHI::RHIBuffer rb;
    RHI::RHIBufferDesc bd{};
    bd.Size = bytes;
    bd.Usage = RHI::RHIBufferUsage::None;
    bd.MemoryLocation = RHI::RHIMemoryLocation::HostReadback;
    bd.DebugName = "ImpostorBakeReadback";
    if (!rb.Init(bd)) return false;

    RHI::RHICommandBuffer cmd;
    if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
    cmd.KeepAlive(tex.AcquireLease());
    cmd.KeepAlive(rb.AcquireLease());
    cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::ColorAttachment, RHI::RHIResourceLayout::CopySource);
    nri::TextureDataLayoutDesc dl{};
    dl.rowPitch = static_cast<uint32_t>(rowPitch);
    dl.slicePitch = static_cast<uint32_t>(bytes);
    nri::TextureRegionDesc region{};
    region.width = static_cast<nri::Dim_t>(width);
    region.height = static_cast<nri::Dim_t>(height);
    region.depth = 1u;
    cmd.ReadbackTextureToBuffer(*rb.GetNative(), dl, *tex.GetNative(), region);
    cmd.TransitionTexture(tex.GetNative(), RHI::RHIResourceLayout::CopySource, RHI::RHIResourceLayout::ShaderResource);
    if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;

    const void* mapped = rb.Map();
    if (!mapped) return false;
    outRGBA.resize(static_cast<size_t>(width) * height * 4u);
    const auto* src = static_cast<const uint8_t*>(mapped);
    for (uint32_t y = 0u; y < height; ++y) {
        std::memcpy(
            outRGBA.data() + static_cast<size_t>(y) * width * 4u,
            src + static_cast<size_t>(y) * rowPitch,
            static_cast<size_t>(width) * 4u);
    }
    rb.Unmap();
    return true;
}

} // namespace

glm::vec3 FoliageImpostorBaker::OctahedralHemiDecode(float u, float v) noexcept {
    const float sx = u * 2.0f - 1.0f;
    const float sz = v * 2.0f - 1.0f;
    const float tx = 0.5f * (sx + sz);
    const float tz = 0.5f * (sx - sz);
    const float y = std::max(0.0f, 1.0f - std::abs(tx) - std::abs(tz));
    glm::vec3 dir(tx, y, tz);
    const float len = glm::length(dir);
    return (len > 1e-6f) ? (dir / len) : glm::vec3(0.0f, 1.0f, 0.0f);
}

FoliageImpostorBakeResult FoliageImpostorBaker::BakeToMemory(const FoliageImpostorBakeRequest& request) {
    FoliageImpostorBakeResult result;
    const uint32_t grid = std::clamp(request.GridSize, 2u, 16u);
    const uint32_t tile = std::clamp(request.TileResolution, 16u, 256u);
    const uint32_t atlasW = grid * tile;
    const uint32_t atlasH = grid * tile;
    result.GridSize = grid;
    result.AtlasWidth = atlasW;
    result.AtlasHeight = atlasH;

    const RasterMesh mesh = BuildRasterMesh(request);
    const LoadedTextures textures = ResolveBakeTextures(request);
    const bool hasAlbedoTex = !textures.AlbedoRGBA.empty() && textures.AlbedoWidth > 0u && textures.AlbedoHeight > 0u;

    glm::vec3 bMin(std::numeric_limits<float>::max());
    glm::vec3 bMax(std::numeric_limits<float>::lowest());
    for (const auto& p : mesh.Positions) {
        bMin = glm::min(bMin, p);
        bMax = glm::max(bMax, p);
    }
    const glm::vec3 center = 0.5f * (bMin + bMax);
    const float radius = std::max(0.25f, 0.5f * glm::length(bMax - bMin));

    const size_t pixelCount = static_cast<size_t>(atlasW) * atlasH;
    std::vector<uint8_t> albedoRGBA(pixelCount * 4u, 0u);
    std::vector<uint8_t> normalRGBA(pixelCount * 4u, 0u);
    std::vector<uint8_t> depthRGBA(pixelCount * 4u, 0u);
    for (size_t i = 0; i < pixelCount; ++i) {
        normalRGBA[i * 4u + 0u] = 128u;
        normalRGBA[i * 4u + 1u] = 128u;
        normalRGBA[i * 4u + 2u] = 255u;
        normalRGBA[i * 4u + 3u] = 0u;
    }

    std::vector<float> zBuffer(static_cast<size_t>(tile) * tile, std::numeric_limits<float>::infinity());
    const float denomGrid = static_cast<float>(std::max(1u, grid - 1u));

    for (uint32_t ty = 0u; ty < grid; ++ty) {
        for (uint32_t tx = 0u; tx < grid; ++tx) {
            const float u = static_cast<float>(tx) / denomGrid;
            const float v = static_cast<float>(ty) / denomGrid;
            const glm::vec3 viewDir = OctahedralHemiDecode(u, v);
            const glm::vec3 refUp = (std::abs(viewDir.y) > 0.96f) ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
            const glm::vec3 right = glm::normalize(glm::cross(refUp, viewDir));
            const glm::vec3 camUp = glm::normalize(glm::cross(viewDir, right));

            std::fill(zBuffer.begin(), zBuffer.end(), std::numeric_limits<float>::infinity());

            const size_t triCount = mesh.Indices.size() / 3u;
            for (size_t ti = 0; ti < triCount; ++ti) {
                const uint32_t i0 = mesh.Indices[ti * 3u + 0u];
                const uint32_t i1 = mesh.Indices[ti * 3u + 1u];
                const uint32_t i2 = mesh.Indices[ti * 3u + 2u];
                if (i0 >= mesh.Positions.size() || i1 >= mesh.Positions.size() || i2 >= mesh.Positions.size()) continue;

                auto toScreen = [&](const glm::vec3& wp, float& outDepth01) -> glm::vec2 {
                    const glm::vec3 rel = wp - center;
                    const float xOrtho = glm::dot(rel, right) / radius;
                    const float yOrtho = glm::dot(rel, camUp) / radius;
                    const float zDepth = radius - glm::dot(rel, viewDir);
                    outDepth01 = std::clamp(zDepth / (2.0f * radius), 0.0f, 1.0f);
                    const float px = (xOrtho * 0.5f + 0.5f) * static_cast<float>(tile - 1u);
                    const float py = (0.5f - yOrtho * 0.5f) * static_cast<float>(tile - 1u);
                    return glm::vec2(px, py);
                };

                float d0 = 0.0f, d1 = 0.0f, d2 = 0.0f;
                const glm::vec2 s0 = toScreen(mesh.Positions[i0], d0);
                const glm::vec2 s1 = toScreen(mesh.Positions[i1], d1);
                const glm::vec2 s2 = toScreen(mesh.Positions[i2], d2);

                const float area = (s1.x - s0.x) * (s2.y - s0.y) - (s1.y - s0.y) * (s2.x - s0.x);
                if (std::abs(area) < 1e-6f) continue;

                const int32_t minX = std::max(0, static_cast<int32_t>(std::floor(std::min({ s0.x, s1.x, s2.x }))));
                const int32_t maxX = std::min(static_cast<int32_t>(tile) - 1, static_cast<int32_t>(std::ceil(std::max({ s0.x, s1.x, s2.x }))));
                const int32_t minY = std::max(0, static_cast<int32_t>(std::floor(std::min({ s0.y, s1.y, s2.y }))));
                const int32_t maxY = std::min(static_cast<int32_t>(tile) - 1, static_cast<int32_t>(std::ceil(std::max({ s0.y, s1.y, s2.y }))));

                for (int32_t py = minY; py <= maxY; ++py) {
                    for (int32_t px = minX; px <= maxX; ++px) {
                        const glm::vec2 p(static_cast<float>(px) + 0.5f, static_cast<float>(py) + 0.5f);
                        const float w0 = ((s2.x - s1.x) * (p.y - s1.y) - (s2.y - s1.y) * (p.x - s1.x)) / area;
                        const float w1 = ((s0.x - s2.x) * (p.y - s2.y) - (s0.y - s2.y) * (p.x - s2.x)) / area;
                        const float w2 = ((s1.x - s0.x) * (p.y - s0.y) - (s1.y - s0.y) * (p.x - s0.x)) / area;
                        if (w0 < -1e-3f || w1 < -1e-3f || w2 < -1e-3f) continue;

                        glm::vec4 col = w0 * mesh.Colors[i0] + w1 * mesh.Colors[i1] + w2 * mesh.Colors[i2];
                        if (hasAlbedoTex) {
                            const glm::vec2 uv = w0 * mesh.UVs[i0] + w1 * mesh.UVs[i1] + w2 * mesh.UVs[i2];
                            const glm::vec4 texCol = SampleRGBABilinear(textures.AlbedoRGBA, textures.AlbedoWidth, textures.AlbedoHeight, uv);
                            col *= texCol * textures.AlbedoTint;
                            if (col.a < textures.AlphaCutoff) {
                                continue;
                            }
                        } else if (col.a < textures.AlphaCutoff) {
                            continue;
                        }

                        const float depth = w0 * d0 + w1 * d1 + w2 * d2;
                        const size_t localIdx = static_cast<size_t>(py) * tile + static_cast<size_t>(px);
                        if (depth >= zBuffer[localIdx]) continue;
                        zBuffer[localIdx] = depth;

                        glm::vec3 n = w0 * mesh.Normals[i0] + w1 * mesh.Normals[i1] + w2 * mesh.Normals[i2];
                        const float nl = glm::length(n);
                        n = (nl > 1e-6f) ? (n / nl) : viewDir;

                        const size_t gx = static_cast<size_t>(tx) * tile + static_cast<size_t>(px);
                        const size_t gy = static_cast<size_t>(ty) * tile + static_cast<size_t>(py);
                        const size_t globalIdx = (gy * atlasW + gx) * 4u;

                        albedoRGBA[globalIdx + 0u] = FloatToByte01(col.r);
                        albedoRGBA[globalIdx + 1u] = FloatToByte01(col.g);
                        albedoRGBA[globalIdx + 2u] = FloatToByte01(col.b);
                        albedoRGBA[globalIdx + 3u] = 255u;

                        normalRGBA[globalIdx + 0u] = FloatToByte01(n.x * 0.5f + 0.5f);
                        normalRGBA[globalIdx + 1u] = FloatToByte01(n.y * 0.5f + 0.5f);
                        normalRGBA[globalIdx + 2u] = FloatToByte01(n.z * 0.5f + 0.5f);
                        normalRGBA[globalIdx + 3u] = 255u;

                        const uint8_t dByte = FloatToByte01(depth);
                        depthRGBA[globalIdx + 0u] = dByte;
                        depthRGBA[globalIdx + 1u] = dByte;
                        depthRGBA[globalIdx + 2u] = dByte;
                        depthRGBA[globalIdx + 3u] = 255u;
                    }
                }
            }
        }
    }

    if (!CookImpostorAtlases(request, atlasW, atlasH, albedoRGBA, normalRGBA, depthRGBA, result)) {
        return result;
    }

    result.Success = true;
    return result;
}

FoliageImpostorBakeResult FoliageImpostorBaker::BakeToMemoryGPU(const FoliageImpostorBakeRequest& request) {
    auto& device = RHI::RHIDevice::Get();
    if (!device.IsNativeReady() || !device.CanCreateResources()) {
        return BakeToMemory(request);
    }

    FoliageImpostorBakeResult result;
    const uint32_t grid = std::clamp(request.GridSize, 2u, 16u);
    const uint32_t tile = std::clamp(request.TileResolution, 16u, 256u);
    const uint32_t atlasW = grid * tile;
    const uint32_t atlasH = grid * tile;
    result.GridSize = grid;
    result.AtlasWidth = atlasW;
    result.AtlasHeight = atlasH;

    const RasterMesh mesh = BuildRasterMesh(request);
    const LoadedTextures textures = ResolveBakeTextures(request);
    const bool hasAlbedoTex = !textures.AlbedoRGBA.empty() && textures.AlbedoWidth > 0u && textures.AlbedoHeight > 0u;
    if (mesh.Positions.empty() || mesh.Indices.empty()) {
        return BakeToMemory(request);
    }

    glm::vec3 bMin(std::numeric_limits<float>::max());
    glm::vec3 bMax(std::numeric_limits<float>::lowest());
    for (const auto& p : mesh.Positions) {
        bMin = glm::min(bMin, p);
        bMax = glm::max(bMax, p);
    }
    const glm::vec3 center = 0.5f * (bMin + bMax);
    const float radius = std::max(0.25f, 0.5f * glm::length(bMax - bMin));

    std::vector<GPUImpostorBakeVertex> gpuVerts(mesh.Positions.size());
    for (size_t i = 0; i < mesh.Positions.size(); ++i) {
        const glm::vec2 uv = (i < mesh.UVs.size()) ? mesh.UVs[i] : glm::vec2(0.0f);
        gpuVerts[i].PosU = glm::vec4(mesh.Positions[i], uv.x);
        gpuVerts[i].NrmV = glm::vec4(mesh.Normals[i], uv.y);
        gpuVerts[i].Color = mesh.Colors[i];
    }

    RHI::RHIBuffer vertBuf, idxBuf;
    if (!vertBuf.Init(RHI::RHIBufferDesc::Structured(
            static_cast<uint32_t>(gpuVerts.size()), sizeof(GPUImpostorBakeVertex), false,
            RHI::RHIMemoryLocation::HostUpload, "ImpostorBakeVerts"), gpuVerts.data()) ||
        !idxBuf.Init(RHI::RHIBufferDesc::Structured(
            static_cast<uint32_t>(mesh.Indices.size()), sizeof(uint32_t), false,
            RHI::RHIMemoryLocation::HostUpload, "ImpostorBakeIndices"), mesh.Indices.data())) {
        return BakeToMemory(request);
    }

    RHI::RHITexture albedoTex;
    {
        const uint32_t texW = hasAlbedoTex ? textures.AlbedoWidth : 1u;
        const uint32_t texH = hasAlbedoTex ? textures.AlbedoHeight : 1u;
        const std::array<uint8_t, 4> fallbackPixel{ 255u, 255u, 255u, 255u };
        const uint8_t* pxData = hasAlbedoTex ? textures.AlbedoRGBA.data() : fallbackPixel.data();
        RHI::RHITextureDesc td{};
        td.Width = texW;
        td.Height = texH;
        td.Format = RHI::RHITextureFormat::RGBA8_UNORM;
        td.Usage = RHI::RHITextureUsage::ShaderResource;
        td.DebugName = "ImpostorBakeSrcAlbedo";
        if (!albedoTex.Init(td)) {
            return BakeToMemory(request);
        }
        const uint32_t rowPitch = RHI::ComputeTextureRowPitchBytes(RHI::RHITextureFormat::RGBA8_UNORM, texW);
        nri::TextureSubresourceUploadDesc sub{};
        sub.slices = pxData;
        sub.sliceNum = 1u;
        sub.rowPitch = rowPitch;
        sub.slicePitch = rowPitch * texH;
        nri::TextureUploadDesc up{};
        up.texture = albedoTex.GetNative();
        up.subresources = &sub;
        up.planes = nri::PlaneBits::COLOR;
        up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
        if (device.UploadData(&up, 1u, nullptr, 0u) != nri::Result::SUCCESS) {
            return BakeToMemory(request);
        }
    }

    auto makeRT = [&](const char* name, RHI::RHITexture& outTex) -> bool {
        auto td = RHI::RHITextureDesc::RenderTarget2D(atlasW, atlasH, RHI::RHITextureFormat::RGBA8_UNORM, name);
        td.Usage = td.Usage | RHI::RHITextureUsage::CopySource;
        return outTex.Init(td);
    };
    RHI::RHITexture rtAlbedo, rtNormal, rtDepth, depthBuf;
    if (!makeRT("ImpostorRT_Albedo", rtAlbedo) ||
        !makeRT("ImpostorRT_Normal", rtNormal) ||
        !makeRT("ImpostorRT_Depth", rtDepth) ||
        !depthBuf.Init(RHI::RHITextureDesc::DepthStencil2D(atlasW, atlasH, RHI::RHITextureFormat::D32_FLOAT, "ImpostorRT_DS"))) {
        return BakeToMemory(request);
    }

    auto& compiler = RHI::RHIShaderCompiler::Get();
    const bool didInitCompiler = !compiler.IsInitialized();
    if (didInitCompiler && !compiler.Init()) {
        return BakeToMemory(request);
    }
    const RHI::RHIShaderFormat sFmt = (device.GetBackend() == RHI::RHIType::Vulkan)
        ? RHI::RHIShaderFormat::SPIRV
        : RHI::RHIShaderFormat::DXIL;
    auto compileStage = [&](const char* entry, RHI::RHIShaderStage stage, RHI::RHIShaderBytecode& outBC) -> bool {
        RHI::RHIShaderCompileDesc cd{};
        cd.Source = kImpostorCaptureHLSL;
        cd.SourcePath = "ImpostorCaptureInline.hlsl";
        cd.EntryPoint = entry;
        cd.Stage = stage;
        cd.Format = sFmt;
        cd.ShaderModel = "6_0";
        cd.HLSLVersion = "2021";
        const auto cr = compiler.Compile(cd);
        outBC = cr.Bytecode;
        return cr.Success && outBC.IsValid();
    };
    RHI::RHIShaderBytecode vsBC, psBC;
    if (!compileStage("VSMain", RHI::RHIShaderStage::Vertex, vsBC) ||
        !compileStage("PSMain", RHI::RHIShaderStage::Fragment, psBC)) {
        if (didInitCompiler) compiler.Shutdown();
        return BakeToMemory(request);
    }

    RHI::RHISampler linearSampler;
    RHI::RHISamplerDesc smpDesc = RHI::RHISamplerDesc::Trilinear(RHI::RHIAddressMode::ClampToEdge);
    if (!linearSampler.Init(smpDesc)) {
        if (didInitCompiler) compiler.Shutdown();
        return BakeToMemory(request);
    }

    RHI::RHIPipelineLayout layout;
    {
        nri::RootConstantDesc rc{};
        rc.registerIndex = 0u;
        rc.size = sizeof(GPUImpostorBakePush);
        rc.shaderStages = nri::StageBits::GRAPHICS_SHADERS;

        nri::DescriptorRangeDesc s1Ranges[4]{};
        s1Ranges[0] = { 0u, 1u, nri::DescriptorType::TEXTURE, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };
        s1Ranges[1] = { 1u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER, nri::DescriptorRangeBits::NONE };
        s1Ranges[2] = { 2u, 1u, nri::DescriptorType::STRUCTURED_BUFFER, nri::StageBits::VERTEX_SHADER, nri::DescriptorRangeBits::NONE };
        s1Ranges[3] = { 3u, 1u, nri::DescriptorType::SAMPLER, nri::StageBits::FRAGMENT_SHADER, nri::DescriptorRangeBits::NONE };

        nri::DescriptorSetDesc setDesc{};
        setDesc.registerSpace = 1u;
        setDesc.ranges = s1Ranges;
        setDesc.rangeNum = 4u;

        nri::PipelineLayoutDesc pl{};
        pl.rootRegisterSpace = 0u;
        pl.rootConstants = &rc;
        pl.rootConstantNum = 1u;
        pl.descriptorSets = &setDesc;
        pl.descriptorSetNum = 1u;
        pl.shaderStages = nri::StageBits::GRAPHICS_SHADERS;
        if (!layout.Init(pl)) {
            if (didInitCompiler) compiler.Shutdown();
            return BakeToMemory(request);
        }
    }

    RHI::RHIGraphicsPipelineDesc psoDesc{};
    psoDesc.Layout = &layout;
    psoDesc.Shaders = { vsBC, psBC };
    psoDesc.Rasterizer.CullMode = nri::CullMode::NONE;
    psoDesc.DepthStencil.DepthTestEnable = true;
    psoDesc.DepthStencil.DepthWriteEnable = true;
    psoDesc.DepthStencil.DepthCompareOp = nri::CompareOp::LESS_EQUAL;
    psoDesc.DepthStencil.DepthStencilFormat = nri::Format::D32_SFLOAT;
    psoDesc.ColorAttachments.resize(3u);
    psoDesc.ColorAttachmentFormats = { nri::Format::RGBA8_UNORM, nri::Format::RGBA8_UNORM, nri::Format::RGBA8_UNORM };
    const auto pso = RHI::RHIPipelineCache::Get().GetOrCreateGraphicsPipeline(psoDesc);

    RHI::RHIDescriptorPool pool;
    RHI::RHIDescriptorPoolDesc poolDesc{};
    poolDesc.MaxDescriptorSets = 1u;
    poolDesc.MaxTextures = 1u;
    poolDesc.MaxStructuredBuffers = 2u;
    poolDesc.MaxSamplers = 1u;
    poolDesc.DebugName = "ImpostorBakePool";
    nri::DescriptorSet* set = nullptr;
    if (!pso || !pool.Init(poolDesc) ||
        !(set = pool.AllocateDescriptorSet(layout, 0u)) ||
        !pool.UpdateTexture(set, 0u, 0u, albedoTex.GetSRV()) ||
        !pool.UpdateStructuredBuffer(set, 1u, 0u, vertBuf.GetSRV()) ||
        !pool.UpdateStructuredBuffer(set, 2u, 0u, idxBuf.GetSRV()) ||
        !pool.UpdateSampler(set, 3u, 0u, linearSampler.GetNative())) {
        if (didInitCompiler) compiler.Shutdown();
        return BakeToMemory(request);
    }

    RHI::RHICommandBuffer cmd;
    if (!cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) {
        if (didInitCompiler) compiler.Shutdown();
        return BakeToMemory(request);
    }
    cmd.TransitionTexture(rtAlbedo.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ColorAttachment);
    cmd.TransitionTexture(rtNormal.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ColorAttachment);
    cmd.TransitionTexture(rtDepth.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::ColorAttachment);
    cmd.TransitionTexture(depthBuf.GetNative(), RHI::RHIResourceLayout::Undefined, RHI::RHIResourceLayout::DepthStencilWrite);

    nri::AttachmentDesc colorAtts[3]{};
    colorAtts[0].descriptor = rtAlbedo.GetRTV();
    colorAtts[0].loadOp = nri::LoadOp::CLEAR;
    colorAtts[0].storeOp = nri::StoreOp::STORE;
    colorAtts[0].clearValue.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };
    colorAtts[1].descriptor = rtNormal.GetRTV();
    colorAtts[1].loadOp = nri::LoadOp::CLEAR;
    colorAtts[1].storeOp = nri::StoreOp::STORE;
    colorAtts[1].clearValue.color.f = { 0.5f, 0.5f, 1.0f, 0.0f };
    colorAtts[2].descriptor = rtDepth.GetRTV();
    colorAtts[2].loadOp = nri::LoadOp::CLEAR;
    colorAtts[2].storeOp = nri::StoreOp::STORE;
    colorAtts[2].clearValue.color.f = { 0.0f, 0.0f, 0.0f, 0.0f };

    nri::AttachmentDesc depthAtt{};
    depthAtt.descriptor = depthBuf.GetDSV();
    depthAtt.loadOp = nri::LoadOp::CLEAR;
    depthAtt.storeOp = nri::StoreOp::STORE;
    depthAtt.clearValue.depthStencil.depth = 1.0f;

    nri::RenderingDesc rendering{};
    rendering.colors = colorAtts;
    rendering.colorNum = 3u;
    rendering.depth = depthAtt;

    cmd.BeginRendering(rendering);
    cmd.SetDescriptorPool(pool.GetNative());
    cmd.SetPipelineLayout(nri::BindPoint::GRAPHICS, layout);
    cmd.SetPipeline(pso);
    cmd.SetDescriptorSet(nri::BindPoint::GRAPHICS, 0u, set);

    const float denomGrid = static_cast<float>(std::max(1u, grid - 1u));
    const glm::mat4 orthoProj = glm::orthoRH_ZO(-radius, radius, -radius, radius, 0.0f, 2.0f * radius);

    for (uint32_t ty = 0u; ty < grid; ++ty) {
        for (uint32_t tx = 0u; tx < grid; ++tx) {
            const float u = static_cast<float>(tx) / denomGrid;
            const float v = static_cast<float>(ty) / denomGrid;
            const glm::vec3 viewDir = OctahedralHemiDecode(u, v);
            const glm::vec3 refUp = (std::abs(viewDir.y) > 0.96f) ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
            const glm::mat4 viewMat = glm::lookAtRH(center + viewDir * radius, center, refUp);

            GPUImpostorBakePush push{};
            push.ViewProj = orthoProj * viewMat;
            push.ViewDirAndCutoff = glm::vec4(viewDir, textures.AlphaCutoff);
            push.CenterAndInvDiam = glm::vec4(center, 0.5f / radius);
            push.TintAndUseTex = glm::vec4(
                textures.AlbedoTint.r, textures.AlbedoTint.g, textures.AlbedoTint.b, hasAlbedoTex ? 1.0f : 0.0f);

            const nri::Viewport vp{
                static_cast<float>(tx * tile),
                static_cast<float>(ty * tile),
                static_cast<float>(tile),
                static_cast<float>(tile),
                0.0f, 1.0f
            };
            const nri::Rect sc{
                static_cast<int16_t>(tx * tile),
                static_cast<int16_t>(ty * tile),
                static_cast<nri::Dim_t>(tile),
                static_cast<nri::Dim_t>(tile)
            };
            cmd.SetViewport(vp);
            cmd.SetScissor(sc);
            cmd.SetRootConstants(0u, &push, sizeof(push), nri::BindPoint::GRAPHICS);
            cmd.Draw(static_cast<uint32_t>(mesh.Indices.size()), 1u, 0u, 0u);
        }
    }
    cmd.EndRendering();

    if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) {
        if (didInitCompiler) compiler.Shutdown();
        return BakeToMemory(request);
    }

    std::vector<uint8_t> albedoRGBA, normalRGBA, depthRGBA;
    const bool rbOk =
        ReadbackTextureRGBA8(device, rtAlbedo, atlasW, atlasH, albedoRGBA) &&
        ReadbackTextureRGBA8(device, rtNormal, atlasW, atlasH, normalRGBA) &&
        ReadbackTextureRGBA8(device, rtDepth, atlasW, atlasH, depthRGBA);

    cmd.Shutdown();
    pool.Shutdown();
    layout.Shutdown();
    linearSampler.Shutdown();
    albedoTex.Shutdown();
    vertBuf.Shutdown();
    idxBuf.Shutdown();
    rtAlbedo.Shutdown();
    rtNormal.Shutdown();
    rtDepth.Shutdown();
    depthBuf.Shutdown();
    if (didInitCompiler) compiler.Shutdown();

    if (!rbOk || !CookImpostorAtlases(request, atlasW, atlasH, albedoRGBA, normalRGBA, depthRGBA, result)) {
        return BakeToMemory(request);
    }
    result.UsedGPUCapture = true;
    result.Success = true;
    return result;
}

FoliageImpostorBakeResult FoliageImpostorBaker::BakeToFiles(const FoliageImpostorBakeRequest& request,
                                                            const std::filesystem::path& albedoOutPath,
                                                            const std::filesystem::path& normalOutPath,
                                                            const std::filesystem::path& depthOutPath) {
    FoliageImpostorBakeResult res = request.PreferGPUCapture ? BakeToMemoryGPU(request) : BakeToMemory(request);
    if (!res.Success) return res;
    if (!WriteBytesFile(albedoOutPath, res.AlbedoKiteTex, res.ErrorMessage) ||
        !WriteBytesFile(normalOutPath, res.NormalKiteTex, res.ErrorMessage) ||
        !WriteBytesFile(depthOutPath, res.DepthKiteTex, res.ErrorMessage)) {
        res.Success = false;
    }
    return res;
}

} // namespace Kite
