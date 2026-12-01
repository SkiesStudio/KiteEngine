#pragma once

#include <Kite/Components.hpp>
#include <Kite/VFXComponents.hpp>
#include <iosfwd>
#include <string>

namespace Kite {

    struct VFXComponentParseState {
        bool InInlineBlock = false;
        std::string InlineBuffer;
        bool HadError = false;
    };

    void WriteVFXComponentLines(std::ostream& out, const VFXComponent& comp);
    bool ReadVFXComponentLine(const std::string& rawLine,
                              const std::string& trimmed,
                              VFXComponent& comp,
                              VFXComponentParseState& state);
    bool FinalizeVFXComponentParse(VFXComponent& comp, VFXComponentParseState& state);

    void WriteCharacterVFXComponentLines(std::ostream& out, const CharacterVFXComponent& cvfx);
    bool ReadCharacterVFXComponentLine(const std::string& trimmed, CharacterVFXComponent& cvfx);

} // namespace Kite
