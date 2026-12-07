#pragma once
#include <Kite/Types.hpp>
#include <Kite/Skeleton.hpp>
#include <Kite/VertexPacking.hpp>
#include <glm/glm.hpp>
#include <vector>
#include <memory>
#include <string>
#include <span>

namespace Kite {

    struct SkeletalMeshLODChain;
    struct SkeletalClusterData;
    struct SkeletalMorphTargetData;
    struct ResolvedSkeletalLODView;

    enum class SkeletalDeformationSupport : uint8_t {
        RigidOrLinearBlendSkinning = 0,
        UnsupportedMorphTargets = 1,
        UnsupportedCustomDeformer = 2,
        MorphTargets = 3
    };

    enum class SkinningMode : uint8_t {
        LBS = 0,
        DualQuaternion = 1,
        HybridLBSDQS = 2
    };

    struct SkeletalMaterialSlot {
        std::string Id;
        std::string Name;
        std::string DefaultMaterialRef;

        bool operator==(const SkeletalMaterialSlot& other) const = default;
    };

    // Full-precision builder representation used by importers/tangent builders prior to 48-byte packing.
    struct SkeletalVertexUnpacked {
        glm::vec3 Position{ 0.0f };
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
        glm::vec4 Tangent{ 1.0f, 0.0f, 0.0f, 1.0f };
        glm::vec2 TexCoord{ 0.0f };
        glm::vec4 Color{ 1.0f };
        glm::uvec4 JointIndices{ 0u };
        glm::vec4 JointWeights{ 1.0f, 0.0f, 0.0f, 0.0f };
        glm::vec2 TexCoord1{ 0.0f };
        uint32_t MorphVertexIndexOrAux = 0u;

        KITE_API void AddBoneData(int boneID, float weight);
        KITE_API void NormalizeWeights(int rootBoneIndex = 0);
    };

    // Exact 48-byte CPU skinned vertex matching RHI::RHISkinnedVertex3D layout.
    struct SkeletalVertex {
        glm::vec3 Position{ 0.0f };                        // 12 bytes [offset 0]
        int16_t   NormalOct[2]{ 0, 32767 };                //  4 bytes [offset 12]
        int16_t   TangentOct[2]{ 32767, 16384 };           //  4 bytes [offset 16]
        uint16_t  TexCoord[2]{ 0, 0 };                     //  4 bytes [offset 20]
        uint8_t   Color[4]{ 255, 255, 255, 255 };          //  4 bytes [offset 24]
        uint16_t  JointIndices[4]{ 0, 0, 0, 0 };           //  8 bytes [offset 28]
        uint8_t   JointWeights[4]{ 255, 0, 0, 0 };         //  4 bytes [offset 36]
        uint16_t  TexCoord1[2]{ 0, 0 };                    //  4 bytes [offset 40] (M38 secondary UV)
        uint32_t  MorphVertexIndexOrAux = 0u;              //  4 bytes [offset 44] (M38 morph target / aux)

        void SetNormal(const glm::vec3& n) noexcept { VertexPacking::PackOctahedralSnorm16(n, NormalOct); }
        glm::vec3 GetNormal() const noexcept { return VertexPacking::UnpackOctahedralSnorm16(NormalOct); }

        void SetTangent(const glm::vec4& t) noexcept { VertexPacking::PackOctahedralTangentSnorm16(t, TangentOct); }
        glm::vec4 GetTangent() const noexcept { return VertexPacking::UnpackOctahedralTangentSnorm16(TangentOct); }

        void SetTexCoord(const glm::vec2& uv) noexcept { VertexPacking::PackHalf2(uv, TexCoord); }
        glm::vec2 GetTexCoord() const noexcept { return VertexPacking::UnpackHalf2(TexCoord); }

        void SetColor(const glm::vec4& c) noexcept { VertexPacking::PackUnorm8x4(c, Color); }
        glm::vec4 GetColor() const noexcept { return VertexPacking::UnpackUnorm8x4(Color); }

        void SetJointIndices(const glm::uvec4& idx) noexcept {
            for (int i = 0; i < 4; ++i) JointIndices[i] = static_cast<uint16_t>(idx[i]);
        }
        glm::uvec4 GetJointIndices() const noexcept {
            return glm::uvec4(JointIndices[0], JointIndices[1], JointIndices[2], JointIndices[3]);
        }

        void SetJointWeights(const glm::vec4& w) noexcept { VertexPacking::PackBoneWeightsUnorm8x4(w, JointWeights); }
        glm::vec4 GetJointWeights() const noexcept { return VertexPacking::UnpackUnorm8x4(JointWeights); }

        void SetTexCoord1(const glm::vec2& uv1) noexcept { VertexPacking::PackHalf2(uv1, TexCoord1); }
        glm::vec2 GetTexCoord1() const noexcept { return VertexPacking::UnpackHalf2(TexCoord1); }

        KITE_API static SkeletalVertex FromUnpacked(const SkeletalVertexUnpacked& unpacked) noexcept;
        KITE_API SkeletalVertexUnpacked ToUnpacked() const noexcept;

        KITE_API void AddBoneData(int boneID, float weight);
        KITE_API void NormalizeWeights(int rootBoneIndex = 0);
    };
    static_assert(sizeof(SkeletalVertex) == 48, "SkeletalVertex must be tightly packed 48 bytes");

    struct SkeletalSubmesh {
        uint32_t FirstIndex = 0, IndexCount = 0, MaterialSlot = 0;
    };

    struct SkeletalMeshData {
        std::string Name;
        std::vector<SkeletalVertex> Vertices;
        std::vector<u32> Indices;
        std::shared_ptr<const Skeleton> SkeletonRef;
        std::vector<SkeletalSubmesh> Submeshes;
        std::vector<SkeletalMaterialSlot> MaterialSlots;
        std::vector<JointLocalBounds> JointBounds;
        glm::vec3 BoundsMin{0}, BoundsMax{0};
        SkeletalDeformationSupport DeformationSupport = SkeletalDeformationSupport::RigidOrLinearBlendSkinning;
        std::string DeformationDiagnostic;
        std::shared_ptr<SkeletalMeshLODChain> LODChain;
        std::string LODDiagnostic;
        std::shared_ptr<SkeletalClusterData> ClusterData;
        std::string ClusterDiagnostic;
        std::shared_ptr<SkeletalMorphTargetData> MorphData;
        std::string MorphDiagnostic;
        SkinningMode PreferredSkinningMode = SkinningMode::LBS;
        float DefaultHybridDQSBlendFactor = 0.5f;
        KITE_API bool Validate(std::string* diagnostic = nullptr) const;

        void Normalize(int rootBoneIndex = 0);
        void ComputeTangents();
        void ComputeJointInfluenceBounds();
        static void ComputeJointInfluenceBounds(const Skeleton& skeleton,
                                                std::span<const SkeletalVertex> vertices,
                                                std::vector<JointLocalBounds>& outBounds);
    };

    class SkeletalMesh {
    public:
        SkeletalMesh() = delete;

        // Non-copyable and non-assignable: published resources cannot be overwritten in place
        SkeletalMesh(const SkeletalMesh&) = delete;
        SkeletalMesh& operator=(const SkeletalMesh&) = delete;
        SkeletalMesh(SkeletalMesh&&) = delete;
        SkeletalMesh& operator=(SkeletalMesh&&) = delete;

        // Factory function: validates draft and publishes an immutable snapshot (deep-copying SkeletonRef), returning nullptr on failure
        KITE_API static std::shared_ptr<SkeletalMesh> Create(SkeletalMeshData meshData, std::string* diagnostic = nullptr);
        // Factory function reusing an already validated immutable Skeleton flyweight without cloning.
        KITE_API static std::shared_ptr<const SkeletalMesh> CreateWithPublishedRig(SkeletalMeshData meshData,
                                                                          std::shared_ptr<const Skeleton> publishedRig,
                                                                          std::string* diagnostic = nullptr);

        bool Validate(std::string* diagnostic = nullptr) const { return m_Data.Validate(diagnostic); }

        // Read-only access to published geometry data
        const SkeletalMeshData& GetData() const { return m_Data; }

        // Explicit read-only view accessors
        std::span<const SkeletalVertex> GetVertices() const { return m_Data.Vertices; }
        std::span<const u32> GetIndices() const { return m_Data.Indices; }
        std::span<const SkeletalSubmesh> GetSubmeshes() const { return m_Data.Submeshes; }
        std::span<const SkeletalMaterialSlot> GetMaterialSlots() const { return m_Data.MaterialSlots; }
        std::span<const JointLocalBounds> GetJointBounds() const { return m_Data.JointBounds; }
        const glm::vec3& GetBoundsMin() const { return m_Data.BoundsMin; }
        const glm::vec3& GetBoundsMax() const { return m_Data.BoundsMax; }

        // Read-only rig accessor: does NOT leak a mutable Skeleton
        std::shared_ptr<const Skeleton> GetSkeleton() const { return m_Data.SkeletonRef; }
        size_t GetBoneCount() const { return m_Data.SkeletonRef ? m_Data.SkeletonRef->GetBoneCount() : 0; }

        u32 GetIndexCount() const { return static_cast<u32>(m_Data.Indices.size()); }
        u32 GetVertexCount() const { return static_cast<u32>(m_Data.Vertices.size()); }

        uint32_t GetLODCount() const;
        const SkeletalMeshLODChain* GetLODChain() const { return m_Data.LODChain.get(); }
        const std::string& GetLODDiagnostic() const { return m_Data.LODDiagnostic; }
        const SkeletalClusterData* GetClusterData() const { return m_Data.ClusterData.get(); }
        bool HasClusterData() const { return m_Data.ClusterData != nullptr; }
        const std::string& GetClusterDiagnostic() const { return m_Data.ClusterDiagnostic; }
        const SkeletalMorphTargetData* GetMorphData() const { return m_Data.MorphData.get(); }
        bool HasMorphTargets() const { return m_Data.MorphData != nullptr; }
        const std::string& GetMorphDiagnostic() const { return m_Data.MorphDiagnostic; }
        SkeletalDeformationSupport GetDeformationSupport() const { return m_Data.DeformationSupport; }
        const std::string& GetDeformationDiagnostic() const { return m_Data.DeformationDiagnostic; }
        SkinningMode GetPreferredSkinningMode() const { return m_Data.PreferredSkinningMode; }
        float GetDefaultHybridDQSBlendFactor() const { return m_Data.DefaultHybridDQSBlendFactor; }
        ResolvedSkeletalLODView ResolveLODLevel(uint32_t requestedLOD, const BoneLODPlan* activeBoneLODPlan = nullptr) const;

    private:
        explicit SkeletalMesh(SkeletalMeshData validatedData);
        SkeletalMeshData m_Data;
    };

}
