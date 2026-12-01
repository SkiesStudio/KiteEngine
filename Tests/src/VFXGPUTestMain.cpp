#include <Kite/RHI/RHIDiagnostics.hpp>
#include "TestWorkspace.hpp"
#include "Test_VFXAcceptance.hpp"
#include <Kite/FileSystem.hpp>
#include <Kite/RHIMeshRegistry.hpp>
#include <Kite/RHI/RHIMaterial.hpp>
#include <Kite/AssetManager.hpp>
#include <iostream>
int main() {
    Kite::Tests::InitializeWorkspace();
    const std::filesystem::path root = KITE_VFX_SOURCE_DIR;
    bool ok = false;
    try {
        ok = Kite::VerifyVFXRendering(root);
    } catch (const std::exception &error) {
        std::cerr << error.what() << std::endl;
    }
    auto &device = Kite::RHI::RHIDevice::Get();
    if (device.IsInitialized()) {
        device.WaitIdle();
        Kite::RHIMeshRegistry::Get().Shutdown();
        Kite::RHI::RHIMaterial::ReleaseDefaultTextures();
        device.Shutdown();
    }
    if (Kite::RHI::GetRHIValidationErrorCount()) {
        std::cerr << "NRI validation reported errors, including teardown" << std::endl;
        ok = false;
    }
    return ok ? 0 : 1;
}
