#include <Axle/GLSkeletalMeshAdapter.hpp>
#include <Axle/SkeletalMesh.hpp>
#include <Axle/SkinningPipeline.hpp>
#include <Axle/Window.hpp>
#include <Axle/RHI/RHIVertexLayout.hpp>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace Axle {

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
        struct CachedGLSkeletalMeshEntry {
            std::weak_ptr<const SkeletalMesh> Owner;
            std::shared_ptr<VertexArray> VAO;
        };

        std::mutex g_GLSkeletalCacheMutex;
        std::unordered_map<std::uintptr_t, CachedGLSkeletalMeshEntry> g_GLSkeletalCache;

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

    std::shared_ptr<VertexArray> AcquireGLSkeletalMeshVAO(const std::shared_ptr<const SkeletalMesh>& mesh) {
        if (!mesh || !Window::HasActiveContext()) {
            return nullptr;
        }

        const auto key = reinterpret_cast<std::uintptr_t>(mesh.get());
        {
            std::lock_guard<std::mutex> lock(g_GLSkeletalCacheMutex);
            PruneExpiredEntriesLocked();
            auto it = g_GLSkeletalCache.find(key);
            if (it != g_GLSkeletalCache.end()) {
                return it->second.VAO;
            }
        }

        const auto vertices = mesh->GetVertices();
        const auto indices = mesh->GetIndices();
        if (vertices.empty() || indices.empty()) {
            return nullptr;
        }

        std::vector<GLSkinnedVertex> packed(vertices.size());
        for (size_t i = 0; i < vertices.size(); ++i) {
            const auto& src = vertices[i];
            auto& dst = packed[i];
            dst.Position = src.Position;
            dst.Normal = src.Normal;
            dst.TexCoords = src.TexCoord;
            for (int lane = 0; lane < 4; ++lane) {
                dst.BoneIDs[lane] = (src.JointWeights[lane] > 0.0f)
                    ? static_cast<int>(src.JointIndices[lane])
                    : -1;
            }
            dst.Weights = src.JointWeights;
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
