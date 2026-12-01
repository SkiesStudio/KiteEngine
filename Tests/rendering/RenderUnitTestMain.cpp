#include "RenderTestCommon.hpp"
#include <iostream>
#include <string_view>

bool RunRenderContractsUnitTests();
bool RunRenderBackendPolicyUnitTests();
bool RunRenderPrimitiveIdentityUnitTests();
bool RunRenderWorldExtractionUnitTests();
bool RunRenderServiceUnitTests();
bool RunViewContextUnitTests();
bool RunRenderPassUnitTests();
bool RunResolvedSurfaceUnitTests();
bool RunLightingServiceUnitTests();
bool RunM15BRDFReferenceUnitTests();
bool RunM15PrimaryLightingReferenceUnitTests();
bool RunM15RoughnessSweepReferenceUnitTests();
bool RunM15DirectLightEdgeReferenceUnitTests();
bool RunM15DirectLightFallbackReferenceUnitTests();
bool RunM15EnvironmentContractReferenceUnitTests();
bool RunM15SurfaceAndMaterialContractUnitTests();
bool RunM15OcclusionContractUnitTests();
bool RunM15HiZContractUnitTests();
bool RunM15ReflectionCaptureContractUnitTests();
bool RunM15FroxelFogContractUnitTests();
bool RunM15DDGIContractUnitTests();
bool RunM15PostTemporalContractUnitTests();
bool RunTemporalPostDiagnosticsUnitTests();
bool RunM15AdvancedMaterialContractUnitTests();
bool RunM23A1CapabilityAndGraphContractUnitTests();
namespace Kite::RenderTests { bool RunRenderSnapshotQueueUnitTests(); }
namespace Kite::RenderTests { bool RunRenderWorkerUnitTests(); }
namespace Kite::RenderTests { bool RunRenderParallelRecordingUnitTests(); }
namespace Kite::RenderTests { bool RunRenderTransientGraphUnitTests(); }

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--self-test-failure") {
        std::cout << "[KiteRenderUnitTests] Running intentional self-test failure probe...\n";
        std::cout << "KITE_TEST_EXPECTED_FAILURE render-probe\n";
        return Kite::RenderTests::Check(false, "Deliberate test harness failure probe (--self-test-failure)", __FILE__, __LINE__) ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-brdf-reference") {
        return RunM15BRDFReferenceUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-primary-lighting-reference") {
        return RunM15PrimaryLightingReferenceUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-roughness-sweep-reference") {
        return RunM15RoughnessSweepReferenceUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-direct-light-edge-reference") {
        return RunM15DirectLightEdgeReferenceUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-direct-light-fallback-reference") {
        return RunM15DirectLightFallbackReferenceUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-environment-contract-reference") {
        return RunM15EnvironmentContractReferenceUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-surface-material-contract") {
        return RunM15SurfaceAndMaterialContractUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-occlusion-contract") {
        return RunM15OcclusionContractUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-hiz-contract") {
        return RunM15HiZContractUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-reflection-capture-contract") {
        return RunM15ReflectionCaptureContractUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-froxel-fog-contract") {
        return RunM15FroxelFogContractUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-ddgi-contract") {
        return RunM15DDGIContractUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-u8-contract") {
        return RunM15PostTemporalContractUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m15-u9-contract") {
        return RunM15AdvancedMaterialContractUnitTests() ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--m23-a1-contract") {
        return RunM23A1CapabilityAndGraphContractUnitTests() ? 0 : 1;
    }

    std::cout << "========================================================\n";
    std::cout << " KiteRenderUnitTests: Device-free CPU contracts suite\n";
    std::cout << "========================================================\n";

    if (!RunRenderContractsUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunRenderContractsUnitTests FAILED!\n";
        return 1;
    }

    if (!RunRenderBackendPolicyUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunRenderBackendPolicyUnitTests FAILED!\n";
        return 1;
    }

    if (!RunRenderPrimitiveIdentityUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunRenderPrimitiveIdentityUnitTests FAILED!\n";
        return 1;
    }

    if (!RunRenderWorldExtractionUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunRenderWorldExtractionUnitTests FAILED!\n";
        return 1;
    }

    if (!RunRenderServiceUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunRenderServiceUnitTests FAILED!\n";
        return 1;
    }

    if (!RunViewContextUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunViewContextUnitTests FAILED!\n";
        return 1;
    }

    if (!RunRenderPassUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunRenderPassUnitTests FAILED!\n";
        return 1;
    }

    if (!RunResolvedSurfaceUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunResolvedSurfaceUnitTests FAILED!\n";
        return 1;
    }

    if (!RunLightingServiceUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunLightingServiceUnitTests FAILED!\n";
        return 1;
    }
    if (!RunM15BRDFReferenceUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15BRDFReferenceUnitTests FAILED!\n";
        return 1;
    }
    if (!RunM15PrimaryLightingReferenceUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15PrimaryLightingReferenceUnitTests FAILED!\n";
        return 1;
    }
    if (!RunM15RoughnessSweepReferenceUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15RoughnessSweepReferenceUnitTests FAILED!\n";
        return 1;
    }
    if (!RunM15DirectLightEdgeReferenceUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15DirectLightEdgeReferenceUnitTests FAILED!\n";
        return 1;
    }
    if (!RunM15DirectLightFallbackReferenceUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15DirectLightFallbackReferenceUnitTests FAILED!\n";
        return 1;
    }
    if (!RunM15EnvironmentContractReferenceUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15EnvironmentContractReferenceUnitTests FAILED!\n";
        return 1;
    }
    if (!RunM15SurfaceAndMaterialContractUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15SurfaceAndMaterialContractUnitTests FAILED!\n";
        return 1;
    }
    if (!RunM15OcclusionContractUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15OcclusionContractUnitTests FAILED!\n";
        return 1;
    }

    if (!RunM15HiZContractUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15HiZContractUnitTests FAILED!\n";
        return 1;
    }

    if (!RunM15ReflectionCaptureContractUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15ReflectionCaptureContractUnitTests FAILED!\n";
        return 1;
    }

    if (!RunM15FroxelFogContractUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15FroxelFogContractUnitTests FAILED!\n";
        return 1;
    }

    if (!RunM15DDGIContractUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15DDGIContractUnitTests FAILED!\n";
        return 1;
    }

    if (!RunM15PostTemporalContractUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15PostTemporalContractUnitTests FAILED!\n";
        return 1;
    }

    if (!RunM15AdvancedMaterialContractUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM15AdvancedMaterialContractUnitTests FAILED!\n";
        return 1;
    }

    if (!RunM23A1CapabilityAndGraphContractUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunM23A1CapabilityAndGraphContractUnitTests FAILED!\n";
        return 1;
    }

    if (!RunTemporalPostDiagnosticsUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunTemporalPostDiagnosticsUnitTests FAILED!\n";
        return 1;
    }

    if (!Kite::RenderTests::RunRenderSnapshotQueueUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunRenderSnapshotQueueUnitTests FAILED!\n";
        return 1;
    }

    if (!Kite::RenderTests::RunRenderWorkerUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunRenderWorkerUnitTests FAILED!\n";
        return 1;
    }

    if (!Kite::RenderTests::RunRenderParallelRecordingUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunRenderParallelRecordingUnitTests FAILED!\n";
        return 1;
    }

    if (!Kite::RenderTests::RunRenderTransientGraphUnitTests()) {
        std::cerr << "[KiteRenderUnitTests] RunRenderTransientGraphUnitTests FAILED!\n";
        return 1;
    }

    std::cout << "========================================================\n";
    std::cout << " All KiteRenderUnitTests passed successfully.\n";
    std::cout << "========================================================\n";
    return 0;
}

