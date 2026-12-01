#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace Kite {

    class SkeletalMesh;
    class VertexArray;

    struct GLSkeletalMeshCompatibilityInfo {
        size_t SkeletonBoneCount = 0;
        uint32_t MaxReferencedJoint = 0;
        bool ExceedsLegacyBoneLimit = false;
        std::string Diagnostic;
    };

    GLSkeletalMeshCompatibilityInfo InspectGLSkeletalMeshCompatibility(
        const SkeletalMesh& mesh, size_t paletteBoneCount = 0, uint32_t lodIndex = 0u);

    // Boundary adapter translating pure-CPU 96-byte SkeletalMesh data into a cached legacy 64-byte OpenGL VAO.
    std::shared_ptr<VertexArray> AcquireGLSkeletalMeshVAO(
        const std::shared_ptr<const SkeletalMesh>& mesh, uint32_t lodIndex = 0u);

    // Clear all cached GL VAOs (call during OpenGL context teardown or isolated test transitions).
    void ClearGLSkeletalMeshVAOCache();

}
