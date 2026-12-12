#include <Kite/MaterialGeometryCapture.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/RenderService.hpp>
#include <Kite/VisBufferSWRasterizer.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <cmath>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iomanip>

namespace Kite {
    bool MaterialGeometryCapture::Read(RenderService& service, RHI::RHITexture& target, bool tessellated) {
        auto* renderer = service.GetSceneRendererForTest();
        return renderer && Read(*renderer, target, tessellated);
    }

    bool MaterialGeometryCapture::Read(RHISceneRenderer& renderer, RHI::RHITexture& target, bool tessellated) {
        using namespace RHI;
        *this = {};
        auto& device = RHIDevice::Get();
        if (!target.IsValid() || target.GetFormat() != RHITextureFormat::D32_FLOAT || !device.WaitIdle()) return false;
        VisBufferTessStats counters{};
        HasCounters = tessellated && renderer.ReadbackLastTessellation(counters);
        Generated = counters.MicroTrianglesGenerated;
        Rasterized = counters.MicroTrianglesRasterized;
        Written = counters.PixelsWritten;
        Width = target.GetWidth();
        Height = target.GetHeight();
        const auto lease = target.AcquireLease();
        const auto state = device.GetResources().GetTextureState(lease.GetHandle(), 0, 0, nri::PlaneBits::DEPTH);
        if (!state) return false;
        RHIResourceLayout before;
        switch (state->layout) {
            case nri::Layout::DEPTH_STENCIL_ATTACHMENT: before = RHIResourceLayout::DepthStencilWrite; break;
            case nri::Layout::DEPTH_STENCIL_READONLY: before = RHIResourceLayout::DepthStencilRead; break;
            case nri::Layout::SHADER_RESOURCE: before = RHIResourceLayout::ShaderResource; break;
            default: return false;
        }
        const auto alignment = (std::max)(1u, device.GetNRICore().GetDeviceDesc(*device.GetNRIDevice()).memoryAlignment.uploadBufferTextureRow);
        nri::TextureDataLayoutDesc layout{};
        layout.rowPitch = (Width * 4u + alignment - 1) / alignment * alignment;
        layout.slicePitch = layout.rowPitch * Height;
        RHIBufferDesc desc{};
        desc.MemoryLocation = RHIMemoryLocation::HostReadback;
        desc.DebugName = "MaterialGeometryDepth";
        desc.Size = layout.slicePitch;
        RHIBuffer readback;
        RHICommandBuffer cmd;
        if (!readback.Init(desc) || !cmd.Init(device.GetGraphicsQueue()) || !cmd.Begin()) return false;
        cmd.KeepAlive(lease);
        cmd.KeepAlive(readback.AcquireLease());
        nri::TextureRegionDesc region{};
        region.width = static_cast<nri::Dim_t>(Width);
        region.height = static_cast<nri::Dim_t>(Height);
        region.depth = 1;
        region.planes = nri::PlaneBits::DEPTH;
        cmd.TransitionTexture(target.GetNative(), before, RHIResourceLayout::CopySource);
        cmd.ReadbackTextureToBuffer(*readback.GetNative(), layout, *target.GetNative(), region);
        cmd.TransitionTexture(target.GetNative(), RHIResourceLayout::CopySource, before);
        if (!cmd.End() || !cmd.Submit() || !device.WaitIdle()) return false;
        auto* src = static_cast<const uint8_t*>(readback.Map());
        if (!src) return false;
        Depth.resize(size_t(Width) * Height);
        for (uint32_t y = 0; y < Height; ++y)
            std::memcpy(Depth.data() + size_t(y)*Width, src + size_t(y)*layout.rowPitch, Width * sizeof(float));
        readback.Unmap();
        return std::all_of(Depth.begin(), Depth.end(), [](float z) { return z >= 0 && z <= 1; }) &&
               std::any_of(Depth.begin(), Depth.end(), [](float z) { return z > 0; });
    }

    bool MaterialGeometryCapture::ProvesDisplacement(const MaterialGeometryCapture& baseline) const {
        if (!HasCounters || !Generated || !Rasterized || !Written || Width != baseline.Width ||
            Height != baseline.Height || Depth.size() != baseline.Depth.size()) return false;
        size_t changed = 0;
        for (size_t i = 0; i < Depth.size(); ++i)
            if (Depth[i] > 0 && baseline.Depth[i] > 0 && std::abs(Depth[i] - baseline.Depth[i]) > 1e-6f) ++changed;
        return changed >= 16;
    }

    bool MaterialGeometryCapture::Write(const std::filesystem::path& directory, const glm::mat4& projection,
                                        const std::string& route, uint32_t materialIndex, bool mapsPresent) const {
        if (Depth.empty() || Depth.size() != size_t(Width) * Height) return false;
        std::filesystem::create_directories(directory);
        const auto inv = glm::inverse(projection);
        std::vector<uint8_t> mask(Depth.size());
        std::vector<float> normals(Depth.size()*3);
        auto point = [&](uint32_t x, uint32_t y) {
            const auto p = inv * glm::vec4((x + 0.5f)*2/Width - 1, 1 - (y + 0.5f)*2/Height,
                                           Depth[size_t(y)*Width+x], 1.0f);
            return glm::vec3(p) / p.w;
        };
        for (uint32_t y = 0; y < Height; ++y) {
            for (uint32_t x = 0; x < Width; ++x) {
                const size_t i = size_t(y)*Width + x;
                if (Depth[i] <= 0) continue; // reversed Z
                mask[i] = 255;
                if (x+1 == Width || y+1 == Height || !Depth[i+1] || !Depth[i+Width]) continue;
                const auto center = point(x,y);
                const auto n = glm::cross(point(x,y+1)-center, point(x+1,y)-center);
                if (glm::length(n) > 0) {
                    const auto normal = glm::normalize(n);
                    for (int j = 0; j < 3; ++j) normals[3*i+j] = normal[j];
                }
            }
        }
        auto save = [&](const char* path, const auto& values) {
            std::ofstream file(directory/path, std::ios::binary);
            file.write(reinterpret_cast<const char*>(values.data()), values.size()*sizeof(values[0]));
            file.close();
            return bool(file);
        };
        std::ofstream summary(directory/"geometry.json");
        summary << "{\"width\":" << Width << ",\"height\":" << Height << ",\"geometry_route\":" << std::quoted(route)
                << ",\"material_index\":" << materialIndex << ",\"maps_present\":" << std::boolalpha << mapsPresent
                << ",\"counters_valid\":" << HasCounters << ",\"generated\":" << Generated
                << ",\"rasterized\":" << Rasterized << ",\"pixels_written\":" << Written << "}\n";
        summary.close();
        return summary && save("depth.f32", Depth) && save("normal_view.f32x3", normals) && save("coverage.u8", mask)
            && materialIndex != UINT32_MAX && !route.empty() && mapsPresent;
    }
}
