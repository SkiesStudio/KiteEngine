#include "PhysicsSceneInternal.hpp"

#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace Kite {
    using namespace PhysicsDetail;

    namespace {
        JPH::PhysicsMaterialList BuildStaticSurfaceMaterialList(std::span<const u32> surfaceTagIds,
                                                                f32 friction,
                                                                f32 restitution) {
            JPH::PhysicsMaterialList list;
            const size_t count = std::max<size_t>(1u, std::min<size_t>(255u, surfaceTagIds.size()));
            list.reserve(count);
            for (size_t i = 0; i < count; ++i) {
                const u32 tagId = (i < surfaceTagIds.size()) ? surfaceTagIds[i] : 0u;
                std::string resolvedTag = (tagId != 0u) ? SurfaceTagRegistry::Get().Resolve(tagId) : "Default";
                if (resolvedTag.empty()) resolvedTag = "Default";
                PhysicsMaterial mat{};
                mat.Name = resolvedTag;
                mat.SurfaceTag = resolvedTag;
                mat.Friction = std::max(0.0f, std::isfinite(friction) ? friction : 0.6f);
                mat.Restitution = std::clamp(std::isfinite(restitution) ? restitution : 0.0f, 0.0f, 1.0f);
                mat.Density = 1000.0f;
                list.emplace_back(new JoltDetail::KiteJoltMaterial(mat, 0u, tagId, false));
            }
            return list;
        }

        bool HasAnyHeightFieldHole(const StaticHeightFieldBodyDesc& desc) {
            if (desc.SampleCount < 2u || desc.HoleMask.empty()) return false;
            const size_t quadCount = static_cast<size_t>(desc.SampleCount - 1u) * (desc.SampleCount - 1u);
            const size_t checkCount = std::min(desc.HoleMask.size(), quadCount);
            for (size_t i = 0; i < checkCount; ++i) {
                if (desc.HoleMask[i] != 0u) return true;
            }
            return false;
        }

        JPH::ShapeRefC BuildStaticHeightFieldOrHoleShape(const StaticHeightFieldBodyDesc& desc, bool& outAllHoles) {
            outAllHoles = false;
            if (desc.SampleCount < 2u || desc.Heights.size() < static_cast<size_t>(desc.SampleCount) * desc.SampleCount) {
                return nullptr;
            }
            if (!IsFiniteVec3Local(desc.Scale) || desc.Scale.x <= 1e-4f || desc.Scale.y <= 1e-4f || desc.Scale.z <= 1e-4f) {
                return nullptr;
            }

            const JPH::PhysicsMaterialList materials = BuildStaticSurfaceMaterialList(
                desc.SurfaceTagIds, desc.Friction, desc.Restitution);
            const u32 n = desc.SampleCount;
            const u32 quads = n - 1u;
            const f32 activeEdgeCos = std::clamp(
                std::isfinite(desc.ActiveEdgeCosThreshold) ? desc.ActiveEdgeCosThreshold : 0.9659258f,
                0.0f,
                0.9999f);

            if (!HasAnyHeightFieldHole(desc)) {
                JPH::HeightFieldShapeSettings settings;
                settings.mOffset = JPH::Vec3(0.0f, 0.0f, 0.0f);
                settings.mScale = JPH::Vec3(desc.Scale.x, desc.Scale.y, desc.Scale.z);
                settings.mSampleCount = n;
                settings.mBlockSize = 2u;
                settings.mBitsPerSample = 8u;
                settings.mMinHeightValue = std::isfinite(desc.MinHeight) ? desc.MinHeight : -1000.0f;
                settings.mMaxHeightValue = (std::isfinite(desc.MaxHeight) && desc.MaxHeight > settings.mMinHeightValue)
                    ? desc.MaxHeight
                    : (settings.mMinHeightValue + 1.0f);
                settings.mMaterialsCapacity = static_cast<JPH::uint32>(std::max<size_t>(8u, materials.size()));
                settings.mActiveEdgeCosThresholdAngle = activeEdgeCos;
                settings.mMaterials = materials;
                settings.mHeightSamples.resize(static_cast<size_t>(n) * n);
                for (size_t i = 0; i < static_cast<size_t>(n) * n; ++i) {
                    const float h = desc.Heights[i];
                    settings.mHeightSamples[i] = std::isfinite(h) ? h : JPH::HeightFieldShapeConstants::cNoCollisionValue;
                }
                if (materials.size() > 1u || !desc.MaterialIndices.empty()) {
                    settings.mMaterialIndices.resize(static_cast<size_t>(quads) * quads, 0u);
                    const size_t copyCount = std::min(desc.MaterialIndices.size(), settings.mMaterialIndices.size());
                    for (size_t i = 0; i < copyCount; ++i) {
                        settings.mMaterialIndices[i] = (desc.MaterialIndices[i] < materials.size()) ? desc.MaterialIndices[i] : 0u;
                    }
                }
                const JPH::ShapeSettings::ShapeResult res = settings.Create();
                if (res.HasError() || !res.IsValid()) {
                    KITE_CORE_ERROR("PhysicsScene: HeightFieldShapeSettings::Create failed: {0}", res.GetError().c_str());
                    return nullptr;
                }
                return res.Get();
            }

            JPH::VertexList joltVerts;
            joltVerts.reserve(static_cast<size_t>(n) * n);
            for (u32 z = 0; z < n; ++z) {
                for (u32 x = 0; x < n; ++x) {
                    const float rawH = desc.Heights[static_cast<size_t>(z) * n + x];
                    const float safeH = std::isfinite(rawH) ? rawH : 0.0f;
                    joltVerts.emplace_back(
                        static_cast<float>(x) * desc.Scale.x,
                        safeH * desc.Scale.y,
                        static_cast<float>(z) * desc.Scale.z);
                }
            }
            JPH::IndexedTriangleList joltTris;
            joltTris.reserve(static_cast<size_t>(quads) * quads * 2u);
            for (u32 qz = 0; qz < quads; ++qz) {
                for (u32 qx = 0; qx < quads; ++qx) {
                    const size_t qIdx = static_cast<size_t>(qz) * quads + qx;
                    if (qIdx < desc.HoleMask.size() && desc.HoleMask[qIdx] != 0u) {
                        continue;
                    }
                    const u32 i00 = qz * n + qx;
                    const u32 i10 = i00 + 1u;
                    const u32 i01 = i00 + n;
                    const u32 i11 = i01 + 1u;
                    u32 matIdx = 0u;
                    if (qIdx < desc.MaterialIndices.size() && desc.MaterialIndices[qIdx] < materials.size()) {
                        matIdx = desc.MaterialIndices[qIdx];
                    }
                    joltTris.emplace_back(i00, i01, i11, matIdx);
                    joltTris.emplace_back(i00, i11, i10, matIdx);
                }
            }
            if (joltTris.empty()) {
                outAllHoles = true;
                return nullptr;
            }
            JPH::MeshShapeSettings meshSettings(std::move(joltVerts), std::move(joltTris), materials);
            meshSettings.mActiveEdgeCosThresholdAngle = activeEdgeCos;
            const JPH::ShapeSettings::ShapeResult res = meshSettings.Create();
            if (res.HasError() || !res.IsValid()) {
                KITE_CORE_ERROR("PhysicsScene: HeightField hole fallback MeshShape failed: {0}", res.GetError().c_str());
                return nullptr;
            }
            return res.Get();
        }
    } // namespace

    PhysicsBodyHandle PhysicsScene::CreateStaticHeightFieldBody(const StaticHeightFieldBodyDesc& desc) {
        if (!IsFiniteVec3Local(desc.Position)) {
            return PhysicsBodyHandle{};
        }
        bool allHoles = false;
        const JPH::ShapeRefC shape = BuildStaticHeightFieldOrHoleShape(desc, allHoles);
        if (!shape) {
            return PhysicsBodyHandle{};
        }
        const BodyID id = CreateBodyFromShape(
            m_PhysicsSystem,
            shape.GetPtr(),
            desc.Position,
            glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
            false,
            false,
            desc.Friction,
            desc.Restitution,
            true,
            0.0f,
            false,
            0.05f,
            0.05f,
            1.0f,
            CollisionDetectionMode::Discrete,
            DOF_All,
            glm::vec3(0.0f),
            500.0f,
            0.25f * 3.14159265359f * 60.0f,
            desc.LayerIndex,
            true,
            false,
            desc.UserData,
            "HeightField");
        if (!id.IsInvalid()) {
            MarkBroadPhaseDirty();
        }
        return PhysicsBodyHandle{ id.GetIndexAndSequenceNumber() };
    }

    bool PhysicsScene::UpdateStaticHeightFieldRegion(PhysicsBodyHandle handle,
                                                     const StaticHeightFieldBodyDesc& desc,
                                                     u32 startX,
                                                     u32 startZ,
                                                     u32 sizeX,
                                                     u32 sizeZ) {
        if (handle.IsInvalid() || desc.SampleCount < 2u ||
            desc.Heights.size() < static_cast<size_t>(desc.SampleCount) * desc.SampleCount) {
            return false;
        }
        const BodyID jid(handle.Raw);
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        if (!bi.IsAdded(jid) && bi.GetShape(jid) == nullptr) {
            return false;
        }

        const bool hasHoles = HasAnyHeightFieldHole(desc);
        const JPH::ShapeRefC currentShape = bi.GetShape(jid);
        if (!hasHoles && currentShape && currentShape->GetSubType() == JPH::EShapeSubType::HeightField &&
            sizeX > 0u && sizeZ > 0u && m_TempAllocator) {
            const auto* hf = static_cast<const JPH::HeightFieldShape*>(currentShape.GetPtr());
            const u32 hfSamples = hf->GetSampleCount();
            const u32 blockSize = std::max(1u, static_cast<u32>(hf->GetBlockSize()));
            if (hfSamples >= desc.SampleCount && startX < desc.SampleCount && startZ < desc.SampleCount) {
                const u32 clEndX = std::min(desc.SampleCount, startX + sizeX);
                const u32 clEndZ = std::min(desc.SampleCount, startZ + sizeZ);
                const u32 alignedX = (startX / blockSize) * blockSize;
                const u32 alignedZ = (startZ / blockSize) * blockSize;
                const u32 alignedEndX = std::min(hfSamples, ((clEndX + blockSize - 1u) / blockSize) * blockSize);
                const u32 alignedEndZ = std::min(hfSamples, ((clEndZ + blockSize - 1u) / blockSize) * blockSize);
                const u32 alignedW = alignedEndX - alignedX;
                const u32 alignedH = alignedEndZ - alignedZ;
                if (alignedW > 0u && alignedH > 0u) {
                    std::vector<float> patch(static_cast<size_t>(alignedW) * alignedH,
                                             JPH::HeightFieldShapeConstants::cNoCollisionValue);
                    for (u32 z = 0; z < alignedH; ++z) {
                        const u32 srcZ = alignedZ + z;
                        if (srcZ >= desc.SampleCount) continue;
                        for (u32 x = 0; x < alignedW; ++x) {
                            const u32 srcX = alignedX + x;
                            if (srcX >= desc.SampleCount) continue;
                            const float h = desc.Heights[static_cast<size_t>(srcZ) * desc.SampleCount + srcX];
                            if (std::isfinite(h)) {
                                patch[static_cast<size_t>(z) * alignedW + x] = h;
                            }
                        }
                    }

                    JPH::Ref<JPH::HeightFieldShape> cloned = hf->Clone();
                    const f32 activeEdgeCos = std::clamp(
                        std::isfinite(desc.ActiveEdgeCosThreshold) ? desc.ActiveEdgeCosThreshold : 0.9659258f,
                        0.0f, 0.9999f);
                    cloned->SetHeights(
                        alignedX, alignedZ, alignedW, alignedH,
                        patch.data(), static_cast<intptr_t>(alignedW),
                        *m_TempAllocator, activeEdgeCos);

                    if (!desc.MaterialIndices.empty() && hfSamples >= 2u) {
                        const u32 hfQuads = hfSamples - 1u;
                        const u32 srcQuads = desc.SampleCount - 1u;
                        const u32 matX = std::min(alignedX, hfQuads - 1u);
                        const u32 matZ = std::min(alignedZ, hfQuads - 1u);
                        const u32 matW = std::min(alignedW, hfQuads - matX);
                        const u32 matH = std::min(alignedH, hfQuads - matZ);
                        if (matW > 0u && matH > 0u) {
                            const JPH::PhysicsMaterialList mats = BuildStaticSurfaceMaterialList(
                                desc.SurfaceTagIds, desc.Friction, desc.Restitution);
                            std::vector<JPH::uint8> matPatch(static_cast<size_t>(matW) * matH, 0u);
                            for (u32 z = 0; z < matH; ++z) {
                                const u32 qz = matZ + z;
                                if (qz >= srcQuads) continue;
                                for (u32 x = 0; x < matW; ++x) {
                                    const u32 qx = matX + x;
                                    if (qx >= srcQuads) continue;
                                    const size_t qIdx = static_cast<size_t>(qz) * srcQuads + qx;
                                    if (qIdx < desc.MaterialIndices.size() && desc.MaterialIndices[qIdx] < mats.size()) {
                                        matPatch[static_cast<size_t>(z) * matW + x] = desc.MaterialIndices[qIdx];
                                    }
                                }
                            }
                            cloned->SetMaterials(
                                matX, matZ, matW, matH,
                                matPatch.data(), static_cast<intptr_t>(matW),
                                &mats, *m_TempAllocator);
                        }
                    }

                    bi.SetShape(jid, cloned.GetPtr(), true, JPH::EActivation::DontActivate);
                    if (!bi.IsAdded(jid)) {
                        bi.AddBody(jid, JPH::EActivation::DontActivate);
                    }
                    return true;
                }
            }
        }

        bool allHoles = false;
        const JPH::ShapeRefC rebuilt = BuildStaticHeightFieldOrHoleShape(desc, allHoles);
        if (!rebuilt) {
            if (allHoles) {
                if (bi.IsAdded(jid)) {
                    bi.RemoveBody(jid);
                }
                return true;
            }
            return false;
        }
        bi.SetShape(jid, rebuilt.GetPtr(), true, JPH::EActivation::DontActivate);
        if (!bi.IsAdded(jid)) {
            bi.AddBody(jid, JPH::EActivation::DontActivate);
        }
        return true;
    }

    PhysicsBodyHandle PhysicsScene::CreateStaticMeshBody(const StaticMeshBodyDesc& desc) {
        if (!IsFiniteVec3Local(desc.Position) ||
            !std::isfinite(desc.Rotation.w) || !std::isfinite(desc.Rotation.x) ||
            !std::isfinite(desc.Rotation.y) || !std::isfinite(desc.Rotation.z) ||
            glm::dot(desc.Rotation, desc.Rotation) <= 1e-12f ||
            desc.Vertices.empty() || desc.Indices.size() < 3u) {
            return PhysicsBodyHandle{};
        }

        std::vector<u32> uniqueTagIds;
        std::unordered_map<u32, u32> tagToMatIndex;
        auto resolveMatIndex = [&](u32 tagId) -> u32 {
            if (const auto it = tagToMatIndex.find(tagId); it != tagToMatIndex.end()) {
                return it->second;
            }
            if (uniqueTagIds.size() >= 255u) {
                return 0u;
            }
            const u32 idx = static_cast<u32>(uniqueTagIds.size());
            uniqueTagIds.push_back(tagId);
            tagToMatIndex.emplace(tagId, idx);
            return idx;
        };
        if (desc.PerTriangleSurfaceTagIds.empty()) {
            resolveMatIndex(0u);
        }

        JPH::VertexList joltVerts;
        joltVerts.reserve(desc.Vertices.size());
        std::vector<bool> validVert(desc.Vertices.size(), false);
        for (size_t i = 0; i < desc.Vertices.size(); ++i) {
            const glm::vec3& v = desc.Vertices[i];
            if (IsFiniteVec3Local(v)) {
                joltVerts.emplace_back(v.x, v.y, v.z);
                validVert[i] = true;
            } else {
                joltVerts.emplace_back(0.0f, 0.0f, 0.0f);
            }
        }

        JPH::IndexedTriangleList joltTris;
        joltTris.reserve(desc.Indices.size() / 3u);
        const size_t triCount = desc.Indices.size() / 3u;
        for (size_t t = 0; t < triCount; ++t) {
            const u32 i0 = desc.Indices[t * 3u];
            const u32 i1 = desc.Indices[t * 3u + 1u];
            const u32 i2 = desc.Indices[t * 3u + 2u];
            if (i0 >= desc.Vertices.size() || i1 >= desc.Vertices.size() || i2 >= desc.Vertices.size()) continue;
            if (!validVert[i0] || !validVert[i1] || !validVert[i2]) continue;
            if (i0 == i1 || i1 == i2 || i0 == i2) continue;
            const glm::vec3 e1 = desc.Vertices[i1] - desc.Vertices[i0];
            const glm::vec3 e2 = desc.Vertices[i2] - desc.Vertices[i0];
            if (glm::length(glm::cross(e1, e2)) <= 1e-8f) continue;
            const u32 tagId = (t < desc.PerTriangleSurfaceTagIds.size()) ? desc.PerTriangleSurfaceTagIds[t] : 0u;
            const u32 matIdx = resolveMatIndex(tagId);
            joltTris.emplace_back(i0, i1, i2, matIdx);
        }
        if (joltTris.empty()) {
            return PhysicsBodyHandle{};
        }

        const JPH::PhysicsMaterialList materials = BuildStaticSurfaceMaterialList(
            uniqueTagIds, desc.Friction, desc.Restitution);
        JPH::MeshShapeSettings settings(std::move(joltVerts), std::move(joltTris), materials);
        settings.mActiveEdgeCosThresholdAngle = std::clamp(
            std::isfinite(desc.ActiveEdgeCosThreshold) ? desc.ActiveEdgeCosThreshold : 0.9659258f,
            0.0f, 0.9999f);
        const JPH::ShapeSettings::ShapeResult res = settings.Create();
        if (res.HasError() || !res.IsValid()) {
            KITE_CORE_ERROR("PhysicsScene: CreateStaticMeshBody MeshShapeSettings::Create failed: {0}", res.GetError().c_str());
            return PhysicsBodyHandle{};
        }

        const BodyID id = CreateBodyFromShape(
            m_PhysicsSystem,
            res.Get().GetPtr(),
            desc.Position,
            desc.Rotation,
            false,
            false,
            desc.Friction,
            desc.Restitution,
            true,
            0.0f,
            false,
            0.05f,
            0.05f,
            1.0f,
            CollisionDetectionMode::Discrete,
            DOF_All,
            glm::vec3(0.0f),
            500.0f,
            0.25f * 3.14159265359f * 60.0f,
            desc.LayerIndex,
            true,
            desc.IsTrigger,
            desc.UserData,
            "StaticMesh");
        if (!id.IsInvalid()) {
            MarkBroadPhaseDirty();
        }
        return PhysicsBodyHandle{ id.GetIndexAndSequenceNumber() };
    }

} // namespace Kite
