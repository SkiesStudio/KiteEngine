#pragma once
#include <Kite/Export.hpp>
#include <string>

namespace Kite {

    class FileDialogs {
    public:
        // Paths are UTF-8. Returns an empty string if cancelled.
        // filter format: "Kite Scene (*.kitescene)\0*.kitescene\0All Files (*.*)\0*.*\0"
        KITE_API static std::string OpenFile(const char* filter, const char* defaultPath = nullptr);
        KITE_API static std::string SaveFile(const char* filter, const char* defaultPath = nullptr, const char* defaultExt = nullptr);
        KITE_API static std::string OpenFolder(const char* defaultPath = nullptr);
    };

}
