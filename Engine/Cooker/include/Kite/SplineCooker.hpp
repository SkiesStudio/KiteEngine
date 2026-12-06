#pragma once

#include <Kite/CryptoHash.hpp>
#include <Kite/PhysicsShapeCooker.hpp>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Kite {

    inline constexpr std::string_view kSplinePluginPassiveSection = "KitePlugin_6b6974652e73706c696e652f53706c696e65";
    inline constexpr std::string_view kSplineJunctionPassiveSection = "KitePlugin_6b6974652e73706c696e652f4a756e6374696f6e";
    inline constexpr std::string_view kSplineScatterPassiveSection = "KitePlugin_6b6974652e73706c696e652f53706c696e6553636174746572";

    enum class CookedSplineInterpolationMode : uint32_t {
        Linear = 0,
        CatmullRom = 1,
        CubicBezier = 2,
        Hermite = 3
    };

    struct CookedSplineControlPoint {
        std::array<float, 3> Position{ 0.0f, 0.0f, 0.0f };
        std::array<float, 3> TangentIn{ -2.0f, 0.0f, 0.0f };
        std::array<float, 3> TangentOut{ 2.0f, 0.0f, 0.0f };
        float Width = 8.0f;
        float RollDeg = 0.0f;
        uint32_t MaterialSlot = 0u;
        uint32_t SurfaceTagId = 0u;
        uint32_t TangentMode = 0u;
        float HeightScale = 1.0f;
    };

    struct CookedSplineProfileVertex {
        float OffsetX = 0.0f;
        float OffsetY = 0.0f;
        float U = 0.0f;
        uint32_t MaterialSlot = 0u;
    };

    struct ParsedPassiveSpline {
        bool IsLegacyV1 = false;
        float Width = 8.0f;
        float Step = 1.0f;
        CookedSplineInterpolationMode Mode = CookedSplineInterpolationMode::CatmullRom;
        bool ClosedLoop = false;
        bool EnableExtrusion = true;
        uint32_t ProfileKind = 0u;
        float CurvatureTolerance = 0.05f;
        float UVTileLength = 4.0f;
        std::string MaterialPath;
        bool GenerateCollider = true;
        bool ExportNavRoad = true;
        std::string DeformerMeshPath;
        float DeformerSpacing = 0.0f;
        uint32_t DefaultSurfaceTagId = 0u;
        float Tension = 0.0f;
        std::string DeformerMaterialPath;
        std::string DeformerStartCapMeshPath;
        std::string DeformerEndCapMeshPath;
        std::vector<std::string> MaterialSlots;
        std::vector<CookedSplineControlPoint> ControlPoints;
        std::vector<CookedSplineProfileVertex> CustomProfile;
    };

    struct ParsedPassiveJunction {
        uint8_t Topology = 0u;
        float FilletRadius = 3.0f;
        float InnerIslandRadius = 4.0f;
        float DefaultWidth = 8.0f;
        bool GenerateCollider = true;
        bool ExportNavRoad = true;
        std::string MaterialPath;
        std::string SurfaceTag = "Asphalt";
        std::vector<float> ArmFallbackAnglesDeg;
        std::vector<float> ArmWidths;
    };

    struct ParsedPassiveScatter {
        std::string MeshPath;
        std::string MaterialPath;
        bool Visible = true;
    };

    struct SplinePhysicsCookResult {
        bool Success = false;
        std::string DerivedPath;
        SHA256Digest ProductKey{};
        std::vector<uint8_t> CookedBytes;
        uint32_t JoltVersion = 0;
        uint32_t JoltFeatures = 0;
        uint32_t TriangleCount = 0;
        std::string ErrorMessage;
    };

    /**
     * @brief Headless Level-5 cooker utilities for spline-native-v2 / v1 passive scene payloads.
     */
    class SplineCooker {
    public:
        static constexpr uint32_t ProducerSchemaVersion = 1;

        static bool ParsePassiveSplinePayload(std::string_view payloadText, ParsedPassiveSpline& out);
        static bool ParsePassiveJunctionPayload(std::string_view payloadText, ParsedPassiveJunction& out);
        static bool ParsePassiveScatterPayload(std::string_view payloadText, ParsedPassiveScatter& out);

        static void BuildExtrudedRoadTriangles(const ParsedPassiveSpline& spline,
                                               std::vector<glm::vec3>& outVertices,
                                               std::vector<uint32_t>& outIndices);

        static void BuildJunctionNavTriangles(const ParsedPassiveJunction& junction,
                                              std::vector<glm::vec3>& outVertices,
                                              std::vector<uint32_t>& outIndices);

        static bool HasDegenerateOrSelfIntersectingSegments(const ParsedPassiveSpline& spline,
                                                            std::string* outReason = nullptr);

        static SHA256Digest ComputeSplinePhysicsProductKey(uint64_t sceneUUID,
                                                           uint64_t entityUUID,
                                                           const ParsedPassiveSpline& spline,
                                                           const SHA256Digest& cookProfileHash);

        static bool CookSplinePhysicsBinary(const ParsedPassiveSpline& spline,
                                            const SHA256Digest& productKey,
                                            SplinePhysicsCookResult& outResult);
    };

} // namespace Kite
