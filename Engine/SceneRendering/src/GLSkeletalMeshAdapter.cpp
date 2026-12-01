#include <Kite/GLSkeletalMeshAdapter.hpp>
#include <Kite/Log.hpp>
#include <Kite/SkeletalMesh.hpp>
#include <Kite/SkeletalMeshLOD.hpp>
#include <Kite/SkinningPipeline.hpp>
#include <Kite/Window.hpp>
#include <Kite/RHI/RHIVertexLayout.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace Kite {

    // Compile-time guarantee that CPU animation vertices match the GPU RHI 96-byte layout byte-for-byte.
    static_assert(sizeof(SkeletalVertex) == sizeof(RHI::RHISkinnedVertex3D),
                  "SkeletalVertex must match RHISkinnedVertex3D size (96 bytes)");
    static_assert(offsetof(SkeletalVertex, Position) == offsetof(RHI::RHISkinnedVertex3D, Position));
    static_assert(offsetof(SkeletalVertex, Normal) == offsetof(RHI::RHISkinnedVertex3D, Normal));
    static_assert(offsetof(SkeletalVertex, Tangent) == offsetof(RHI::RHISkinnedVertex3D, Tangent));
    static_assert(offsetof(SkeletalVertex, TexCoord) == offsetof(RHI::RHISkinnedVertex3D, TexCoord));
    static_assert(offsetof(SkeletalVertex, Color) == offsetof(RHI::RHISkinnedVertex3D, Color));
    static_assert(offsetof(SkeletalVertex, JointIndices) == offsetof(RHI::RHISkinnedVertex3D, JointIndices));
    static_assert(offsetof(SkeletalVertex, JointWeights) == offsetof(RHI::RHISkinnedVertex3D, JointWeights));

    namespace {
        struct GLSkeletalCacheKey {
            std::uintptr_t MeshPtr = 0;
            uint32_t LODIndex = 0;
            bool operator==(const GLSkeletalCacheKey&) const = default;
        };

        struct GLSkeletalCacheKeyHasher {
            size_t operator()(const GLSkeletalCacheKey& k) const noexcept {
                return static_cast<size_t>(k.MeshPtr) ^ (static_cast<size_t>(k.LODIndex) * 0x517cc1b727220a95ull);
            }
        };

        struct CachedGLSkeletalMeshEntry {
            std::weak_ptr<const SkeletalMesh> Owner;
            std::shared_ptr<VertexArray> VAO;
        };

        std::mutex g_GLSkeletalCacheMutex;
        std::unordered_map<GLSkeletalCacheKey, CachedGLSkeletalMeshEntry, GLSkeletalCacheKeyHasher> g_GLSkeletalCache;

        void PruneExpiredEntriesLocked() {
            for (auto it = g_GLSkeletalCache.begin(); it != g_GLSkeletalCache.end(); ) {
                if (it->second.Owner.expired()) {
                    it = g_GLSkeletalCache.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    GLSkeletalMeshCompatibilityInfo InspectGLSkeletalMeshCompatibility(
        const SkeletalMesh& mesh, size_t paletteBoneCount, uint32_t lodIndex) {
        const ResolvedSkeletalLODView resolved = mesh.ResolveLODLevel(lodIndex);
        GLSkeletalMeshCompatibilityInfo info{};
        const size_t meshBoneSpan = resolved.CompactPrefixPalette
            ? static_cast<size_t>(resolved.ActiveBoneCount)
            : mesh.GetBoneCount();
        info.SkeletonBoneCount = std::max(meshBoneSpan, paletteBoneCount);
        for (const auto& v : resolved.Vertices) {
            for (int lane = 0; lane < 4; ++lane) {
                if (v.JointWeights[lane] > 0.0f) {
                    info.MaxReferencedJoint = std::max(info.MaxReferencedJoint, v.JointIndices[lane]);
                }
            }
        }
        const size_t effectiveJointCount = std::max<size_t>(
            info.SkeletonBoneCount, static_cast<size_t>(info.MaxReferencedJoint) + 1u);
        info.ExceedsLegacyBoneLimit = effectiveJointCount > SkinningPipeline::MAX_BONES;
        if (info.ExceedsLegacyBoneLimit) {
            info.Diagnostic = "GL_SKINNING_BONE_LIMIT_CLAMPED: OpenGL compatibility clamps skeletal bone palette from " +
                std::to_string(effectiveJointCount) + " to " + std::to_string(SkinningPipeline::MAX_BONES) +
                " joints; use D3D12 or Vulkan for up to 1024 joints.";
        }
        return info;
    }

    std::shared_ptr<VertexArray> AcquireGLSkeletalMeshVAO(const std::shared_ptr<const SkeletalMesh>& mesh,
                                                          uint32_t lodIndex) {
        if (!mesh || !Window::HasActiveContext()) {
            return nullptr;
        }

        const ResolvedSkeletalLODView resolved = mesh->ResolveLODLevel(lodIndex);
        const GLSkeletalCacheKey key{ reinterpret_cast<std::uintptr_t>(mesh.get()), resolved.SelectedLOD };
        {
            std::lock_guard<std::mutex> lock(g_GLSkeletalCacheMutex);
            PruneExpiredEntriesLocked();
            auto it = g_GLSkeletalCache.find(key);
            if (it != g_GLSkeletalCache.end()) {
                return it->second.VAO;
            }
        }

        const auto vertices = resolved.Vertices;
        const auto indices = resolved.Indices;
        if (vertices.empty() || indices.empty()) {
            return nullptr;
        }

        const auto compat = InspectGLSkeletalMeshCompatibility(*mesh, 0u, resolved.SelectedLOD);
        bool clampedAny = compat.ExceedsLegacyBoneLimit;
        std::vector<GLSkinnedVertex> packed(vertices.size());
        for (size_t i = 0; i < vertices.size(); ++i) {
            const auto& src = vertices[i];
            auto& dst = packed[i];
            dst.Position = src.Position;
            dst.Normal = src.Normal;
            dst.TexCoords = src.TexCoord;
            float remainingWeight = 0.0f;
            for (int lane = 0; lane < 4; ++lane) {
                if (src.JointWeights[lane] > 0.0f && src.JointIndices[lane] < SkinningPipeline::MAX_BONES) {
                    dst.BoneIDs[lane] = static_cast<int>(src.JointIndices[lane]);
                    dst.Weights[lane] = src.JointWeights[lane];
                    remainingWeight += src.JointWeights[lane];
                } else {
                    if (src.JointWeights[lane] > 0.0f) {
                        clampedAny = true;
                    }
                    dst.BoneIDs[lane] = -1;
                    dst.Weights[lane] = 0.0f;
                }
            }
            if (remainingWeight > 1e-5f && remainingWeight < 0.9999f) {
                const float invWeight = 1.0f / remainingWeight;
                dst.Weights *= invWeight;
            }
        }
        if (clampedAny) {
            KITE_CORE_WARN("{}", compat.Diagnostic.empty()
                ? "GL_SKINNING_BONE_LIMIT_CLAMPED: clamped joint indices >= 128 in OpenGL VAO adapter."
                : compat.Diagnostic);
        }

        auto vao = SkinningPipeline::CreateSkinnedVAO(
            packed.data(), packed.size(),
            indices.data(), indices.size()
        );
        if (!vao) {
            return nullptr;
        }

        std::lock_guard<std::mutex> lock(g_GLSkeletalCacheMutex);
        auto& entry = g_GLSkeletalCache[key];
        if (!entry.VAO || entry.Owner.expired()) {
            entry.Owner = mesh;
            entry.VAO = vao;
        }
        return entry.VAO;
    }

    void ClearGLSkeletalMeshVAOCache() {
        std::lock_guard<std::mutex> lock(g_GLSkeletalCacheMutex);
        g_GLSkeletalCache.clear();
    }

}
