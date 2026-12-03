#pragma once
#include <Kite/Export.hpp>
#include <Kite/RHI/RHICommon.hpp>
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/Window.hpp>
#include <Kite/Log.hpp>
#include <string>
#include <vector>
#include <functional>

namespace Kite::RHI {

    struct RHIBackendConfig {
        RHIType PreferredBackend = RHIType::Direct3D12;
        bool AllowFallback = true;
        int32_t AdapterIndex = -1;
        bool EnableValidation = false;
        std::string RawArgument = "";
    };

    class RHISwitcher {
    public:
        // Parse a CLI argument (e.g. "--rhi=dx12", "--rhi=vulkan", "--no-fallback", etc.)
        KITE_API static bool ParseArgument(const std::string& arg, RHIBackendConfig& outConfig);

        // Parse whole command line argument list
        KITE_API static RHIBackendConfig ParseCommandLine(int argc, char** argv);

        // Bidirectional mapping between RHIType and GraphicsAPI
        KITE_API static GraphicsAPI ToGraphicsAPI(RHIType type);
        KITE_API static RHIType ToRHIType(GraphicsAPI api);

        // Resolves requested backend against hardware and initializes RHIDevice with graceful fallback
        // Fallback chain: Direct3D12 -> Vulkan, or Vulkan -> Direct3D12
        KITE_API static bool ResolveAndInitialize(const RHIBackendConfig& config);
        // The callback owns the complete product candidate and must roll it back
        // before returning false. Backend fallback is allowed only at startup.
        KITE_API static bool InitializeProduct(const RHIBackendConfig& config,
            const std::function<bool(GraphicsAPI)>& initializeCandidate);

        // Query active backend from RHIDevice
        KITE_API static RHIType GetActiveBackend();
        KITE_API static GraphicsAPI GetActiveGraphicsAPI();
    };

}
