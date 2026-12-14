#include <Kite/StaticHLODResources.hpp>
#include <Kite/CookedTexture.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>

namespace Kite {
using namespace RHI;
bool StaticHLODResources::DecodePayload(std::span<const uint8_t> geometry,
                                         const std::array<std::span<const uint8_t>, 3>& pages,
                                         StaticHLODDecodedPayload& outPayload,
                                         std::string& error) {
    StaticHLOD p;
    if (!StaticHLODContainer::Decode(geometry, p, error)) return false;
    auto fail = [&](const char* reason) { error = p.Path() + ": " + reason; return false; };
    std::array<std::shared_ptr<DecodedImage>, 3> images;
    constexpr CookedPixelFormat formats[]{CookedPixelFormat::BC7_SRGB, CookedPixelFormat::BC5_UNORM, CookedPixelFormat::BC7_UNORM};
    for (size_t i = 0; i < pages.size(); ++i) {
        if (pages[i].size() > (2u << 20) || p.Pages[i] != SHA256Hasher::Compute(pages[i]) ||
            !CookedTextureCodec::Deserialize(pages[i], images[i], &error) ||
            images[i]->Format != formats[i] || images[i]->Mips.size() != 10 ||
            images[i]->Mips.front().Width != 512 || images[i]->Mips.front().Height != 512)
            return fail("Invalid atlas");
    }
    outPayload.Vertices.clear();
    outPayload.Vertices.reserve(p.Vertices.size());
    for (const auto& v : p.Vertices) outPayload.Vertices.push_back({v.Position, v.Normal, v.Tangent, v.UV});
    outPayload.Product = std::move(p);
    outPayload.Images = std::move(images);
    return true;
}

bool StaticHLODResources::UploadDecoded(const StaticHLODDecodedPayload& payload, std::string& error) {
    const auto& p = payload.Product;
    auto fail = [&](const char* reason) { error = p.Path() + ": " + reason; return false; };
    constexpr RHITextureFormat gpu[]{RHITextureFormat::BC7_SRGB, RHITextureFormat::BC5_UNORM, RHITextureFormat::BC7_UNORM};
    constexpr RHITextureSlot slots[]{RHITextureSlot::Albedo, RHITextureSlot::Normal, RHITextureSlot::Roughness};

    StaticHLODResources next;
    next.Coverage = p.Coverage;
    next.Revision = p.Revision;
    next.CastShadow = p.CastShadow;
    auto mesh = std::make_shared<RHIMesh>();
    if (!mesh->Init(payload.Vertices, p.Indices, p.Path())) return fail("Geometry upload failed");
    next.Mesh.NativeMesh = mesh;
    next.Mesh.NativeView = mesh->CaptureView();
    RHIMaterialDesc md;
    md.Name = p.Path();
    md.ShadingModel = RHIShadingModel::PackedORMTexturedPBR;
    md.TextureMode = TextureMode::PackedORM;
    md.ORMPath = p.PagePath(2);
    md.BaseColor = glm::vec4(1);
    md.CullMode = CullMode::None;
    md.Roughness = md.Metallic = 1;
    auto material = std::make_shared<RHIMaterial>(md);
    for (size_t i = 0; i < payload.Images.size(); ++i) {
        if (!payload.Images[i]) return fail("Invalid atlas");
        RHITextureDesc desc{};
        desc.Width = desc.Height = 512;
        desc.MipLevels = 10;
        desc.Format = gpu[i];
        desc.Usage = RHITextureUsage::ShaderResource;
        desc.DebugName = p.PagePath(i);
        auto tex = std::make_shared<RHITexture>();
        if (!tex->Init(desc)) return fail("Atlas allocation failed");
        for (uint32_t level = 0; level < desc.MipLevels; ++level) {
            const auto& mip = payload.Images[i]->Mips[level];
            RHICompletionToken token{};
            auto pitch = ((mip.Width + 3) / 4) * 16;
            if (!tex->UploadMipSubresourceAsync(level, mip.Pixels.data(), mip.Pixels.size(), pitch, token))
                return fail("Atlas upload failed");
            if (token) next.Pending.push_back(token);
        }
        material->SetTexture(slots[i], tex, p.PagePath(i));
    }
    next.Material.RHIMaterialAsset = std::move(material);
    next.Material.PatternMode = 6;
    next.Material.UseAlbedoMap = true;
    next.Material.ContentRevision = 1;
    *this = std::move(next);
    return true;
}

bool StaticHLODResources::Upload(std::span<const uint8_t> geometry,
                                 const std::array<std::span<const uint8_t>,3>& pages, std::string& error) {
    StaticHLODDecodedPayload payload;
    if (!DecodePayload(geometry, pages, payload, error)) return false;
    return UploadDecoded(payload, error);
}

bool StaticHLODResources::Ready() const {
    if (!Mesh.NativeMesh || !Material.RHIMaterialAsset) return false;
    for (auto token : Pending) if (!RHIDevice::Get().IsCompleted(token)) return false;
    return true;
}

bool StaticHLODResources::Append(RenderWorld& world, uint32_t pickId, uint64_t stableId,
                                  const glm::mat4& localToView) const {
    if (!Ready()) return false;
    auto& m = world.Meshes.emplace_back();
    m.MeshIndex = uint32_t(world.MeshTable.size());
    m.MaterialIndex = uint32_t(world.MaterialTable.size());
    world.MeshTable.push_back(Mesh);
    world.MaterialTable.push_back(Material);
    m.IsHLODProxy = true;
    m.CastsShadows = m.CastRTShadows = CastShadow;
    m.EntityID = pickId;
    m.StableUUID = stableId;
    m.WorldTransform = m.PrevWorldTransform = localToView;
    m.HasMotionHistory = false;
    return true;
}
}
