#pragma once
#include <string>

namespace Kite {

    class FileDialogs {
    public:
        // Paths are UTF-8. Returns an empty string if cancelled.
        // filter format: "Kite Scene (*.kitescene)\0*.kitescene\0All Files (*.*)\0*.*\0"
        static std::string OpenFile(const char* filter, const char* defaultPath = nullptr);
        static std::string SaveFile(const char* filter, const char* defaultPath = nullptr, const char* defaultExt = nullptr);
        static std::string OpenFolder(const char* defaultPath = nullptr);
    };

}
