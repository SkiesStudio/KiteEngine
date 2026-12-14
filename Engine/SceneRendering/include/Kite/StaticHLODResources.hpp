#pragma once
#include <Kite/ImageSource.hpp>
#include <Kite/StaticHLODContainer.hpp>
#include <Kite/RenderWorld.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIMesh.hpp>
#include <array>
#include <memory>
#include <span>
#include <vector>

namespace Kite {
    struct StaticHLODDecodedPayload {
        StaticHLOD Product;
        std::vector<RHI::RHIVertex3D> Vertices;
        std::array<std::shared_ptr<DecodedImage>, 3> Images;
    };

    struct StaticHLODResources {
        RenderMeshRecord Mesh;
        RenderMaterialData Material;
        std::vector<RHI::RHICompletionToken> Pending;
        SHA256Digest Coverage, Revision;
        bool CastShadow = true;
        KITE_API static bool DecodePayload(std::span<const uint8_t> geometry,
                                           const std::array<std::span<const uint8_t>, 3>& pages,
                                           StaticHLODDecodedPayload& outPayload,
                                           std::string& error);
        KITE_API bool UploadDecoded(const StaticHLODDecodedPayload& payload, std::string& error);
        KITE_API bool Upload(std::span<const uint8_t> geometry, const std::array<std::span<const uint8_t>,3>& pages,
                             std::string& error);
        KITE_API bool Ready() const;
        KITE_API bool Append(RenderWorld& world, uint32_t pickId, uint64_t stableId, const glm::mat4& localToView) const;
    };
}
