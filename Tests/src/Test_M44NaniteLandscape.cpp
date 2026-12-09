#include "Test_MinimalRenderSettings.hpp"

#include <Kite/AssetLinter.hpp>
#include <Kite/AssetSerializer.hpp>
#include <Kite/AssetTypes.hpp>
#include <Kite/Components.hpp>
#include <Kite/EngineSubsystem.hpp>
#include <Kite/EngineSubsystems.hpp>
#include <Kite/Entity.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/GPUClusterDAGSelector.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MaterialGraph.hpp>
#include <Kite/MaterialGraphHLSL.hpp>
#include <Kite/MaterialGraphProgram.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Package.hpp>
#include <Kite/PluginRuntime.hpp>
#include <Kite/PluginServices.hpp>
#include <Kite/ProceduralVirtualGeometryRegistry.hpp>
#include <Kite/Project.hpp>
#include <Kite/ProjectSerializer.hpp>
#include <Kite/RHISceneRenderer.hpp>
#include <Kite/Scene.hpp>
#include <Kite/SceneDataDocument.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/SectionedBinaryContainer.hpp>
#include <Kite/StaticClusterDAG.hpp>
#include <Kite/StaticMeshLOD.hpp>
#include <Kite/StaticMeshlet.hpp>
#include <Kite/TerrainCooker.hpp>
#include <Kite/UnifiedGeometryArena.hpp>
#include <Kite/VirtualGeometryPage.hpp>
#include <Kite/VirtualSplatPagePool.hpp>
#include <Kite/RHI/RHIBindless.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <Kite/RHI/RHIPipeline.hpp>
#include <Kite/RHI/RHIShader.hpp>
#include <Kite/RHI/RHIShaderLibrary.hpp>
#include <Kite/RHI/RHITexture.hpp>

#include <Kite/PluginSDK.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace {
    using namespace Kite;

    bool Check(bool cond, const std::string& msg) {
        if (!cond) {
            std::cerr << "[FAIL] " << msg << "\n";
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

    struct ScopedSceneRenderer {
        RHI::RHIDevice* Dev = nullptr;
        RHISceneRenderer Ren;
        ~ScopedSceneRenderer() {
            if (Dev && Dev->IsInitialized()) {
                Dev->WaitIdle();
            }
            Ren.Shutdown();
        }
    };

    float EvalTestTerrainHeight(double wx, double wz) noexcept {
        const double ridge = 1.6 * std::sin(wx * 0.14) * std::cos(wz * 0.14);
        const double slope = 0.08 * (wx + wz);
        return static_cast<float>(ridge + slope);
    }

    KiteMeshSource MakeTerrainTileSource(
        int32_t tileX,
        int32_t tileZ,
        uint32_t gridSide,
        float spacing,
        float heightScale = 1.0f,
        std::vector<uint8_t>* outLockMask = nullptr) {
        KiteMeshSource src{};
        src.Name = "M44TerrTile_" + std::to_string(tileX) + "_" + std::to_string(tileZ);
        const float span = static_cast<float>(gridSide - 1u) * spacing;
        const double originX = static_cast<double>(tileX) * span;
        const double originZ = static_cast<double>(tileZ) * span;

        src.Vertices.resize(static_cast<size_t>(gridSide) * gridSide);
        src.Normals.resize(src.Vertices.size());
        src.UVs.resize(src.Vertices.size());
        if (outLockMask) {
            outLockMask->assign(src.Vertices.size(), 0u);
        }

        const float invS = 1.0f / static_cast<float>(gridSide - 1u);
        glm::vec3 bMin(1e9f), bMax(-1e9f);
        for (uint32_t z = 0u; z < gridSide; ++z) {
            for (uint32_t x = 0u; x < gridSide; ++x) {
                const size_t idx = static_cast<size_t>(z) * gridSide + x;
                const double wx = originX + static_cast<double>(x) * spacing;
                const double wz = originZ + static_cast<double>(z) * spacing;
                const float h = EvalTestTerrainHeight(wx, wz) * heightScale;
                const glm::vec3 p(static_cast<float>(x) * spacing, h, static_cast<float>(z) * spacing);
                src.Vertices[idx] = p;
                const float eps = 0.5f;
                const float hx = (EvalTestTerrainHeight(wx + eps, wz) - EvalTestTerrainHeight(wx - eps, wz)) * heightScale / (2.0f * eps);
                const float hz = (EvalTestTerrainHeight(wx, wz + eps) - EvalTestTerrainHeight(wx, wz - eps)) * heightScale / (2.0f * eps);
                src.Normals[idx] = glm::normalize(glm::vec3(-hx, 1.0f, -hz));
                src.UVs[idx] = glm::vec2(static_cast<float>(x) * invS, static_cast<float>(z) * invS);
                if (outLockMask && (x == 0u || z == 0u || x + 1u == gridSide || z + 1u == gridSide)) {
                    (*outLockMask)[idx] = 1u;
                }
                bMin = glm::min(bMin, p);
                bMax = glm::max(bMax, p);
            }
        }
        src.Indices.reserve(static_cast<size_t>(gridSide - 1u) * (gridSide - 1u) * 6u);
        for (uint32_t z = 0u; z + 1u < gridSide; ++z) {
            for (uint32_t x = 0u; x + 1u < gridSide; ++x) {
                const uint32_t i00 = z * gridSide + x;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + gridSide;
                const uint32_t i11 = i01 + 1u;
                src.Indices.push_back(i00); src.Indices.push_back(i01); src.Indices.push_back(i10);
                src.Indices.push_back(i10); src.Indices.push_back(i01); src.Indices.push_back(i11);
            }
        }
        src.BoundingSize = glm::max(glm::vec3(0.01f), bMax - bMin);
        src.HalfExtent = src.BoundingSize * 0.5f;
        return src;
    }

    MaterialGraphDocument BuildVirtualSplatMaterialGraph(bool addExtraOverflowTex = false) {
        MaterialGraphDocument doc = MaterialGraph::Create("M44VirtualSplatTest");
        uint64_t surfaceId = 0u;
        for (const auto& n : doc.Nodes) {
            if (n.Type == "PBRMasterOutput") {
                surfaceId = n.ID;
                break;
            }
        }

        MaterialGraphParameter tileCoordParam{};
        tileCoordParam.Name = "TileCoord";
        tileCoordParam.Default = MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } };
        doc.Parameters.push_back(tileCoordParam);

        MaterialGraphParameter worldOriginParam{};
        worldOriginParam.Name = "WorldOriginXZ";
        worldOriginParam.Default = MaterialValue{ MaterialValueType::Float2, { 0.0f, 0.0f } };
        doc.Parameters.push_back(worldOriginParam);

        MaterialGraphNode uvNode{};
        uvNode.ID = 200u;
        uvNode.Type = "InputUV";
        uvNode.Outputs = { { "uv", MaterialValueType::Float2 } };

        MaterialGraphNode tcNode{};
        tcNode.ID = 201u;
        tcNode.Type = "ParameterRef";
        tcNode.Attributes = { { "parameter", MaterialNodePropertyValue{ std::string("TileCoord") } } };
        tcNode.Outputs = { { "value", MaterialValueType::Float2 } };

        MaterialGraphNode woNode{};
        woNode.ID = 202u;
        woNode.Type = "ParameterRef";
        woNode.Attributes = { { "parameter", MaterialNodePropertyValue{ std::string("WorldOriginXZ") } } };
        woNode.Outputs = { { "value", MaterialValueType::Float2 } };

        auto fVal = [](float v) { return std::optional<MaterialValue>{ MaterialValue{ MaterialValueType::Float, { v } } }; };
        auto f2Val = [](float x, float y) { return std::optional<MaterialValue>{ MaterialValue{ MaterialValueType::Float2, { x, y } } }; };
        auto f4Val = [](float x, float y, float z, float w) { return std::optional<MaterialValue>{ MaterialValue{ MaterialValueType::Float4, { x, y, z, w } } }; };

        MaterialGraphNode splatNode{};
        splatNode.ID = 203u;
        splatNode.Type = "TerrainVirtualSplatBlend";
        splatNode.Inputs = {
            { "uv", MaterialValueType::Float2, std::nullopt },
            { "tileCoord", MaterialValueType::Float2, std::nullopt },
            { "indirectionSize", MaterialValueType::Float2, f2Val(64.0f, 64.0f) },
            { "atlasParams", MaterialValueType::Float4, f4Val(16.0f, 16.0f, 32.0f, 1.0f) },
            { "layerCount", MaterialValueType::Float, fVal(4.0f) },
            { "layerTiling0", MaterialValueType::Float4, f4Val(0.25f, 0.35f, 0.20f, 0.40f) },
            { "layerTiling1", MaterialValueType::Float4, f4Val(0.25f, 0.25f, 0.25f, 0.25f) },
            { "layerRoughness0", MaterialValueType::Float4, f4Val(0.95f, 0.85f, 0.70f, 0.90f) },
            { "layerRoughness1", MaterialValueType::Float4, f4Val(1.0f, 1.0f, 1.0f, 1.0f) },
            { "layerMetallic0", MaterialValueType::Float4, f4Val(0.0f, 0.0f, 0.05f, 0.0f) },
            { "layerMetallic1", MaterialValueType::Float4, f4Val(0.0f, 0.0f, 0.0f, 0.0f) },
            { "farTilingScale", MaterialValueType::Float, fVal(0.05f) },
            { "farBlendStart", MaterialValueType::Float, fVal(30.0f) },
            { "farBlendEnd", MaterialValueType::Float, fVal(120.0f) },
            { "heightContrast", MaterialValueType::Float, fVal(0.25f) },
            { "triplanarThreshold", MaterialValueType::Float, fVal(0.25f) },
            { "worldOriginXZ", MaterialValueType::Float2, std::nullopt }
        };
        splatNode.Outputs = {
            { "baseColor", MaterialValueType::Float3 },
            { "normal", MaterialValueType::Float3 },
            { "roughness", MaterialValueType::Float },
            { "metallic", MaterialValueType::Float },
            { "ao", MaterialValueType::Float },
            { "groundTint", MaterialValueType::Float3 }
        };

        doc.Nodes.push_back(uvNode);
        doc.Nodes.push_back(tcNode);
        doc.Nodes.push_back(woNode);
        doc.Nodes.push_back(splatNode);

        doc.Connections.push_back({ { 200u, "uv" }, { 203u, "uv" } });
        doc.Connections.push_back({ { 201u, "value" }, { 203u, "tileCoord" } });
        doc.Connections.push_back({ { 202u, "value" }, { 203u, "worldOriginXZ" } });
        doc.Connections.push_back({ { 203u, "baseColor" }, { surfaceId, "BaseColor" } });
        doc.Connections.push_back({ { 203u, "normal" }, { surfaceId, "Normal" } });
        doc.Connections.push_back({ { 203u, "roughness" }, { surfaceId, "Roughness" } });
        doc.Connections.push_back({ { 203u, "metallic" }, { surfaceId, "Metallic" } });
        doc.Connections.push_back({ { 203u, "ao" }, { surfaceId, "AO" } });

        if (addExtraOverflowTex) {
            uint64_t prevId = 203u;
            std::string prevPin = "ao";
            for (uint32_t i = 0u; i < 3u; ++i) {
                MaterialGraphNode texN{};
                texN.ID = 300u + i;
                texN.Type = "SampleTexture2D";
                texN.Properties = {
                    { "texturePath", MaterialNodePropertyValue{ std::string("textures/dummy.png") } },
                    { "colorSpace", MaterialNodePropertyValue{ std::string("sRGB") } },
                    { "sampler", MaterialNodePropertyValue{ std::string("LinearRepeat") } },
                    { "fallback", MaterialNodePropertyValue{ std::string("White") } }
                };
                texN.Inputs = { { "uv", MaterialValueType::Float2, std::nullopt } };
                texN.Outputs = { { "rgba", MaterialValueType::Float4 }, { "rgb", MaterialValueType::Float3 },
                                 { "a", MaterialValueType::Float } };
                MaterialGraphNode mulN{};
                mulN.ID = 310u + i;
                mulN.Type = "Multiply";
                mulN.Inputs = {
                    { "a", MaterialValueType::Float, std::nullopt },
                    { "b", MaterialValueType::Float, std::nullopt }
                };
                mulN.Outputs = { { "result", MaterialValueType::Float } };
                doc.Nodes.push_back(texN);
                doc.Nodes.push_back(mulN);
                doc.Connections.push_back({ { 200u, "uv" }, { texN.ID, "uv" } });
                doc.Connections.push_back({ { prevId, prevPin }, { mulN.ID, "a" } });
                doc.Connections.push_back({ { texN.ID, "a" }, { mulN.ID, "b" } });
                prevId = mulN.ID;
                prevPin = "result";
            }
            doc.Connections.erase(
                std::remove_if(doc.Connections.begin(), doc.Connections.end(),
                               [](const auto& c) { return c.To.Pin == "AO"; }),
                doc.Connections.end());
            doc.Connections.push_back({ { prevId, prevPin }, { surfaceId, "AO" } });
        }
        return doc;
    }

    std::string HexEncodeStr(std::string_view bytes) {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        out.reserve(bytes.size() * 2u);
        for (unsigned char b : bytes) {
            out.push_back(kHex[b >> 4u]);
            out.push_back(kHex[b & 0x0Fu]);
        }
        return out;
    }

    std::vector<uint8_t> BuildMockKTDC_Terrain(
        uint32_t width, uint32_t depth, uint32_t chunkSize, uint32_t splatRes,
        float spacing, uint32_t layerCount) {
        const uint32_t step = chunkSize - 1u;
        const uint32_t chunksX = ((width - 1u) + step - 1u) / step;
        const uint32_t chunksZ = ((depth - 1u) + step - 1u) / step;
        const uint32_t chunkCount = chunksX * chunksZ;

        struct MockTerrMetaHeaderPOD {
            uint32_t Magic = 0x54455231u;
            uint32_t Width = 0u, Depth = 0u, ChunkSize = 33u, ChunksX = 0u, ChunksZ = 0u;
            uint32_t LayerCount = 1u, SplatResolutionPerChunk = 32u;
            float Spacing = 1.0f, Elevation = 0.0f, MinHeight = -20.0f, MaxHeight = 40.0f;
            float Friction = 0.85f, Restitution = 0.05f;
            uint32_t SurfaceTagLen = 7u, MaterialPathLen = 0u;
        };
        struct MockChunkDirPOD {
            uint32_t HeightOffset = 0u, HeightStoredSize = 0u, HeightUncompressedSize = 0u;
            uint8_t HeightCompressed = 0u, HasHoles = 0u, Reserved[2]{};
            uint32_t HoleOffset = 0u, HoleByteSize = 0u;
            uint32_t Splat0Offset = 0u, Splat0StoredSize = 0u, Splat0UncompressedSize = 0u;
            uint32_t Splat1Offset = 0u, Splat1StoredSize = 0u, Splat1UncompressedSize = 0u;
            uint8_t Splat0Compressed = 0u, Splat1Compressed = 0u, Pad2[2]{};
            float ChunkMinY = -20.0f, ChunkMaxY = 40.0f;
        };

        std::vector<uint8_t> chkhBytes, holeBytes, splaBytes;
        std::vector<MockChunkDirPOD> chunkDir(chunkCount);
        const uint32_t heightBytesPerChunk = chunkSize * chunkSize * static_cast<uint32_t>(sizeof(uint16_t));
        const uint32_t splatBytesPerChunk = splatRes * splatRes * 4u;

        for (uint32_t cz = 0u; cz < chunksZ; ++cz) {
            for (uint32_t cx = 0u; cx < chunksX; ++cx) {
                const uint32_t ci = cz * chunksX + cx;
                auto& dir = chunkDir[ci];
                dir.HeightOffset = static_cast<uint32_t>(chkhBytes.size());
                dir.HeightStoredSize = heightBytesPerChunk;
                dir.HeightUncompressedSize = heightBytesPerChunk;
                for (uint32_t lz = 0u; lz < chunkSize; ++lz) {
                    const uint32_t gz = std::min(cz * step + lz, depth - 1u);
                    for (uint32_t lx = 0u; lx < chunkSize; ++lx) {
                        const uint32_t gx = std::min(cx * step + lx, width - 1u);
                        const float h = EvalTestTerrainHeight(static_cast<double>(gx) * spacing, static_cast<double>(gz) * spacing);
                        const float norm = std::clamp((h - (-20.0f)) / 60.0f, 0.0f, 1.0f);
                        const uint16_t q = static_cast<uint16_t>(std::lround(norm * 65535.0f));
                        chkhBytes.push_back(static_cast<uint8_t>(q & 0xFFu));
                        chkhBytes.push_back(static_cast<uint8_t>((q >> 8u) & 0xFFu));
                    }
                }
                dir.Splat0Offset = static_cast<uint32_t>(splaBytes.size());
                dir.Splat0StoredSize = splatBytesPerChunk;
                dir.Splat0UncompressedSize = splatBytesPerChunk;
                const size_t pxCount = static_cast<size_t>(splatRes) * splatRes;
                for (size_t p = 0u; p < pxCount; ++p) {
                    splaBytes.push_back(200u); splaBytes.push_back(55u); splaBytes.push_back(0u); splaBytes.push_back(0u);
                }
                dir.Splat1Offset = static_cast<uint32_t>(splaBytes.size());
                dir.Splat1StoredSize = splatBytesPerChunk;
                dir.Splat1UncompressedSize = splatBytesPerChunk;
                splaBytes.insert(splaBytes.end(), pxCount * 4u, 0u);
            }
        }

        std::vector<uint8_t> metaBytes;
        auto pushBytes = [&](const void* src, size_t sz) {
            const auto* b = static_cast<const uint8_t*>(src);
            metaBytes.insert(metaBytes.end(), b, b + sz);
        };
        auto pushStr = [&](const std::string& s) {
            const uint32_t len = static_cast<uint32_t>(s.size());
            pushBytes(&len, sizeof(len));
            metaBytes.insert(metaBytes.end(), s.begin(), s.end());
        };
        MockTerrMetaHeaderPOD hdr{};
        hdr.Width = width; hdr.Depth = depth; hdr.ChunkSize = chunkSize;
        hdr.ChunksX = chunksX; hdr.ChunksZ = chunksZ;
        hdr.LayerCount = layerCount; hdr.SplatResolutionPerChunk = splatRes;
        hdr.Spacing = spacing;
        pushBytes(&hdr, sizeof(hdr));
        pushStr("Terrain");
        pushStr("");
        pushBytes(chunkDir.data(), chunkDir.size() * sizeof(MockChunkDirPOD));
        for (uint32_t l = 0u; l < layerCount; ++l) {
            pushStr("Layer" + std::to_string(l));
            pushStr(""); pushStr(""); pushStr("");
            pushStr("Terrain");
            const float fvals[] = { 0.25f, 1.0f, 0.0f, 0.4f, 0.5f, 0.3f, 0.0f, 90.0f, -1000.0f, 1000.0f };
            pushBytes(fvals, sizeof(fvals));
        }

        auto makeSec = [](const char fcc[4], uint32_t flags, std::vector<uint8_t> d) {
            SectionedBinaryWriter::SectionInput s{};
            std::memcpy(s.FourCC, fcc, 4u);
            s.SchemaVersion = 1u;
            s.Flags = flags;
            s.Data = std::move(d);
            return s;
        };
        std::vector<SectionedBinaryWriter::SectionInput> secs;
        secs.push_back(makeSec("META", KTDC_SECTION_MANDATORY, std::move(metaBytes)));
        secs.push_back(makeSec("CHKH", KTDC_SECTION_MANDATORY, std::move(chkhBytes)));
        secs.push_back(makeSec("HOLE", KTDC_SECTION_MANDATORY, std::move(holeBytes)));
        secs.push_back(makeSec("SPLA", KTDC_SECTION_MANDATORY, std::move(splaBytes)));

        std::vector<uint8_t> ktdc;
        std::string err;
        (void)SectionedBinaryWriter::Serialize("TERR", SHA256Digest{}, secs, ktdc, 0u, &err);
        return ktdc;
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
        rbDesc.DebugName = "M44LandReadback";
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
        for (uint32_t y = 0u; y < h; ++y) {
            std::memcpy(outPixels.data() + static_cast<size_t>(y) * w, srcBytes + static_cast<size_t>(y) * rowPitch, static_cast<size_t>(w) * 4u);
        }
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

    bool MakeColorDepthTargets(uint32_t w, uint32_t h, const char* name, RHI::RHITexture& col, RHI::RHITexture& dep) {
        auto cDesc = RHI::RHITextureDesc::RenderTarget2D(w, h, RHI::RHITextureFormat::RGBA8_UNORM, name);
        cDesc.Usage = RHI::RHITextureUsage::ColorAttachment | RHI::RHITextureUsage::ShaderResource | RHI::RHITextureUsage::CopySource;
        auto dDesc = RHI::RHITextureDesc::DepthStencil2D(w, h, RHI::RHITextureFormat::D32_FLOAT, name);
        return col.Init(cDesc) && dep.Init(dDesc);
    }

    // -------------------------------------------------------------------------
    // CPU Subtests
    // -------------------------------------------------------------------------
    bool TestBorderLockedTileCDAGZeroCracks() {
        bool ok = true;
        constexpr uint32_t kGrid = 33u;
        constexpr float kSpacing = 2.0f;
        const float span = static_cast<float>(kGrid - 1u) * kSpacing;

        StaticClusterDAGData dags[2][2]{};
        VirtualGeometryPageData vpags[2][2]{};
        std::vector<uint8_t> cbvhs[2][2]{};
        for (int32_t tz = 0; tz < 2; ++tz) {
            for (int32_t tx = 0; tx < 2; ++tx) {
                std::vector<uint8_t> lockMask;
                KiteMeshSource src = MakeTerrainTileSource(tx, tz, kGrid, kSpacing, 1.0f, &lockMask);
                std::string err;
                const bool built = ProceduralVirtualGeometryRegistry::BuildBorderLockedTerrainTileDAG(
                    src, kGrid, kGrid, kStaticClusterDAGDefaultQuantizeStepShift,
                    dags[tz][tx], vpags[tz][tx], cbvhs[tz][tx], nullptr, &err, &lockMask);
                ok &= Check(built && !dags[tz][tx].Empty() && !vpags[tz][tx].Empty(),
                            "Border-locked terrain tile build failed: " + err);
                ok &= Check(dags[tz][tx].QuantizeStepShift == dags[0][0].QuantizeStepShift,
                            "All terrain tiles must share consistent QuantizeStepShift");
                ok &= Check(src.Indices.size() / 3u == (kGrid - 1u) * (kGrid - 1u) * 2u,
                            "Nanite Landscape tile must contain 0 skirt triangles");
            }
        }

        uint32_t matchX = 0u, matchZ = 0u;
        float deltaX = 1.0f, deltaZ = 1.0f;
        const bool seamXOk = ProceduralVirtualGeometryRegistry::VerifyAdjacentTileBorderSeam(
            dags[0][0], glm::dvec3(0.0), dags[0][1], glm::dvec3(span, 0.0, 0.0),
            true, matchX, deltaX);
        const bool seamZOk = ProceduralVirtualGeometryRegistry::VerifyAdjacentTileBorderSeam(
            dags[0][0], glm::dvec3(0.0), dags[1][0], glm::dvec3(0.0, 0.0, span),
            false, matchZ, deltaZ);
        ok &= Check(seamXOk && matchX >= kGrid && deltaX <= 0.002f,
                    "Adjacent X border seam crack detected: matched=" + std::to_string(matchX) + ", delta=" + std::to_string(deltaX));
        ok &= Check(seamZOk && matchZ >= kGrid && deltaZ <= 0.002f,
                    "Adjacent Z border seam crack detected: matched=" + std::to_string(matchZ) + ", delta=" + std::to_string(deltaZ));

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: Border-locked 2x2 CDAG/VPAG zero inter-tile cracks (matchedX="
                  << matchX << ", deltaX=" << deltaX << "m, matchedZ=" << matchZ << ", deltaZ=" << deltaZ << "m)\n";
        return ok;
    }

    bool TestVirtualSplatPagePoolAndDualShader() {
        bool ok = true;
        VirtualSplatPagePool pool;
        VirtualSplatPagePoolDesc desc{};
        desc.IndirectionWidth = 64u;
        desc.IndirectionHeight = 64u;
        desc.PhysicalSlotsPerAxis = 16u;
        desc.PageResolution = 32u;
        ok &= Check(pool.Init(desc), "VirtualSplatPagePool::Init failed");

        std::vector<uint8_t> sp0(32u * 32u * 4u, 0u);
        std::vector<uint8_t> sp1(32u * 32u * 4u, 0u);
        uint64_t tick = 1ull;
        for (int32_t tz = 0; tz < 64; ++tz) {
            for (int32_t tx = 0; tx < 64; ++tx) {
                sp0[0] = static_cast<uint8_t>(255u - (tx % 64u));
                sp0[1] = static_cast<uint8_t>(tx % 64u);
                sp1[0] = static_cast<uint8_t>(tz % 64u);
                ok &= Check(pool.UpsertPage(tx, tz, 1ull, 32u, sp0, sp1, tick++), "VirtualSplatPagePool::UpsertPage failed");
            }
        }
        const auto stats = pool.GetStats();
        ok &= Check(stats.LogicalTileCapacity == 4096u && stats.PhysicalSlotCapacity == 256u,
                    "VirtualSplatPagePool must support 4096 logical tiles and 256 physical slots");
        ok &= Check(stats.ResidentPageCount == 256u && stats.EvictionCount == (4096ull - 256ull),
                    "LRU eviction count mismatch (evicted=" + std::to_string(stats.EvictionCount) + ")");
        uint32_t sx = 0u, sy = 0u;
        ok &= Check(pool.LookupLogicalTile(63, 63, sx, sy) && !pool.LookupLogicalTile(0, 0, sx, sy),
                    "Latest tiles must remain resident while earliest LRU tiles evicted");
        ok &= Check(MemoryTelemetryRegistry::Get().GetDomainStats(MemoryDomain::VirtualSplatPool).CurrentBytes == stats.BackingBytes &&
                    stats.BackingBytes > 0ull,
                    "MemoryDomain::VirtualSplatPool gauge must match backing bytes");

        std::vector<uint8_t> layer0(16u * 16u * 4u, 180u);
        std::vector<uint8_t> layer1(16u * 16u * 4u, 90u);
        std::array<LayerAtlasInput, 2> inputs = {
            LayerAtlasInput{ 16u, 16u, &layer0 },
            LayerAtlasInput{ 16u, 16u, &layer1 }
        };
        std::vector<uint8_t> packedAtlas;
        uint32_t aw = 0u, ah = 0u;
        VirtualSplatPagePool::BuildLayer2DAtlasRGBA8(inputs, 16u, packedAtlas, aw, ah);
        ok &= Check(aw == 64u && ah == 32u && packedAtlas.size() == 64u * 32u * 4u,
                    "BuildLayer2DAtlasRGBA8 must pack 4x2 grid");
        pool.Shutdown();

        // Check MaterialGraph bindless eligibility for both Forward+ and Compute VisBuffer
        const MaterialGraphDocument mgDoc = BuildVirtualSplatMaterialGraph(false);
        MaterialGraphBindlessEligibility space9Elig{};
        MaterialGraphBindlessEligibility computeElig{};
        MaterialGraphDiagnostic diag{};
        ok &= Check(MaterialGraphHLSL::EvaluateBindlessEligibility(mgDoc, space9Elig, &diag) &&
                    space9Elig.Eligible && space9Elig.TextureCount == 6u,
                    "TerrainVirtualSplatBlend must be space9 bindless eligible with 6 Texture2D slots: " + space9Elig.Reason);
        ok &= Check(MaterialGraphHLSL::EvaluateBindlessComputeEligibility(mgDoc, computeElig, &diag) &&
                    computeElig.Eligible,
                    "TerrainVirtualSplatBlend must be VisBuffer compute eligible: " + computeElig.Reason);

        MaterialHLSLSource forwardHLSL{}, computeHLSL{};
        ok &= Check(MaterialGraphHLSL::Lower(mgDoc, forwardHLSL, &diag) &&
                    MaterialGraphHLSL::LowerBindlessCompute(mgDoc, computeHLSL, nullptr, &diag),
                    "TerrainVirtualSplatBlend must lower cleanly for both Forward+ and Compute VisBuffer: " + diag.Message);

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: VirtualSplatPagePool 4096-tile LRU (evicted="
                  << stats.EvictionCount << ") + TerrainVirtualSplatBlend dual eligibility\n";
        return ok;
    }

    struct MockM44HelperPlugin {
        inline static uint64_t s_Owner = 0ull;
        inline static const SDK::ProceduralGeometryService* s_ProcGeo = nullptr;
        static bool Start(const PluginRuntime::PluginHostApi* host) noexcept {
            s_Owner = host->owner_id;
            s_ProcGeo = static_cast<const SDK::ProceduralGeometryService*>(
                host->get_service(host->user_data, SDK::ProceduralGeometryServiceId,
                                  sizeof(SDK::ProceduralGeometryService)));
            return s_ProcGeo != nullptr;
        }
        static void Stop() noexcept {
            s_ProcGeo = nullptr;
            s_Owner = 0ull;
        }
    };

    bool TestDualModeSculptSwapCookerAndLinter(const std::filesystem::path& workDir) {
        bool ok = true;
        ProceduralVirtualGeometryRegistry::Get().ResetForTests();

        PluginRuntime::RegistrationRegistry registry;
        PluginServiceSession session(registry);
        std::string bindErr;
        ok &= Check(session.Bind(bindErr), "PluginServiceSession::Bind failed: " + bindErr);

        Scene scene;
        PluginRuntime::NativePlugin helperPlugin;
        {
            PluginRuntime::StaticModule mod{};
            mod.Descriptor = []() noexcept -> const PluginRuntime::PluginDescriptor* {
                static const PluginRuntime::PluginDescriptor desc{
                    sizeof(PluginRuntime::PluginDescriptor),
                    PluginRuntime::kPluginAbiVersion,
                    "kite.test.m44landhelper",
                    "MockM44LandHelper",
#ifdef NDEBUG
                    "Release",
#else
                    "Debug",
#endif
                    KiteRuntimeHost_SdkFingerprint(),
                    KiteRuntimeHost_ToolchainFingerprint()
                };
                return &desc;
            };
            mod.Start = &MockM44HelperPlugin::Start;
            mod.Stop = &MockM44HelperPlugin::Stop;
            PluginRuntime::LoadRequest req{};
            req.Expected.PluginId = "kite.test.m44landhelper";
            req.Expected.ModuleName = "MockM44LandHelper";
            req.Expected.Kind = Plugin::ModuleKind::Runtime;
            req.Expected.Product = Plugin::ProductKind::Runtime;
#ifdef NDEBUG
            req.Expected.Configuration = "Release";
#else
            req.Expected.Configuration = "Debug";
#endif
            req.Expected.SdkFingerprint = KiteRuntimeHost_SdkFingerprint();
            req.Expected.ToolchainFingerprint = KiteRuntimeHost_ToolchainFingerprint();
            session.Attach(req);
            std::string loadErr;
            ok &= Check(helperPlugin.LoadStatic(req, mod, registry, loadErr),
                        "LoadStatic helper plugin failed: " + loadErr);
        }

        const auto* procGeo = MockM44HelperPlugin::s_ProcGeo;
        const uint64_t kOwner = MockM44HelperPlugin::s_Owner;
        ok &= Check(procGeo && kOwner != 0ull && procGeo->RegisterVirtualGeometryTile &&
                    procGeo->UpdateVirtualSplatPage && procGeo->UnregisterVirtualGeometryTile,
                    "ProceduralGeometryService missing M44-B1.1 virtual geometry callbacks");
        if (!ok) {
            helperPlugin.Stop();
            session.Stop();
            return false;
        }
        std::vector<SDK::ProceduralVertexPOD> verts;
        std::vector<uint32_t> inds;
        const KiteMeshSource tileSrc = MakeTerrainTileSource(0, 0, 33u, 2.0f, 1.0f);
        verts.resize(tileSrc.Vertices.size());
        for (size_t i = 0u; i < tileSrc.Vertices.size(); ++i) {
            verts[i].Position[0] = tileSrc.Vertices[i].x; verts[i].Position[1] = tileSrc.Vertices[i].y; verts[i].Position[2] = tileSrc.Vertices[i].z;
            verts[i].Normal[0] = tileSrc.Normals[i].x; verts[i].Normal[1] = tileSrc.Normals[i].y; verts[i].Normal[2] = tileSrc.Normals[i].z;
            verts[i].Tangent[0] = 1.0f; verts[i].Tangent[3] = 1.0f;
            verts[i].TexCoord[0] = tileSrc.UVs[i].x; verts[i].TexCoord[1] = tileSrc.UVs[i].y;
            verts[i].Color[0] = verts[i].Color[1] = verts[i].Color[2] = verts[i].Color[3] = 1.0f;
        }
        inds = tileSrc.Indices;
        std::vector<uint8_t> lockMask = ProceduralVirtualGeometryRegistry::BuildPerimeterLockMask(33u, 33u);

        SDK::ProceduralVirtualGeometryTileDescPOD tileDesc{};
        tileDesc.StructSize = sizeof(tileDesc);
        tileDesc.Version = SDK::Version;
        tileDesc.TileId = 1001ull;
        tileDesc.ContentRevision = 1ull;
        tileDesc.Mode = SDK::ProceduralVirtualGeometryTileMode::PatchLODPreview;
        tileDesc.Flags = SDK::ProceduralVGTileFlagVisible | SDK::ProceduralVGTileFlagCastsShadows | SDK::ProceduralVGTileFlagBorderLocked;
        tileDesc.WorldOriginD[0] = 100352.0; tileDesc.WorldOriginD[2] = 100352.0;
        tileDesc.LocalBoundsMax[0] = 64.0f; tileDesc.LocalBoundsMax[1] = 10.0f; tileDesc.LocalBoundsMax[2] = 64.0f;
        tileDesc.QuantizeStepShift = kStaticClusterDAGDefaultQuantizeStepShift;
        tileDesc.GridWidth = 33u; tileDesc.GridDepth = 33u;
        tileDesc.InlineVertices = verts.data(); tileDesc.InlineVertexCount = static_cast<uint32_t>(verts.size());
        tileDesc.InlineIndices = inds.data(); tileDesc.InlineIndexCount = static_cast<uint32_t>(inds.size());
        tileDesc.LockedVertexMask = lockMask.data(); tileDesc.LockedVertexMaskCount = static_cast<uint32_t>(lockMask.size());

        ok &= Check(procGeo->RegisterVirtualGeometryTile(procGeo->User, kOwner, scene.GetInstanceId(), &tileDesc) == SDK::ProceduralGeometryStatus::Ok,
                    "RegisterVirtualGeometryTile(PatchLODPreview) failed");

        std::vector<uint8_t> sp0(32u * 32u * 4u, 255u), sp1(32u * 32u * 4u, 0u);
        SDK::ProceduralVirtualSplatPageDescPOD spDesc{};
        spDesc.StructSize = sizeof(spDesc); spDesc.Version = SDK::Version;
        spDesc.ContentRevision = 1ull; spDesc.PageResolution = 32u;
        spDesc.Splat0RGBA = sp0.data(); spDesc.Splat0ByteCount = sp0.size();
        spDesc.Splat1RGBA = sp1.data(); spDesc.Splat1ByteCount = sp1.size();
        ok &= Check(procGeo->UpdateVirtualSplatPage(procGeo->User, kOwner, scene.GetInstanceId(), &spDesc) == SDK::ProceduralGeometryStatus::Ok,
                    "UpdateVirtualSplatPage failed");

        std::vector<ResolvedVirtualGeometryTileOutput> synced;
        ProceduralVirtualGeometryRegistry::Get().SyncTiles(
            scene.ExtractExtensionVirtualGeometryTiles(), false, 0ull, synced);
        ok &= Check(synced.size() == 1u && synced[0].Mode == ExtensionVirtualGeometryTileMode::PatchLODPreview,
                    "Expected initial PatchLODPreview mode during live sculpt stroke");

        // End sculpt stroke -> transition to NaniteVirtualTile -> async JobSystem build -> atomic swap
        tileDesc.Mode = SDK::ProceduralVirtualGeometryTileMode::NaniteVirtualTile;
        tileDesc.ContentRevision = 2ull;
        ok &= Check(procGeo->RegisterVirtualGeometryTile(procGeo->User, kOwner, scene.GetInstanceId(), &tileDesc) == SDK::ProceduralGeometryStatus::Ok,
                    "RegisterVirtualGeometryTile(NaniteVirtualTile) failed");
        ProceduralVirtualGeometryRegistry::Get().SyncTiles(
            scene.ExtractExtensionVirtualGeometryTiles(), false, 0ull, synced);
        ProceduralVirtualGeometryRegistry::Get().FlushPendingAsyncBuildsForTest();
        ProceduralVirtualGeometryRegistry::Get().SyncTiles(
            scene.ExtractExtensionVirtualGeometryTiles(), false, 0ull, synced);
        const auto regStats = ProceduralVirtualGeometryRegistry::Get().GetStats();
        ok &= Check(synced.size() == 1u && synced[0].Mode == ExtensionVirtualGeometryTileMode::NaniteVirtualTile &&
                    synced[0].InMemoryVPAG && !synced[0].InMemoryVPAG->Empty() && regStats.AtomicSwapCount >= 1ull,
                    "Async sculpt rebuild must atomically swap tile into NaniteVirtualTile mode with VPAG");
        ok &= Check(procGeo->UnregisterVirtualGeometryTile(procGeo->User, kOwner, scene.GetInstanceId(), 1001ull) == SDK::ProceduralGeometryStatus::Ok,
                    "UnregisterVirtualGeometryTile failed");
        ProceduralVirtualGeometryRegistry::Get().ResetForTests();

        // Cooker per-tile VPAG + store-only KTPK v2 Strict VFS test
        const std::vector<uint8_t> ktdcTerr = BuildMockKTDC_Terrain(65u, 65u, 33u, 32u, 2.0f, 4u);
        ParsedTerrainKtdc parsedTerr{};
        std::string parseErr;
        ok &= Check(TerrainCooker::ParseKtdcTerrain(ktdcTerr, parsedTerr, &parseErr), "ParseKtdcTerrain failed: " + parseErr);

        const SHA256Digest naniteKey = TerrainCooker::ComputeTerrainNaniteProductKey(12345ull, "terrain/world.kiteterrain", SHA256Digest{}, SHA256Digest{});
        TerrainNaniteCookResult cookRes{};
        ok &= Check(TerrainCooker::CookTerrainNaniteTiles(parsedTerr, naniteKey, {}, cookRes) && cookRes.Success &&
                    cookRes.Tiles.size() == 4u,
                    "TerrainCooker::CookTerrainNaniteTiles must emit 4 border-locked tiles: " + cookRes.ErrorMessage);

        const std::filesystem::path pakPath = workDir / "m44_nanite_terrain.kitepak";
        PackageWriter writer;
        ok &= Check(writer.Begin(pakPath), "PackageWriter::Begin failed");
        for (const auto& tr : cookRes.Tiles) {
            ok &= Check(writer.AddData(tr.DerivedVfsPath, tr.CookedKitebinBytes.data(), tr.CookedKitebinBytes.size(),
                                       UUID(44001ull), static_cast<uint16_t>(AssetType::Mesh), false),
                        "PackageWriter::AddData store-only failed");
        }
        ok &= Check(writer.Finish(), "PackageWriter::Finish failed");

        ok &= Check(FileSystem::MountPackage(pakPath), "FileSystem::MountPackage failed");
        const bool prevStrict = FileSystem::IsStrictPackageMode();
        FileSystem::SetStrictPackageMode(true);
        if (!cookRes.Tiles.empty()) {
            VirtualGeometryOpenedStream vfsStream{};
            std::string openErr;
            ok &= Check(VirtualGeometryPageBuilder::OpenStreamFromFile(cookRes.Tiles[0].DerivedVfsPath, vfsStream, &openErr) &&
                        vfsStream.Directory.RootPageCount >= 1u,
                        "Strict VFS OpenStreamFromFile on cooked terrain tile failed: " + openErr);
        }
        FileSystem::SetStrictPackageMode(prevStrict);
        FileSystem::UnmountPackage();

        // AssetLinter G007 & G008 checks (positive + negative)
        const std::filesystem::path lintProjDir = workDir / "lint_proj";
        const std::filesystem::path lintAssetDir = lintProjDir / "assets";
        std::filesystem::create_directories(lintAssetDir / "derived" / "nanite");
        std::filesystem::create_directories(lintAssetDir / "materials");
        std::filesystem::create_directories(lintAssetDir / "scenes");
        {
            auto proj = std::make_shared<Project>();
            auto& cfg = proj->GetConfig();
            cfg.Name = "TestM44";
            cfg.AssetDirectory = "assets";
            cfg.StartScene = "scenes/main.kitescene";
            cfg.DefaultCookProfile = "Shipping";
            cfg.CookProfiles = { ProjectCookProfileConfig{"Development"}, ProjectCookProfileConfig{"Shipping"} };
            ok &= Check(ProjectSerializer(proj).Serialize(lintProjDir / "TestM44.kiteproj"),
                        "ProjectSerializer::Serialize TestM44.kiteproj failed");

            Scene lintScene;
            Entity meshEnt = lintScene.CreateEntity("BadMatMesh");
            meshEnt.AddComponent<TransformComponent>();
            meshEnt.AddComponent<MeshComponent>();
            auto& mc = meshEnt.AddComponent<MaterialComponent>();
            mc.AssetPath = "materials/bad_vsplat.kiteasset";
            mc.UseMaterialGraph = true;

            Entity terrEnt = lintScene.CreateEntity("BadTerrain");
            terrEnt.AddComponent<TransformComponent>();
            const std::string badTerrainPayload =
                "terrain-native-v2 33 33 33 32 0.01 0 -20 40 0.85 0.05 h:5465727261696e - "
                "h:7465727261696e5f6261642e6b6974657465727261696e h:" + HexEncodeStr("materials/bad_vsplat.kiteasset") +
                " 1 h:4c6179657230 - - - h:5465727261696e 0.25 1.0 0.0 0.4 0.5 0.3 0 90 -1000 1000";
            lintScene.StorePassiveSection(
                terrEnt,
                std::string("KitePlugin_") + HexEncodeStr("kite.terrain/Terrain"),
                { "      Schema: 2", "      Required: true", "      EntityReferences: false",
                  "      Payload: " + HexEncodeStr(badTerrainPayload) });
            ok &= Check(SceneSerializer(&lintScene).Serialize(lintAssetDir / "scenes" / "main.kitescene"),
                        "SceneSerializer::Serialize main.kitescene failed");
        }
        for (const auto& tr : cookRes.Tiles) {
            const std::filesystem::path outF = lintAssetDir / tr.DerivedVfsPath;
            std::ofstream ofs(outF, std::ios::binary | std::ios::trunc);
            ofs.write(reinterpret_cast<const char*>(tr.CookedKitebinBytes.data()), static_cast<std::streamsize>(tr.CookedKitebinBytes.size()));
        }
        {
            const std::filesystem::path badTerr = lintAssetDir / "terrain_bad.kiteterrain";
            const auto badBytes = BuildMockKTDC_Terrain(33u, 33u, 33u, 32u, 0.01f, 4u); // < 0.05 spacing triggers G007
            std::ofstream ofs(badTerr, std::ios::binary | std::ios::trunc);
            ofs.write(reinterpret_cast<const char*>(badBytes.data()), static_cast<std::streamsize>(badBytes.size()));
        }
        MaterialGraphDiagnostic matSaveDiag{};
        const bool savedMat = MaterialGraph::Save(
            lintAssetDir / "materials" / "bad_vsplat.kiteasset",
            BuildVirtualSplatMaterialGraph(true), &matSaveDiag);
        ok &= Check(savedMat, "MaterialGraph::Save bad_vsplat.kiteasset failed: " + matSaveDiag.Message);
        const AssetLintReport lintRep = AssetLinter::LintProject(lintProjDir / "TestM44.kiteproj");
        bool sawG007 = false, sawG008 = false;
        for (const auto& d : lintRep.Diagnostics) {
            if (d.Code == "G007" && d.Severity == CookGraphDiagnosticSeverity::Error) sawG007 = true;
            if (d.Code == "G008" && d.Severity == CookGraphDiagnosticSeverity::Error) sawG008 = true;
        }
        ok &= Check(sawG007 && sawG008,
                    "AssetLinter must detect negative G007 & G008 violations (sawG007=" +
                    std::to_string(sawG007 ? 1 : 0) + ", sawG008=" + std::to_string(sawG008 ? 1 : 0) +
                    "): " + lintRep.FormatText());

        scene.Clear();
        helperPlugin.Stop();
        session.Stop();

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " CPU: Dual-mode sculpt swap, TerrainCooker VPAG ("
                  << cookRes.Tiles.size() << " tiles), Strict VFS, and G007/G008 linter\n";
        return ok;
    }

    // -------------------------------------------------------------------------
    // GPU Subtests (Direct3D12 + Vulkan)
    // -------------------------------------------------------------------------
    bool BuildTileGPUMeshAndCBVH(
        RHISceneRenderer& renderer,
        const KiteMeshSource& src,
        const std::vector<uint8_t>& lockMask,
        uint64_t assetKey,
        std::shared_ptr<RHI::RHIMesh>& outMesh,
        std::shared_ptr<const VirtualGeometryPageData>& outVPAG,
        std::shared_ptr<const std::vector<uint8_t>>& outCBVH,
        std::shared_ptr<const StaticMeshletData>& outMeshlets) {
        StaticClusterDAGData dag{};
        auto vpag = std::make_shared<VirtualGeometryPageData>();
        auto cbvh = std::make_shared<std::vector<uint8_t>>();
        auto meshlets = std::make_shared<StaticMeshletData>();
        std::string err;
        if (!ProceduralVirtualGeometryRegistry::BuildBorderLockedTerrainTileDAG(
                src, 33u, 33u, kStaticClusterDAGDefaultQuantizeStepShift,
                dag, *vpag, *cbvh, meshlets.get(), &err, &lockMask)) {
            return false;
        }
        outMesh = RHI::RHIMesh::CreateFromRaw(src.Vertices, src.Indices, src.Normals, src.UVs, glm::vec4(1.0f), src.Name);
        if (!outMesh || !outMesh->IsValid()) return false;

        AssetGeometryAdmissionRequest req{};
        req.AssetKey = assetKey;
        req.AssetName = src.Name;
        req.FallbackMeshView = outMesh->CaptureView();
        req.OptionalMeshlets = meshlets.get();
        req.OptionalHierarchyData = cbvh->data();
        req.OptionalHierarchyBytes = cbvh->size();
        const ArenaGeometryHandle h = renderer.GetGeometryArena()->AdmitAssetGeneration(req, nullptr, nullptr);
        outVPAG = std::move(vpag);
        outCBVH = std::move(cbvh);
        outMeshlets = std::move(meshlets);
        return h.Valid && h.HasHierarchy;
    }

    bool TestNaniteLandscapeVisAndVSMZeroCracksGPU(RHI::RHIDevice& device, const char* tag) {
        bool ok = true;
        ScopedSceneRenderer scoped{ &device };
        if (!Check(scoped.Ren.Init(device, false), std::string(tag) + ": renderer Init failed")) return false;
        auto& renderer = scoped.Ren;

        RenderWorld world{};
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.45f, 1.0f, 0.35f));
        sun.Color = { 1.0f, 0.98f, 0.94f };
        sun.Intensity = 2.6f;
        sun.AmbientIntensity = 0.25f;
        sun.CastsShadows = true;
        world.DirectionalLight = sun;

        RHI::RHIMaterialDesc matDesc{};
        matDesc.Name = "M44TerrSolid";
        matDesc.ShadingModel = RHI::RHIShadingModel::SolidColor;
        matDesc.BaseColor = { 0.42f, 0.64f, 0.34f, 1.0f };
        matDesc.Roughness = 0.85f;
        matDesc.Metallic = 0.0f;
        auto mat = std::make_shared<RHI::RHIMaterial>(matDesc);

        constexpr uint32_t kGrid = 33u;
        constexpr float kSpacing = 1.0f;
        const float span = static_cast<float>(kGrid - 1u) * kSpacing;

        std::vector<std::shared_ptr<RHI::RHIMesh>> keepMeshes;
        for (int32_t tz = 0; tz < 2; ++tz) {
            for (int32_t tx = 0; tx < 2; ++tx) {
                std::vector<uint8_t> lockMask;
                KiteMeshSource src = MakeTerrainTileSource(tx, tz, kGrid, kSpacing, 0.6f, &lockMask);
                std::shared_ptr<RHI::RHIMesh> mesh;
                std::shared_ptr<const VirtualGeometryPageData> vpag;
                std::shared_ptr<const std::vector<uint8_t>> cbvh;
                std::shared_ptr<const StaticMeshletData> meshlets;
                const uint64_t key = 88000ull + static_cast<uint64_t>(tz * 2 + tx);
                ok &= Check(BuildTileGPUMeshAndCBVH(renderer, src, lockMask, key, mesh, vpag, cbvh, meshlets),
                            std::string(tag) + ": BuildTileGPUMeshAndCBVH failed");
                if (!ok) return false;
                keepMeshes.push_back(mesh);

                RenderMeshInstance inst{};
                inst.EntityID = static_cast<uint32_t>(10 + tz * 2 + tx);
                inst.StableUUID = inst.EntityID;
                inst.CastsShadows = true;
                inst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(static_cast<float>(tx) * span - span, 0.0f, static_cast<float>(tz) * span - span));
                inst.PrevWorldTransform = inst.WorldTransform;
                RenderMeshRecord rec{};
                rec.MeshURI = "nanite_tile://" + std::to_string(key);
                rec.NativeMesh = mesh;
                rec.NativeView = mesh->CaptureView();
                rec.OptionalMeshlets = meshlets;
                rec.CBVHBlob = cbvh;
                rec.InMemoryVPAG = vpag;
                rec.ProceduralAssetKey = key;
                rec.ProceduralContentRevision = 1ull;
                RenderMaterialRecord mt{};
                mt.RHIMaterialAsset = mat;
                mt.PatternMode = 3;
                mt.AlbedoColor = matDesc.BaseColor;
                mt.Roughness = matDesc.Roughness;
                world.EmplaceMeshInstance(inst, std::move(rec), std::move(mt));
            }
        }

        constexpr uint32_t kW = 256u, kH = 256u;
        RHI::RHITexture col, dep;
        ok &= Check(MakeColorDepthTargets(kW, kH, "M44LandVSM", col, dep), std::string(tag) + ": target Init failed");

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, 1.0f, 0.1f, 300.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 18.0f, 22.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(0.0f, 18.0f, 22.0f));

        SceneRenderSettings settings = TestSupport::MakeMinimalRenderSettings();
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        settings.NaniteSWThresholdPx = 4.0f;
        settings.EnableBindlessMaterials = true;
        settings.EnableVirtualGeometryStreaming = true;
        settings.VirtualGeometryPoolBudgetMB = 64u;
        settings.EnableShadows = true;
        settings.EnableVirtualShadowMaps = true;

        for (uint32_t f = 0u; f < 6u; ++f) {
            renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, f == 0u);
            device.WaitIdle();
            ok &= Check(renderer.WasLastRenderSuccessful(), std::string(tag) + ": RenderWorldView failed");
        }

        std::vector<uint32_t> px;
        ok &= Check(ReadbackRGBA8Texture(device, col, px), std::string(tag) + ": readback failed");
        uint32_t seamBandDark = 0u, centerLit = 0u;
        for (uint32_t y = kH / 2u - 16u; y < kH / 2u + 16u; ++y) {
            for (uint32_t x = kW / 2u - 16u; x < kW / 2u + 16u; ++x) {
                const uint32_t c = px[static_cast<size_t>(y) * kW + x];
                const uint32_t sum = (c & 0xFFu) + ((c >> 8u) & 0xFFu) + ((c >> 16u) & 0xFFu);
                if (sum <= 8u) ++seamBandDark;
                else ++centerLit;
            }
        }
        ok &= Check(centerLit >= 900u && seamBandDark == 0u,
                    std::string(tag) + ": expected crack-free 2x2 Nanite seam (lit=" + std::to_string(centerLit) +
                    ", darkSeam=" + std::to_string(seamBandDark) + ")");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " " << tag << ": 2x2 Nanite Landscape VisBuffer+VSM zero cracks (centerLit="
                  << centerLit << ", cracks=" << seamBandDark << ")\n";
        return ok;
    }

    bool TestVirtualSplatVisBufferVsForwardParityGPU(RHI::RHIDevice& device, const char* tag) {
        bool ok = true;
        ScopedSceneRenderer scoped{ &device };
        if (!Check(scoped.Ren.Init(device, false), std::string(tag) + ": parity renderer Init failed")) return false;
        auto& renderer = scoped.Ren;

        const MaterialGraphDocument doc = BuildVirtualSplatMaterialGraph(false);
        static constexpr const char* kMatUri = "materials/m44_virtual_splat_parity.kiteasset";
        struct MatCleanup {
            CustomProgramCache& Cache;
            ~MatCleanup() { Cache.ClearPublishedMaterialGraph(kMatUri); }
        } matCleanup{ renderer.GetCustomProgramCache() };
        renderer.GetCustomProgramCache().SetPublishedMaterialGraph(kMatUri, doc);

        // Prepare VirtualSplatPagePool + 4x2 layer 2D atlases
        auto& pool = VirtualSplatPagePool::Get();
        pool.Init({ 64u, 64u, 16u, 32u });
        std::vector<uint8_t> sp0(32u * 32u * 4u, 0u), sp1(32u * 32u * 4u, 0u);
        for (uint32_t py = 0u; py < 32u; ++py) {
            for (uint32_t px = 0u; px < 32u; ++px) {
                const size_t o = (static_cast<size_t>(py) * 32u + px) * 4u;
                sp0[o + 0u] = static_cast<uint8_t>((px < 16u) ? 220u : 40u);
                sp0[o + 1u] = static_cast<uint8_t>((px >= 16u) ? 200u : 35u);
                sp0[o + 2u] = static_cast<uint8_t>((py >= 16u) ? 180u : 0u);
            }
        }
        pool.UpsertPage(0, 0, 1ull, 32u, sp0, sp1, 1ull);
        pool.UploadDirtyToGPU(true, device.GetEpoch());

        auto makeAtlasTex = [&](std::span<const LayerAtlasInput> inputs, bool srgb, const char* dbg) {
            std::vector<uint8_t> rgba;
            uint32_t aw = 0u, ah = 0u;
            VirtualSplatPagePool::BuildLayer2DAtlasRGBA8(inputs, 32u, rgba, aw, ah);
            RHI::RHITextureDesc td{};
            td.Width = aw; td.Height = ah; td.MipLevels = 1u;
            td.Format = srgb ? RHI::RHITextureFormat::RGBA8_SRGB : RHI::RHITextureFormat::RGBA8_UNORM;
            td.Usage = RHI::RHITextureUsage::ShaderResource;
            td.DebugName = dbg;
            auto tex = std::make_shared<RHI::RHITexture>();
            if (!tex->Init(td)) return std::shared_ptr<RHI::RHITexture>{};
            const uint32_t rp = RHI::ComputeTextureRowPitchBytes(td.Format, aw);
            const uint64_t sb = RHI::ComputeTextureSliceSizeBytes(td.Format, aw, ah);
            nri::TextureSubresourceUploadDesc sub{};
            sub.slices = rgba.data();
            sub.sliceNum = 1u;
            sub.rowPitch = rp;
            sub.slicePitch = static_cast<uint32_t>(sb);
            nri::TextureUploadDesc up{};
            up.texture = tex->GetNative();
            up.subresources = &sub;
            up.planes = nri::PlaneBits::COLOR;
            up.after = { nri::AccessBits::SHADER_RESOURCE, nri::Layout::SHADER_RESOURCE, nri::StageBits::ALL };
            (void)device.UploadData(&up, 1u, nullptr, 0u);
            return tex;
        };

        std::vector<uint8_t> l0Alb(16u * 16u * 4u), l1Alb(16u * 16u * 4u), l2Alb(16u * 16u * 4u);
        for (size_t i = 0u; i < 16u * 16u; ++i) {
            l0Alb[i * 4u + 0u] = 72u; l0Alb[i * 4u + 1u] = 152u; l0Alb[i * 4u + 2u] = 64u; l0Alb[i * 4u + 3u] = 255u;
            l1Alb[i * 4u + 0u] = 165u; l1Alb[i * 4u + 1u] = 115u; l1Alb[i * 4u + 2u] = 75u; l1Alb[i * 4u + 3u] = 255u;
            l2Alb[i * 4u + 0u] = 128u; l2Alb[i * 4u + 1u] = 132u; l2Alb[i * 4u + 2u] = 142u; l2Alb[i * 4u + 3u] = 255u;
        }
        std::vector<uint8_t> nrmFlat(16u * 16u * 4u), ormData(16u * 16u * 4u);
        for (size_t i = 0u; i < 16u * 16u; ++i) {
            nrmFlat[i * 4u + 0u] = 128u; nrmFlat[i * 4u + 1u] = 128u; nrmFlat[i * 4u + 2u] = 255u; nrmFlat[i * 4u + 3u] = 255u;
            ormData[i * 4u + 0u] = 240u; ormData[i * 4u + 1u] = 190u; ormData[i * 4u + 2u] = 0u; ormData[i * 4u + 3u] = 140u;
        }
        std::array<LayerAtlasInput, 3> albIn = { LayerAtlasInput{16u, 16u, &l0Alb}, LayerAtlasInput{16u, 16u, &l1Alb}, LayerAtlasInput{16u, 16u, &l2Alb} };
        std::array<LayerAtlasInput, 3> nrmIn = { LayerAtlasInput{16u, 16u, &nrmFlat}, LayerAtlasInput{16u, 16u, &nrmFlat}, LayerAtlasInput{16u, 16u, &nrmFlat} };
        std::array<LayerAtlasInput, 3> ormIn = { LayerAtlasInput{16u, 16u, &ormData}, LayerAtlasInput{16u, 16u, &ormData}, LayerAtlasInput{16u, 16u, &ormData} };
        auto albAtlas = makeAtlasTex(albIn, true, "M44LayerAlbAtlas");
        auto nrmAtlas = makeAtlasTex(nrmIn, false, "M44LayerNrmAtlas");
        auto ormAtlas = makeAtlasTex(ormIn, false, "M44LayerOrmAtlas");

        std::vector<uint8_t> lockMask;
        KiteMeshSource src = MakeTerrainTileSource(0, 0, 33u, 1.0f, 1.5f, &lockMask);
        std::shared_ptr<RHI::RHIMesh> mesh;
        std::shared_ptr<const VirtualGeometryPageData> vpag;
        std::shared_ptr<const std::vector<uint8_t>> cbvh;
        std::shared_ptr<const StaticMeshletData> meshlets;
        ok &= Check(BuildTileGPUMeshAndCBVH(renderer, src, lockMask, 99001ull, mesh, vpag, cbvh, meshlets),
                    std::string(tag) + ": parity tile mesh/CBVH build failed");
        if (!ok) return false;

        RenderWorld world{};
        RenderDirectionalLight sun{};
        sun.Direction = glm::normalize(glm::vec3(0.4f, 0.85f, 0.35f));
        sun.Color = { 1.0f, 0.96f, 0.92f };
        sun.Intensity = 2.4f;
        sun.AmbientIntensity = 0.28f;
        sun.CastsShadows = false;
        world.DirectionalLight = sun;

        RenderMeshInstance inst{};
        inst.EntityID = 501u; inst.StableUUID = 501ull; inst.CastsShadows = false;
        inst.WorldTransform = glm::translate(glm::mat4(1.0f), glm::vec3(-16.0f, 0.0f, -16.0f));
        inst.PrevWorldTransform = inst.WorldTransform;
        RenderMeshRecord rec{};
        rec.MeshURI = "nanite_tile://parity/0";
        rec.NativeMesh = mesh;
        rec.NativeView = mesh->CaptureView();
        rec.OptionalMeshlets = meshlets;
        rec.CBVHBlob = cbvh;
        rec.ProceduralAssetKey = 99001ull;

        RenderMaterialRecord matRec{};
        matRec.UseMaterialGraph = true;
        matRec.MaterialPath = kMatUri;
        matRec.ProceduralTextureOverrides = {
            { "SplatAtlas0", pool.GetSplatAtlas0Texture(), 1ull },
            { "SplatAtlas1", pool.GetSplatAtlas1Texture(), 1ull },
            { "SplatIndirection", pool.GetIndirectionTexture(), 1ull },
            { "LayerAlbedoAtlas", albAtlas, 1ull },
            { "LayerNormalAtlas", nrmAtlas, 1ull },
            { "LayerORMAtlas", ormAtlas, 1ull }
        };
        world.EmplaceMeshInstance(inst, std::move(rec), std::move(matRec));

        constexpr uint32_t kW = 256u, kH = 256u;
        RHI::RHITexture col, dep;
        ok &= Check(MakeColorDepthTargets(kW, kH, "M44SplatParity", col, dep), std::string(tag) + ": parity targets failed");

        PerspectiveCamera cam;
        cam.SetPerspective(55.0f, 1.0f, 0.1f, 300.0f);
        cam.SetViewMatrix(glm::lookAt(glm::vec3(0.0f, 14.0f, 18.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)), glm::vec3(0.0f, 14.0f, 18.0f));

        SceneRenderSettings settings{};
        settings.EnableClusteredLighting = true;
        settings.EnableBindlessMaterials = true;
        settings.EnableShadows = false;
        settings.EnableSkybox = false;
        settings.EnableGTAO = false;
        settings.EnableSSR = false;
        settings.EnableBloom = false;
        settings.EnableTAA = false;
        settings.EnableFXAA = false;
        settings.EnableToneMapping = false;

        std::vector<uint32_t> visPx, fwdPx;
        settings.GeometryRouteMode = GeometryVisibilityMode::VisibilityIndexed;
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, true);
        device.WaitIdle();
        ok &= Check(renderer.WasLastRenderSuccessful() && ReadbackRGBA8Texture(device, col, visPx),
                    std::string(tag) + ": VisBuffer render/readback failed");

        settings.GeometryRouteMode = GeometryVisibilityMode::CPUForward;
        renderer.RenderWorldView(world, cam, &col, &dep, settings, nullptr, {}, true);
        device.WaitIdle();
        ok &= Check(renderer.WasLastRenderSuccessful() && ReadbackRGBA8Texture(device, col, fwdPx),
                    std::string(tag) + ": CPUForward render/readback failed");

        const double psnr = ComputeImagePSNR(visPx, fwdPx);
        ok &= Check(psnr >= 40.0,
                    std::string(tag) + ": TerrainVirtualSplatBlend VisBuffer vs Forward+ PSNR < 40 dB (got " + std::to_string(psnr) + " dB)");

        std::cout << (ok ? "[PASS]" : "[FAIL]") << " " << tag << ": TerrainVirtualSplatBlend VisBuffer vs Forward+ PSNR="
                  << psnr << " dB (>=40 dB)\n";
        return ok;
    }

    bool RunGPUBackend(RHI::RHIType backend) {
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
                ProceduralVirtualGeometryRegistry::Get().ResetForTests();
                VirtualSplatPagePool::Get().Shutdown();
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
        ok &= TestNaniteLandscapeVisAndVSMZeroCracksGPU(device, tag);
        ok &= TestVirtualSplatVisBufferVsForwardParityGPU(device, tag);
        const uint64_t valAfter = RHI::GetRHIValidationErrorCount();
        ok &= Check(valAfter == valBefore,
                    std::string(tag) + ": validation errors detected (" + std::to_string(valAfter - valBefore) + ")");
        return ok;
    }
} // namespace

int main(int argc, char** argv) {
    bool runCPU = true, runGPU = true;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--cpu-only") { runCPU = true; runGPU = false; }
        else if (arg == "--gpu") { runCPU = false; runGPU = true; }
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
        std::filesystem::temp_directory_path() / "kite_m44_b22_nanite_landscape";
    std::error_code ec;
    std::filesystem::remove_all(workDir, ec);
    std::filesystem::create_directories(workDir, ec);

    bool ok = true;
    if (runCPU) {
        ok &= TestBorderLockedTileCDAGZeroCracks();
        ok &= TestVirtualSplatPagePoolAndDualShader();
        ok &= TestDualModeSculptSwapCookerAndLinter(workDir);
    }
    if (ok && runGPU) {
        ok &= RunGPUBackend(RHI::RHIType::Direct3D12);
        ok &= RunGPUBackend(RHI::RHIType::Vulkan);
    }

    std::filesystem::remove_all(workDir, ec);
    subsystems.ShutdownAll();
    MemoryTelemetryRegistry::Get().Shutdown();

    std::cout << (ok ? "=== KiteM44NaniteLandscapeTests PASSED ===\n"
                     : "=== KiteM44NaniteLandscapeTests FAILED ===\n");
    return ok ? 0 : 1;
}
