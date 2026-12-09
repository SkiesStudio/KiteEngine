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
        struct PreparedHeightFieldPatch {
            u32 AlignedX = 0u;
            u32 AlignedZ = 0u;
            u32 AlignedW = 0u;
            u32 AlignedH = 0u;
            std::vector<float> Heights;
            bool HasMaterials = false;
            u32 MatX = 0u;
            u32 MatZ = 0u;
            u32 MatW = 0u;
            u32 MatH = 0u;
            std::vector<JPH::uint8> MatIndices;
            JPH::PhysicsMaterialList Materials;
            f32 ActiveEdgeCos = 0.9659258f;
            JPH::AABox WorldActivateBox;
            bool HasWorldActivateBox = false;
        };

        bool ExtractHeightFieldPatchInput(const JPH::HeightFieldShape* hf,
                                          const StaticHeightFieldBodyDesc& desc,
                                          u32 startX,
                                          u32 startZ,
                                          u32 sizeX,
                                          u32 sizeZ,
                                          PreparedHeightFieldPatch& out) {
            if (!hf || sizeX == 0u || sizeZ == 0u) return false;
            const u32 hfSamples = hf->GetSampleCount();
            const u32 blockSize = std::max(1u, static_cast<u32>(hf->GetBlockSize()));
            if (hfSamples < desc.SampleCount || startX >= desc.SampleCount || startZ >= desc.SampleCount) {
                return false;
            }
            const u32 clEndX = std::min(desc.SampleCount, startX + sizeX);
            const u32 clEndZ = std::min(desc.SampleCount, startZ + sizeZ);
            const u32 alignedX = (startX / blockSize) * blockSize;
            const u32 alignedZ = (startZ / blockSize) * blockSize;
            const u32 alignedEndX = std::min(hfSamples, ((clEndX + blockSize - 1u) / blockSize) * blockSize);
            const u32 alignedEndZ = std::min(hfSamples, ((clEndZ + blockSize - 1u) / blockSize) * blockSize);
            const u32 alignedW = alignedEndX - alignedX;
            const u32 alignedH = alignedEndZ - alignedZ;
            if (alignedW == 0u || alignedH == 0u) return false;

            out.AlignedX = alignedX;
            out.AlignedZ = alignedZ;
            out.AlignedW = alignedW;
            out.AlignedH = alignedH;
            out.Heights.assign(static_cast<size_t>(alignedW) * alignedH,
                               JPH::HeightFieldShapeConstants::cNoCollisionValue);

            float minPatchH = 1e30f;
            float maxPatchH = -1e30f;
            for (u32 z = 0; z < alignedH; ++z) {
                const u32 srcZ = alignedZ + z;
                if (srcZ >= desc.SampleCount) continue;
                for (u32 x = 0; x < alignedW; ++x) {
                    const u32 srcX = alignedX + x;
                    if (srcX >= desc.SampleCount) continue;
                    const float h = desc.Heights[static_cast<size_t>(srcZ) * desc.SampleCount + srcX];
                    if (std::isfinite(h)) {
                        out.Heights[static_cast<size_t>(z) * alignedW + x] = h;
                        minPatchH = std::min(minPatchH, h);
                        maxPatchH = std::max(maxPatchH, h);
                    }
                }
            }

            if (minPatchH <= maxPatchH) {
                const float minX = static_cast<float>(desc.Position.x) + static_cast<float>(alignedX) * desc.Scale.x;
                const float maxX = static_cast<float>(desc.Position.x) + static_cast<float>(alignedEndX) * desc.Scale.x;
                const float minZ = static_cast<float>(desc.Position.z) + static_cast<float>(alignedZ) * desc.Scale.z;
                const float maxZ = static_cast<float>(desc.Position.z) + static_cast<float>(alignedEndZ) * desc.Scale.z;
                const float minY = static_cast<float>(desc.Position.y) + minPatchH * desc.Scale.y - 2.0f;
                const float maxY = static_cast<float>(desc.Position.y) + maxPatchH * desc.Scale.y + 4.0f;
                out.WorldActivateBox = JPH::AABox(JPH::Vec3(minX, minY, minZ), JPH::Vec3(maxX, maxY, maxZ));
                out.HasWorldActivateBox = true;
            }

            out.ActiveEdgeCos = std::clamp(
                std::isfinite(desc.ActiveEdgeCosThreshold) ? desc.ActiveEdgeCosThreshold : 0.9659258f,
                0.0f, 0.9999f);

            out.HasMaterials = false;
            if (!desc.MaterialIndices.empty() && hfSamples >= 2u) {
                const u32 hfQuads = hfSamples - 1u;
                const u32 srcQuads = desc.SampleCount - 1u;
                const u32 matX = std::min(alignedX, hfQuads - 1u);
                const u32 matZ = std::min(alignedZ, hfQuads - 1u);
                const u32 matW = std::min(alignedW, hfQuads - matX);
                const u32 matH = std::min(alignedH, hfQuads - matZ);
                if (matW > 0u && matH > 0u) {
                    out.Materials = BuildStaticSurfaceMaterialList(
                        desc.SurfaceTagIds, desc.Friction, desc.Restitution);
                    out.MatIndices.assign(static_cast<size_t>(matW) * matH, 0u);
                    for (u32 z = 0; z < matH; ++z) {
                        const u32 qz = matZ + z;
                        if (qz >= srcQuads) continue;
                        for (u32 x = 0; x < matW; ++x) {
                            const u32 qx = matX + x;
                            if (qx >= srcQuads) continue;
                            const size_t qIdx = static_cast<size_t>(qz) * srcQuads + qx;
                            if (qIdx < desc.MaterialIndices.size() && desc.MaterialIndices[qIdx] < out.Materials.size()) {
                                out.MatIndices[static_cast<size_t>(z) * matW + x] = desc.MaterialIndices[qIdx];
                            }
                        }
                    }
                    out.HasMaterials = true;
                    out.MatX = matX;
                    out.MatZ = matZ;
                    out.MatW = matW;
                    out.MatH = matH;
                }
            }
            return true;
        }

        JPH::Ref<JPH::HeightFieldShape> ApplyHeightFieldPatchToClone(const JPH::HeightFieldShape* hf,
                                                                      const PreparedHeightFieldPatch& patch,
                                                                      JPH::TempAllocator& tempAllocator) {
            if (!hf) return nullptr;
            JPH::Ref<JPH::HeightFieldShape> cloned = hf->Clone();
            if (!cloned) return nullptr;
            cloned->SetHeights(
                patch.AlignedX, patch.AlignedZ, patch.AlignedW, patch.AlignedH,
                patch.Heights.data(), static_cast<intptr_t>(patch.AlignedW),
                tempAllocator, patch.ActiveEdgeCos);
            if (patch.HasMaterials && patch.MatW > 0u && patch.MatH > 0u) {
                cloned->SetMaterials(
                    patch.MatX, patch.MatZ, patch.MatW, patch.MatH,
                    patch.MatIndices.data(), static_cast<intptr_t>(patch.MatW),
                    &patch.Materials, tempAllocator);
            }
            return cloned;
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
            PreparedHeightFieldPatch patch{};
            const auto* hf = static_cast<const JPH::HeightFieldShape*>(currentShape.GetPtr());
            if (ExtractHeightFieldPatchInput(hf, desc, startX, startZ, sizeX, sizeZ, patch)) {
                JPH::Ref<JPH::HeightFieldShape> cloned = ApplyHeightFieldPatchToClone(hf, patch, *m_TempAllocator);
                if (cloned) {
                    bi.SetShape(jid, cloned.GetPtr(), true, JPH::EActivation::DontActivate);
                    if (!bi.IsAdded(jid)) {
                        bi.AddBody(jid, JPH::EActivation::DontActivate);
                    }
                    if (patch.HasWorldActivateBox) {
                        bi.ActivateBodiesInAABox(
                            patch.WorldActivateBox,
                            JPH::SpecifiedBroadPhaseLayerFilter(BroadPhaseLayers::MOVING),
                            JPH::ObjectLayerFilter{});
                    }
                    MarkBroadPhaseDirty();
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
        MarkBroadPhaseDirty();
        return true;
    }

    bool PhysicsScene::QueueAsyncStaticHeightFieldRegion(PhysicsBodyHandle handle,
                                                          const StaticHeightFieldBodyDesc& desc,
                                                          u32 startX,
                                                          u32 startZ,
                                                          u32 sizeX,
                                                          u32 sizeZ) {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0) {
            return false;
        }
        if (handle.IsInvalid() || desc.SampleCount < 2u ||
            desc.Heights.size() < static_cast<size_t>(desc.SampleCount) * desc.SampleCount) {
            return false;
        }
        if (!m_AsyncHeightFieldState || !JobSystem::IsInitialized() || JobSystem::GetTotalThreadCount() <= 1u) {
            return UpdateStaticHeightFieldRegion(handle, desc, startX, startZ, sizeX, sizeZ);
        }

        const BodyID jid(handle.Raw);
        auto& bi = m_PhysicsSystem.GetBodyInterface();
        const JPH::ShapeRefC currentShape = bi.GetShape(jid);
        const bool hasHoles = HasAnyHeightFieldHole(desc);
        if (hasHoles || !currentShape || currentShape->GetSubType() != JPH::EShapeSubType::HeightField ||
            sizeX == 0u || sizeZ == 0u) {
            return UpdateStaticHeightFieldRegion(handle, desc, startX, startZ, sizeX, sizeZ);
        }

        PreparedHeightFieldPatch patch{};
        const auto* hf = static_cast<const JPH::HeightFieldShape*>(currentShape.GetPtr());
        if (!ExtractHeightFieldPatchInput(hf, desc, startX, startZ, sizeX, sizeZ, patch)) {
            return UpdateStaticHeightFieldRegion(handle, desc, startX, startZ, sizeX, sizeZ);
        }

        u64 seq = 0ull;
        {
            std::lock_guard<std::mutex> lk(m_AsyncHeightFieldState->QueueMutex);
            seq = m_AsyncHeightFieldState->NextSeq++;
            m_AsyncHeightFieldState->LatestQueuedSeq[handle.Raw] = seq;
        }

        m_AsyncHeightFieldState->InFlightCount.fetch_add(1u, std::memory_order_acq_rel);
        m_AsyncHeightFieldPatchesQueued.fetch_add(1ull, std::memory_order_relaxed);

        auto state = m_AsyncHeightFieldState;
        auto aliveToken = m_AliveToken;
        JobSystem::Dispatch([state, aliveToken, handle, currentShape, seq, patchData = std::move(patch)]() mutable {
            struct Guard {
                std::shared_ptr<AsyncHeightFieldPatchState> St;
                ~Guard() {
                    if (St) {
                        if (St->InFlightCount.fetch_sub(1u, std::memory_order_acq_rel) == 1u) {
                            St->DoneCv.notify_all();
                        }
                    }
                }
            } guard{ state };

            if (!state || !state->Alive.load(std::memory_order_acquire) ||
                (aliveToken && !aliveToken->load(std::memory_order_acquire))) {
                return;
            }
            const auto* srcHf = static_cast<const JPH::HeightFieldShape*>(currentShape.GetPtr());
            JPH::TempAllocatorImpl workerTemp(512u * 1024u);
            JPH::Ref<JPH::HeightFieldShape> cloned = ApplyHeightFieldPatchToClone(srcHf, patchData, workerTemp);
            if (!cloned) {
                return;
            }
            if (!state->Alive.load(std::memory_order_acquire) ||
                (aliveToken && !aliveToken->load(std::memory_order_acquire))) {
                return;
            }
            std::lock_guard<std::mutex> lk(state->QueueMutex);
            AsyncHeightFieldPatchState::ReadyPatch ready{};
            ready.Handle = handle;
            ready.ClonedShape = JPH::ShapeRefC(cloned.GetPtr());
            ready.WorldActivateBox = patchData.WorldActivateBox;
            ready.HasWorldActivateBox = patchData.HasWorldActivateBox;
            ready.Seq = seq;
            state->ReadyPatches.push_back(std::move(ready));
            state->DoneCv.notify_all();
        });
        return true;
    }

    u32 PhysicsScene::PumpAsyncStaticHeightFieldPatches(u32 maxApplyPerStep) {
        if (maxApplyPerStep == (std::numeric_limits<u32>::max)()) {
            return 0u;
        }
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || !m_AsyncHeightFieldState) {
            return 0u;
        }
        std::vector<AsyncHeightFieldPatchState::ReadyPatch> toApply;
        {
            std::lock_guard<std::mutex> lk(m_AsyncHeightFieldState->QueueMutex);
            if (m_AsyncHeightFieldState->ReadyPatches.empty()) {
                return 0u;
            }
            const size_t takeCount = (maxApplyPerStep == 0u)
                ? m_AsyncHeightFieldState->ReadyPatches.size()
                : std::min<size_t>(maxApplyPerStep, m_AsyncHeightFieldState->ReadyPatches.size());
            toApply.reserve(takeCount);
            auto beginIt = m_AsyncHeightFieldState->ReadyPatches.begin();
            auto endIt = beginIt + static_cast<std::ptrdiff_t>(takeCount);
            std::move(beginIt, endIt, std::back_inserter(toApply));
            m_AsyncHeightFieldState->ReadyPatches.erase(beginIt, endIt);
        }

        auto& bi = m_PhysicsSystem.GetBodyInterface();
        u32 applied = 0u;
        for (const auto& item : toApply) {
            if (!item.ClonedShape || item.Handle.IsInvalid()) continue;
            bool skipOutOfOrder = false;
            {
                std::lock_guard<std::mutex> lk(m_AsyncHeightFieldState->QueueMutex);
                const auto itApp = m_AsyncHeightFieldState->LatestAppliedSeq.find(item.Handle.Raw);
                if (itApp != m_AsyncHeightFieldState->LatestAppliedSeq.end() && item.Seq < itApp->second) {
                    skipOutOfOrder = true;
                } else {
                    m_AsyncHeightFieldState->LatestAppliedSeq[item.Handle.Raw] = item.Seq;
                }
            }
            if (skipOutOfOrder) continue;

            const BodyID jid(item.Handle.Raw);
            if (!bi.IsAdded(jid) && bi.GetShape(jid) == nullptr) continue;

            bi.SetShape(jid, item.ClonedShape.GetPtr(), true, JPH::EActivation::DontActivate);
            if (!bi.IsAdded(jid)) {
                bi.AddBody(jid, JPH::EActivation::DontActivate);
            }
            if (item.HasWorldActivateBox) {
                bi.ActivateBodiesInAABox(
                    item.WorldActivateBox,
                    JPH::SpecifiedBroadPhaseLayerFilter(BroadPhaseLayers::MOVING),
                    JPH::ObjectLayerFilter{});
            }
            MarkBroadPhaseDirty();
            m_AsyncHeightFieldPatchesApplied.fetch_add(1ull, std::memory_order_relaxed);
            ++applied;
        }
        return applied;
    }

    u32 PhysicsScene::WaitForAsyncHeightFieldPatches() {
        if (!JobSystem::IsMainThread() || JobSystem::GetActiveTaskDepth() > 0 || !m_AsyncHeightFieldState) {
            return 0u;
        }
        {
            std::unique_lock<std::mutex> lk(m_AsyncHeightFieldState->QueueMutex);
            m_AsyncHeightFieldState->DoneCv.wait(lk, [&]() {
                return m_AsyncHeightFieldState->InFlightCount.load(std::memory_order_acquire) == 0u;
            });
        }
        const u32 applied = PumpAsyncStaticHeightFieldPatches(0u);
        FlushBroadPhaseIfDirty();
        return applied;
    }

    u32 PhysicsScene::GetPendingAsyncHeightFieldPatchCount() const noexcept {
        if (!m_AsyncHeightFieldState) return 0u;
        std::lock_guard<std::mutex> lk(m_AsyncHeightFieldState->QueueMutex);
        return m_AsyncHeightFieldState->InFlightCount.load(std::memory_order_acquire) +
               static_cast<u32>(m_AsyncHeightFieldState->ReadyPatches.size());
    }

    u64 PhysicsScene::GetAsyncHeightFieldPatchesQueuedCount() const noexcept {
        return m_AsyncHeightFieldPatchesQueued.load(std::memory_order_relaxed);
    }

    u64 PhysicsScene::GetAsyncHeightFieldPatchesAppliedCount() const noexcept {
        return m_AsyncHeightFieldPatchesApplied.load(std::memory_order_relaxed);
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
