#pragma once
#include <Kite/ParticleEffectSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/Path.hpp>

namespace Kite::Detail {
    inline bool WriteParticleAssetAtomically(const std::string& filePath, const std::string& text,
                                             std::vector<VFXDiagnostic>* diagnostics = nullptr) {
        std::string error;
        if (FileSystem::WriteIdentifiedTextFile(PathFromUtf8(filePath),text,&error)) return true;
        if (diagnostics)
            diagnostics->push_back({VFXDiagnosticSeverity::Error,"IO_WRITE_FAILED","",error});
        return false;
    }
} // namespace Kite::Detail
