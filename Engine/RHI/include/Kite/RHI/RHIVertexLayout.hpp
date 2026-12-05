#pragma once
#include <Kite/GeometryTangents.hpp>
#include <Kite/VertexPacking.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <NRI.h>
#include <glm/glm.hpp>
#include <vector>
#include <cmath>
#include <algorithm>

namespace Kite::RHI {

    // Standard 64-byte unified PBR 3D vertex layout
    // Perfectly cache-line aligned (64 bytes = 16 x 4-byte floats)
    struct RHIVertex3D {
        glm::vec3 Position{ 0.0f };                                 // 12 bytes [offset 0]
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };                       // 12 bytes [offset 12]
        glm::vec4 Tangent{ 1.0f, 0.0f, 0.0f, 1.0f };                // 16 bytes [offset 24] (xyz = tangent, w = handedness / bitangent sign)
        glm::vec2 TexCoord{ 0.0f };                                 //  8 bytes [offset 40]
        glm::vec4 Color{ 1.0f };                                    // 16 bytes [offset 48] (splat weights for terrain or vertex tint)

        bool operator==(const RHIVertex3D& other) const {
            return Position == other.Position &&
                   Normal == other.Normal &&
                   Tangent == other.Tangent &&
                   TexCoord == other.TexCoord &&
                   Color == other.Color;
        }
    };
    static_assert(sizeof(RHIVertex3D) == 64, "RHIVertex3D must be exactly 64 bytes (cache-line aligned)!");

    // Compact 48-byte skinned skeletal mesh vertex layout (8 bytes headroom reserved for M38 UV1 + Morph)
    struct RHISkinnedVertex3D {
        glm::vec3 Position{ 0.0f };                                 // 12 bytes [offset 0]
        int16_t   NormalOct[2]{ 0, 32767 };                         //  4 bytes [offset 12] (RG16_SNORM octahedral normal)
        int16_t   TangentOct[2]{ 32767, 16384 };                    //  4 bytes [offset 16] (RG16_SNORM oct tangent; sign of y = handedness)
        uint16_t  TexCoord[2]{ 0, 0 };                              //  4 bytes [offset 20] (RG16_SFLOAT UV0)
        uint8_t   Color[4]{ 255, 255, 255, 255 };                   //  4 bytes [offset 24] (RGBA8_UNORM vertex color)
        uint16_t  JointIndices[4]{ 0, 0, 0, 0 };                    //  8 bytes [offset 28] (RGBA16_UINT up to 65535 joints)
        uint8_t   JointWeights[4]{ 255, 0, 0, 0 };                  //  4 bytes [offset 36] (RGBA8_UNORM weights summing to 255)
        uint16_t  TexCoord1[2]{ 0, 0 };                             //  4 bytes [offset 40] (RG16_SFLOAT M38 secondary UV)
        uint32_t  MorphVertexIndexOrAux = 0u;                       //  4 bytes [offset 44] (R32_UINT M38 morph target / aux)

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
    };
    static_assert(sizeof(RHISkinnedVertex3D) == 48, "RHISkinnedVertex3D must be exactly 48 bytes!");

    // Generate NRI VertexAttributeDesc array for RHIVertex3D
    inline std::vector<nri::VertexAttributeDesc> GetRHIVertex3DAttributes(uint16_t streamIndex = 0) {
        std::vector<nri::VertexAttributeDesc> attribs(5);

        // 0: Position (float3)
        attribs[0].d3d = { "POSITION", 0 };
        attribs[0].vk = { 0 };
        attribs[0].offset = offsetof(RHIVertex3D, Position);
        attribs[0].format = nri::Format::RGB32_SFLOAT;
        attribs[0].streamIndex = streamIndex;

        // 1: Normal (float3)
        attribs[1].d3d = { "NORMAL", 0 };
        attribs[1].vk = { 1 };
        attribs[1].offset = offsetof(RHIVertex3D, Normal);
        attribs[1].format = nri::Format::RGB32_SFLOAT;
        attribs[1].streamIndex = streamIndex;

        // 2: Tangent (float4)
        attribs[2].d3d = { "TANGENT", 0 };
        attribs[2].vk = { 2 };
        attribs[2].offset = offsetof(RHIVertex3D, Tangent);
        attribs[2].format = nri::Format::RGBA32_SFLOAT;
        attribs[2].streamIndex = streamIndex;

        // 3: TexCoord (float2)
        attribs[3].d3d = { "TEXCOORD", 0 };
        attribs[3].vk = { 3 };
        attribs[3].offset = offsetof(RHIVertex3D, TexCoord);
        attribs[3].format = nri::Format::RG32_SFLOAT;
        attribs[3].streamIndex = streamIndex;

        // 4: Color (float4)
        attribs[4].d3d = { "COLOR", 0 };
        attribs[4].vk = { 4 };
        attribs[4].offset = offsetof(RHIVertex3D, Color);
        attribs[4].format = nri::Format::RGBA32_SFLOAT;
        attribs[4].streamIndex = streamIndex;

        return attribs;
    }

    // Generate NRI VertexStreamDesc for RHIVertex3D
    inline nri::VertexStreamDesc GetRHIVertex3DStreamDesc(uint16_t bindingSlot = 0) {
        nri::VertexStreamDesc desc{};
        desc.bindingSlot = bindingSlot;
        desc.stepRate = nri::VertexStreamStepRate::PER_VERTEX;
        desc.stride = static_cast<uint16_t>(sizeof(RHIVertex3D));
        return desc;
    }

    // Generate NRI VertexAttributeDesc array for compacted 48-byte RHISkinnedVertex3D
    inline std::vector<nri::VertexAttributeDesc> GetRHISkinnedVertex3DAttributes(uint16_t streamIndex = 0) {
        std::vector<nri::VertexAttributeDesc> attribs(9);

        // 0: Position (float3)
        attribs[0].d3d = { "POSITION", 0 };
        attribs[0].vk = { 0 };
        attribs[0].offset = offsetof(RHISkinnedVertex3D, Position);
        attribs[0].format = nri::Format::RGB32_SFLOAT;
        attribs[0].streamIndex = streamIndex;

        // 1: NormalOct (snorm16x2)
        attribs[1].d3d = { "NORMAL", 0 };
        attribs[1].vk = { 1 };
        attribs[1].offset = offsetof(RHISkinnedVertex3D, NormalOct);
        attribs[1].format = nri::Format::RG16_SNORM;
        attribs[1].streamIndex = streamIndex;

        // 2: TangentOct (snorm16x2)
        attribs[2].d3d = { "TANGENT", 0 };
        attribs[2].vk = { 2 };
        attribs[2].offset = offsetof(RHISkinnedVertex3D, TangentOct);
        attribs[2].format = nri::Format::RG16_SNORM;
        attribs[2].streamIndex = streamIndex;

        // 3: TexCoord (half2)
        attribs[3].d3d = { "TEXCOORD", 0 };
        attribs[3].vk = { 3 };
        attribs[3].offset = offsetof(RHISkinnedVertex3D, TexCoord);
        attribs[3].format = nri::Format::RG16_SFLOAT;
        attribs[3].streamIndex = streamIndex;

        // 4: Color (unorm8x4)
        attribs[4].d3d = { "COLOR", 0 };
        attribs[4].vk = { 4 };
        attribs[4].offset = offsetof(RHISkinnedVertex3D, Color);
        attribs[4].format = nri::Format::RGBA8_UNORM;
        attribs[4].streamIndex = streamIndex;

        // 5: JointIndices (uint16x4)
        attribs[5].d3d = { "BLENDINDICES", 0 };
        attribs[5].vk = { 5 };
        attribs[5].offset = offsetof(RHISkinnedVertex3D, JointIndices);
        attribs[5].format = nri::Format::RGBA16_UINT;
        attribs[5].streamIndex = streamIndex;

        // 6: JointWeights (unorm8x4)
        attribs[6].d3d = { "BLENDWEIGHT", 0 };
        attribs[6].vk = { 6 };
        attribs[6].offset = offsetof(RHISkinnedVertex3D, JointWeights);
        attribs[6].format = nri::Format::RGBA8_UNORM;
        attribs[6].streamIndex = streamIndex;

        // 7: TexCoord1 (half2, M38 headroom)
        attribs[7].d3d = { "TEXCOORD", 1 };
        attribs[7].vk = { 7 };
        attribs[7].offset = offsetof(RHISkinnedVertex3D, TexCoord1);
        attribs[7].format = nri::Format::RG16_SFLOAT;
        attribs[7].streamIndex = streamIndex;

        // 8: MorphVertexIndexOrAux (uint32, M38 headroom)
        attribs[8].d3d = { "TEXCOORD", 2 };
        attribs[8].vk = { 8 };
        attribs[8].offset = offsetof(RHISkinnedVertex3D, MorphVertexIndexOrAux);
        attribs[8].format = nri::Format::R32_UINT;
        attribs[8].streamIndex = streamIndex;

        return attribs;
    }

    inline nri::VertexStreamDesc GetRHISkinnedVertex3DStreamDesc(uint16_t bindingSlot = 0) {
        nri::VertexStreamDesc desc{};
        desc.bindingSlot = bindingSlot;
        desc.stepRate = nri::VertexStreamStepRate::PER_VERTEX;
        desc.stride = static_cast<uint16_t>(sizeof(RHISkinnedVertex3D));
        return desc;
    }

    // Utility: Calculate MikkTSpace-compatible tangents and handedness for indexed triangle mesh
    inline void ComputeMeshTangents(std::vector<RHIVertex3D>& vertices, const std::vector<uint32_t>& indices) {
        Geometry::ComputeTriangleMeshTangents(vertices, indices);
    }

}
