#include "TestWorkspace.hpp"
#include "ScopedAssetTestRoot.hpp"
#include "Test_AssetInspectorLifetimeGPU.hpp"
#include <Kite/RHI/RHIDevice.hpp>
#include <Kite/RHI/RHIDiagnostics.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
    Kite::Tests::InitializeWorkspace();
    bool ok = false;
    try {
        auto& device = Kite::RHI::RHIDevice::Get();
        Kite::RHI::RHIDeviceDesc desc;
        desc.PreferredBackend = Kite::RHI::RHIType::Direct3D12;
        desc.AllowFallback = false;
        desc.Headless = true;
        desc.EnableNRIValidation = true;
        desc.EnableValidation = Kite::RHI::RHIDevice::IsGraphicsAPIValidationAvailable(Kite::RHI::RHIType::Direct3D12);

        if (!device.Init(desc)) {
            std::cerr << "Failed to initialize headless D3D12 device for AssetInspector GPU test\n";
            return 1;
        }
        if (device.GetCapabilities().IsSoftwareAdapter) {
            std::cerr << "Software adapters are rejected for AssetInspector GPU test\n";
            device.Shutdown();
            return 1;
        }

        const std::filesystem::path workDir = std::filesystem::path(KITE_TEST_WORKSPACE_DIR) / "AssetInspectorGPU";
        std::filesystem::create_directories(workDir);
        Kite::Tests::ScopedAssetTestRoot ownedAssets(workDir);

        auto writeTexture = [&](const char* name, std::array<uint8_t, 4> rgba) {
            auto path = workDir / name;
            std::ofstream file(path, std::ios::binary);
            uint8_t header[18]{};
            header[2] = 2;
            header[12] = 2;
            header[14] = 2;
            header[16] = 32;
            header[17] = 0x28;
            file.write(reinterpret_cast<char*>(header), 18);
            uint8_t bgra[] = {rgba[2], rgba[1], rgba[0], rgba[3]};
            for (int i = 0; i < 4; ++i) file.write(reinterpret_cast<char*>(bgra), 4);
            return path.string();
        };

        const std::string red = writeTexture("red.tga", {255, 0, 0, 255});
        const std::string green = writeTexture("green.tga", {0, 255, 0, 255});
        ok = Kite::VerifyAssetInspectorTextureLifetimeD3D12(red, green, nullptr);
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        ok = false;
    }

    auto& device = Kite::RHI::RHIDevice::Get();
    if (device.IsInitialized()) {
        device.WaitIdle();
        Kite::RHIMeshRegistry::Get().Shutdown();
        Kite::RHI::RHIMaterial::ReleaseDefaultTextures();
        device.Shutdown();
    }
    if (Kite::RHI::GetRHIValidationErrorCount() != 0) {
        std::cerr << "NRI validation reported errors during AssetInspector GPU test\n";
        ok = false;
    }
    return ok ? 0 : 1;
}
