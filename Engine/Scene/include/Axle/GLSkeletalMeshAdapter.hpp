#pragma once
#include <memory>

namespace Axle {

    class SkeletalMesh;
    class VertexArray;

    // Boundary adapter translating pure-CPU 96-byte SkeletalMesh data into a cached legacy 64-byte OpenGL VAO.
    std::shared_ptr<VertexArray> AcquireGLSkeletalMeshVAO(const std::shared_ptr<const SkeletalMesh>& mesh);

    // Clear all cached GL VAOs (call during OpenGL context teardown or isolated test transitions).
    void ClearGLSkeletalMeshVAOCache();

}
