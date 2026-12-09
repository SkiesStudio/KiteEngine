#include "ClipmapRingMesh.hpp"
#include <algorithm>
#include <cmath>
#include <vector>

namespace Kite::Passes {

    namespace {

        void AppendGridSubmesh(uint32_t quads,
                               bool hollowCenter,
                               std::vector<RHI::RHIVertex3D>& ioVerts,
                               std::vector<uint32_t>& ioIndices,
                               uint32_t& outFirstIndex,
                               uint32_t& outIndexCount) {
            const uint32_t rowStride = quads + 1u;
            const uint32_t baseVert = static_cast<uint32_t>(ioVerts.size());
            outFirstIndex = static_cast<uint32_t>(ioIndices.size());

            const uint32_t q1 = quads / 4u;
            const uint32_t q3 = (quads * 3u) / 4u;

            for (uint32_t z = 0u; z <= quads; ++z) {
                const float tz = static_cast<float>(z) / static_cast<float>(quads);
                const float uz = tz * 2.0f - 1.0f;
                for (uint32_t x = 0u; x <= quads; ++x) {
                    const float tx = static_cast<float>(x) / static_cast<float>(quads);
                    const float ux = tx * 2.0f - 1.0f;
                    const float ringRadius = std::max(std::abs(ux), std::abs(uz));
                    // Color.r encodes smooth outer-band vertex morph eligibility (0 inside, 1 on outer fringe).
                    const float morphMask = std::clamp((ringRadius - 0.65f) / 0.35f, 0.0f, 1.0f);

                    RHI::RHIVertex3D v{};
                    v.Position = { ux, 0.0f, uz };
                    v.Normal   = { 0.0f, 1.0f, 0.0f };
                    v.Tangent  = { 1.0f, 0.0f, 0.0f, 1.0f };
                    v.TexCoord = { tx, tz };
                    v.Color    = { morphMask, 0.0f, 0.0f, 1.0f };
                    ioVerts.push_back(v);
                }
            }

            const uint32_t holePad = (quads >= 16u) ? 1u : 0u;
            for (uint32_t z = 0u; z < quads; ++z) {
                for (uint32_t x = 0u; x < quads; ++x) {
                    if (hollowCenter && x >= (q1 + holePad) && x < (q3 - holePad) &&
                        z >= (q1 + holePad) && z < (q3 - holePad)) {
                        continue;
                    }
                    const uint32_t i00 = baseVert + z * rowStride + x;
                    const uint32_t i10 = i00 + 1u;
                    const uint32_t i01 = i00 + rowStride;
                    const uint32_t i11 = i01 + 1u;
                    ioIndices.push_back(i00);
                    ioIndices.push_back(i01);
                    ioIndices.push_back(i10);
                    ioIndices.push_back(i10);
                    ioIndices.push_back(i01);
                    ioIndices.push_back(i11);
                }
            }

            // Downward outer perimeter skirts (Normal.y = -1.0 flags skirt drop in TerrainHeightfieldVis.hlsl)
            // preventing micro-cracks at coarser LOD ring borders.
            const uint32_t skirtStartVert = static_cast<uint32_t>(ioVerts.size());
            for (uint32_t z = 0u; z <= quads; ++z) {
                for (uint32_t x = 0u; x <= quads; ++x) {
                    const bool onOuterBorder = (x == 0u || x == quads || z == 0u || z == quads);
                    if (!onOuterBorder) continue;
                    RHI::RHIVertex3D sv = ioVerts[baseVert + z * rowStride + x];
                    sv.Normal = { 0.0f, -1.0f, 0.0f };
                    ioVerts.push_back(sv);
                }
            }
            auto findBorderSkirtVert = [&](uint32_t bx, uint32_t bz) -> uint32_t {
                uint32_t offset = 0u;
                for (uint32_t z = 0u; z <= quads; ++z) {
                    for (uint32_t x = 0u; x <= quads; ++x) {
                        if (x == 0u || x == quads || z == 0u || z == quads) {
                            if (x == bx && z == bz) return skirtStartVert + offset;
                            ++offset;
                        }
                    }
                }
                return skirtStartVert;
            };
            auto addSkirtQuad = [&](uint32_t ax, uint32_t az, uint32_t bx, uint32_t bz) {
                const uint32_t tA = baseVert + az * rowStride + ax;
                const uint32_t tB = baseVert + bz * rowStride + bx;
                const uint32_t bA = findBorderSkirtVert(ax, az);
                const uint32_t bB = findBorderSkirtVert(bx, bz);
                ioIndices.push_back(tA); ioIndices.push_back(bA); ioIndices.push_back(tB);
                ioIndices.push_back(tB); ioIndices.push_back(bA); ioIndices.push_back(bB);
            };
            for (uint32_t x = 0u; x < quads; ++x) {
                addSkirtQuad(x, 0u, x + 1u, 0u);
                addSkirtQuad(x + 1u, quads, x, quads);
            }
            for (uint32_t z = 0u; z < quads; ++z) {
                addSkirtQuad(quads, z, quads, z + 1u);
                addSkirtQuad(0u, z + 1u, 0u, z);
            }

            outIndexCount = static_cast<uint32_t>(ioIndices.size()) - outFirstIndex;
        }

    } // namespace

    bool ClipmapRingMesh::Init(uint32_t gridQuads) {
        Shutdown();
        m_GridQuads = std::clamp((gridQuads / 4u) * 4u, 16u, 128u);

        std::vector<RHI::RHIVertex3D> verts;
        std::vector<uint32_t> indices;
        verts.reserve(2u * (m_GridQuads + 1u) * (m_GridQuads + 1u) + 8u * m_GridQuads);
        indices.reserve(2u * m_GridQuads * m_GridQuads * 6u + 48u * m_GridQuads);

        AppendGridSubmesh(m_GridQuads, false, verts, indices, m_CenterFirstIndex, m_CenterIndexCount);
        AppendGridSubmesh(m_GridQuads, true,  verts, indices, m_OuterRingFirstIndex, m_OuterRingIndexCount);

        m_Mesh = std::make_shared<RHI::RHIMesh>();
        if (!m_Mesh->Init(verts, indices, "TerrainClipmapRingMesh")) {
            Shutdown();
            return false;
        }
        m_MeshView = m_Mesh->CaptureView();
        m_GPUBufferBytes = static_cast<uint64_t>(verts.size()) * sizeof(RHI::RHIVertex3D) +
                           static_cast<uint64_t>(indices.size()) * sizeof(uint32_t);
        return IsValid();
    }

    void ClipmapRingMesh::Shutdown() {
        m_MeshView.reset();
        m_Mesh.reset();
        m_CenterFirstIndex = 0u;
        m_CenterIndexCount = 0u;
        m_OuterRingFirstIndex = 0u;
        m_OuterRingIndexCount = 0u;
        m_GPUBufferBytes = 0ull;
    }

    bool ClipmapRingMesh::IsValid() const noexcept {
        return m_MeshView && m_MeshView->IsValid() && m_CenterIndexCount > 0u && m_OuterRingIndexCount > 0u;
    }

    uint64_t ClipmapRingMesh::GetGPUBufferBytes() const noexcept {
        return m_GPUBufferBytes;
    }

    void ClipmapRingMesh::BuildRingInstances(const RenderTerrainClipmap& clipmap,
                                             const ViewContext& view,
                                             std::vector<ClipmapRingInstance>& outRings) const {
        outRings.clear();
        if (!IsValid() || (clipmap.Flags & RenderTerrainClipmapFlagVisible) == 0u) {
            return;
        }

        const uint32_t ringCount = std::clamp(clipmap.ClipmapRings, 1u, 16u);
        const auto& cam = view.GetInput().Camera;
        const auto& viewIn = view.GetInput();
        const glm::vec3 camRelPos = viewIn.Camera.MakeRelativeToOrigin(viewIn.ViewOriginD).GetPosition();
        const glm::dvec2 camWorldXZD =
            glm::dvec2(viewIn.ViewOriginD.x, viewIn.ViewOriginD.z) +
            glm::dvec2(camRelPos.x, camRelPos.z);

        const float baseCell = std::max(0.125f, clipmap.BaseCellMeters);
        const float halfQuads = static_cast<float>(m_GridQuads) * 0.5f;
        const float ring0Extent = std::max(baseCell * halfQuads, 16.0f);

        const glm::vec2 atlasMinXZ(clipmap.Position.x, clipmap.Position.z);
        const glm::vec2 atlasMaxXZ = atlasMinXZ + glm::vec2(clipmap.BoundsMax.x, clipmap.BoundsMax.z);

        outRings.reserve(ringCount);
        for (uint32_t r = 0u; r < ringCount; ++r) {
            const float scale = std::ldexp(1.0f, static_cast<int>(r));
            const float ringExtent = ring0Extent * scale;
            const float cellMeters = (2.0f * ringExtent) / static_cast<float>(m_GridQuads);
            const double snapQuantumD = static_cast<double>(cellMeters) * 2.0;

            const double snappedWX = std::floor(camWorldXZD.x / snapQuantumD + 0.5) * snapQuantumD;
            const double snappedWZ = std::floor(camWorldXZD.y / snapQuantumD + 0.5) * snapQuantumD;
            const glm::vec2 ringOriginRel(
                static_cast<float>(snappedWX - viewIn.ViewOriginD.x),
                static_cast<float>(snappedWZ - viewIn.ViewOriginD.z));

            const glm::vec2 ringMin = ringOriginRel - glm::vec2(ringExtent);
            const glm::vec2 ringMax = ringOriginRel + glm::vec2(ringExtent);
            if (ringMax.x < atlasMinXZ.x || ringMin.x > atlasMaxXZ.x ||
                ringMax.y < atlasMinXZ.y || ringMin.y > atlasMaxXZ.y) {
                continue;
            }

            ClipmapRingInstance inst{};
            inst.RingOriginRelXZ = ringOriginRel;
            inst.RingCellMeters = cellMeters;
            inst.RingExtentMeters = ringExtent;
            inst.InnerHoleExtentMeters = (r == 0u) ? 0.0f : (ringExtent * 0.5f);
            inst.RingIndex = r;
            inst.GeomorphStartMeters = ringExtent * 0.68f;
            inst.GeomorphEndMeters = ringExtent * 0.96f;
            inst.FirstIndex = (r == 0u) ? m_CenterFirstIndex : m_OuterRingFirstIndex;
            inst.IndexCount = (r == 0u) ? m_CenterIndexCount : m_OuterRingIndexCount;
            outRings.push_back(inst);

            if (ringExtent >= clipmap.ClipmapRadiusMeters) {
                break;
            }
        }
        (void)cam;
    }

} // namespace Kite::Passes
