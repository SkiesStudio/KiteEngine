#include <Kite/BuildEnvironment.hpp>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <fstream>
#include <map>
#include <mutex>
#include <unordered_map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Kite {

namespace {

bool StartsWithInsensitiveAscii(std::string_view text, std::string_view prefix) noexcept {
    if (text.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        const auto a = static_cast<unsigned char>(text[i]);
        const auto b = static_cast<unsigned char>(prefix[i]);
        if (std::tolower(a) != std::tolower(b)) return false;
    }
    return true;
}

#ifdef _WIN32

struct WinHandle {
    HANDLE Value = nullptr;
    explicit WinHandle(HANDLE value = nullptr) noexcept : Value(value) {}
    ~WinHandle() {
        if (Value && Value != INVALID_HANDLE_VALUE) {
            CloseHandle(Value);
        }
    }
    WinHandle(const WinHandle&) = delete;
    WinHandle& operator=(const WinHandle&) = delete;
};

struct CaseInsensitiveWideLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const noexcept {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
};

using EnvMap = std::map<std::wstring, std::wstring, CaseInsensitiveWideLess>;

struct MSVCEnvDelta {
    bool Resolved = false;
    std::string Error;
    EnvMap Overrides;
    std::vector<std::wstring> PrependPathEntries;
};

bool HasEnvVar(const wchar_t* name) noexcept {
    return GetEnvironmentVariableW(name, nullptr, 0) > 0;
}

bool HasExecutableInPath(const wchar_t* file) noexcept {
    return SearchPathW(nullptr, file, nullptr, 0, nullptr, nullptr) > 0;
}

bool HasActiveMSVCEnvironment() noexcept {
    return HasEnvVar(L"INCLUDE") && HasEnvVar(L"LIB") && HasExecutableInPath(L"cl.exe");
}

std::wstring GetEnvVarString(const wchar_t* name) {
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return {};
    std::wstring value(needed, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
    if (written == 0) return {};
    value.resize(written);
    return value;
}

bool RunCaptureUtf16Process(const std::wstring& commandLine, const std::wstring& extraEnvName,
                            const std::wstring& extraEnvVal, std::wstring& outText, std::string& outError) {
    outText.clear();

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE rawRead = nullptr;
    HANDLE rawWrite = nullptr;
    if (!CreatePipe(&rawRead, &rawWrite, &sa, 0)) {
        outError = "Failed to create pipe while resolving MSVC environment";
        return false;
    }
    WinHandle readPipe(rawRead);
    WinHandle writePipe(rawWrite);
    SetHandleInformation(readPipe.Value, HANDLE_FLAG_INHERIT, 0);

    std::vector<wchar_t> envBlock;
    if (!extraEnvName.empty()) {
        EnvMap vars;
        if (LPWCH strings = GetEnvironmentStringsW()) {
            const wchar_t* cursor = strings;
            while (*cursor) {
                std::wstring entry(cursor);
                cursor += entry.size() + 1;
                const size_t eq = entry.find(L'=', entry.front() == L'=' ? 1 : 0);
                if (eq != std::wstring::npos && eq > 0) {
                    vars[entry.substr(0, eq)] = entry.substr(eq + 1);
                }
            }
            FreeEnvironmentStringsW(strings);
        }
        vars[extraEnvName] = extraEnvVal;
        for (const auto& [k, v] : vars) {
            envBlock.insert(envBlock.end(), k.begin(), k.end());
            envBlock.push_back(L'=');
            envBlock.insert(envBlock.end(), v.begin(), v.end());
            envBlock.push_back(L'\0');
        }
        envBlock.push_back(L'\0');
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writePipe.Value;
    si.hStdError = writePipe.Value;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    std::vector<wchar_t> mutableCmd(commandLine.begin(), commandLine.end());
    mutableCmd.push_back(L'\0');

    PROCESS_INFORMATION pi{};
    const DWORD flags = CREATE_NO_WINDOW | (envBlock.empty() ? 0u : CREATE_UNICODE_ENVIRONMENT);
    if (!CreateProcessW(nullptr, mutableCmd.data(), nullptr, nullptr, TRUE, flags,
                        envBlock.empty() ? nullptr : envBlock.data(), nullptr, &si, &pi)) {
        outError = "CreateProcessW failed while resolving MSVC environment (Windows error " +
                   std::to_string(GetLastError()) + ")";
        return false;
    }
    WinHandle hProc(pi.hProcess);
    WinHandle hThread(pi.hThread);
    // Close write end in parent so ReadFile reaches EOF once the child exits.
    writePipe.~WinHandle();
    new (&writePipe) WinHandle();

    std::string rawBytes;
    char buf[4096];
    DWORD bytesRead = 0;
    while (ReadFile(readPipe.Value, buf, sizeof(buf), &bytesRead, nullptr) && bytesRead > 0) {
        rawBytes.append(buf, bytesRead);
    }

    WaitForSingleObject(hProc.Value, 30000);
    DWORD exitCode = 1;
    GetExitCodeProcess(hProc.Value, &exitCode);
    if (exitCode != 0) {
        outError = "vcvars/vswhere exited with status " + std::to_string(exitCode);
        return false;
    }

    const size_t wcharCount = rawBytes.size() / sizeof(wchar_t);
    outText.resize(wcharCount);
    if (wcharCount > 0) {
        std::memcpy(outText.data(), rawBytes.data(), wcharCount * sizeof(wchar_t));
        if (!outText.empty() && outText.front() == 0xFEFF) {
            outText.erase(outText.begin());
        }
    }
    return true;
}

std::filesystem::path FindVcVars64(const std::filesystem::path& toolchainHint) {
    std::error_code ec;
    auto checkVsRoot = [&](const std::filesystem::path& root) -> std::filesystem::path {
        if (root.empty()) return {};
        const auto candidate = root / L"VC" / L"Auxiliary" / L"Build" / L"vcvars64.bat";
        if (std::filesystem::is_regular_file(candidate, ec)) {
            return candidate;
        }
        return {};
    };

    if (!toolchainHint.empty()) {
        if (std::filesystem::is_regular_file(toolchainHint, ec) &&
            toolchainHint.filename() == L"vcvars64.bat") {
            return toolchainHint;
        }
        std::filesystem::path probe = toolchainHint;
        for (int depth = 0; depth < 8 && !probe.empty(); ++depth) {
            if (auto found = checkVsRoot(probe); !found.empty()) {
                return found;
            }
            const auto parent = probe.parent_path();
            if (parent == probe) break;
            probe = parent;
        }
    }

    // Query vswhere.exe for the latest VS / BuildTools installation with x64 C++ tools.
    for (const wchar_t* pfVar : {L"ProgramFiles(x86)", L"ProgramFiles"}) {
        const auto pf = GetEnvVarString(pfVar);
        if (pf.empty()) continue;
        const auto vswhere = std::filesystem::path(pf) / L"Microsoft Visual Studio" / L"Installer" / L"vswhere.exe";
        if (!std::filesystem::is_regular_file(vswhere, ec)) continue;

        const std::wstring cmd = L"cmd.exe /u /d /s /c \"\"" + vswhere.wstring() +
            L"\" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath\"";
        std::wstring output;
        std::string ignoredError;
        if (RunCaptureUtf16Process(cmd, {}, {}, output, ignoredError)) {
            while (!output.empty() && (output.back() == L'\r' || output.back() == L'\n' || output.back() == L' ')) {
                output.pop_back();
            }
            if (const size_t nl = output.find_first_of(L"\r\n"); nl != std::wstring::npos) {
                output.resize(nl);
            }
            if (auto found = checkVsRoot(std::filesystem::path(output)); !found.empty()) {
                return found;
            }
        }
    }

    for (const wchar_t* pfVar : {L"ProgramFiles", L"ProgramFiles(x86)"}) {
        const auto pf = GetEnvVarString(pfVar);
        if (pf.empty()) continue;
        for (const wchar_t* year : {L"2022", L"18", L"2019"}) {
            for (const wchar_t* edition : {L"Community", L"Professional", L"Enterprise", L"BuildTools"}) {
                const auto root = std::filesystem::path(pf) / L"Microsoft Visual Studio" / year / edition;
                if (auto found = checkVsRoot(root); !found.empty()) {
                    return found;
                }
            }
        }
    }

    return {};
}

std::vector<std::wstring> SplitPathList(std::wstring_view pathValue) {
    std::vector<std::wstring> parts;
    size_t start = 0;
    while (start <= pathValue.size()) {
        const size_t sep = pathValue.find(L';', start);
        const std::wstring_view item = (sep == std::wstring_view::npos)
            ? pathValue.substr(start)
            : pathValue.substr(start, sep - start);
        if (!item.empty()) {
            parts.emplace_back(item);
        }
        if (sep == std::wstring_view::npos) break;
        start = sep + 1;
    }
    return parts;
}

std::wstring MergePathValue(const std::vector<std::wstring>& prepended, std::wstring_view existingPath) {
    std::wstring merged;
    EnvMap seen;
    auto addUnique = [&](const std::wstring& entry) {
        if (entry.empty()) return;
        if (seen.find(entry) != seen.end()) return;
        seen.emplace(entry, L"");
        if (!merged.empty()) merged.push_back(L';');
        merged.append(entry);
    };
    for (const auto& entry : prepended) addUnique(entry);
    for (const auto& entry : SplitPathList(existingPath)) addUnique(entry);
    return merged;
}

EnvMap ReadCurrentProcessEnvMap() {
    EnvMap vars;
    if (LPWCH strings = GetEnvironmentStringsW()) {
        const wchar_t* cursor = strings;
        while (*cursor) {
            std::wstring entry(cursor);
            cursor += entry.size() + 1;
            const size_t eq = entry.find(L'=', entry.front() == L'=' ? 1 : 0);
            if (eq != std::wstring::npos && eq > 0) {
                vars[entry.substr(0, eq)] = entry.substr(eq + 1);
            }
        }
        FreeEnvironmentStringsW(strings);
    }
    return vars;
}

const MSVCEnvDelta& ResolveCachedMSVCDelta(const std::filesystem::path& toolchainHint) {
    static std::mutex s_Mutex;
    static std::unordered_map<std::wstring, MSVCEnvDelta> s_Cache;

    std::error_code ec;
    std::filesystem::path normalizedHint = toolchainHint;
    if (!normalizedHint.empty()) {
        auto canon = std::filesystem::weakly_canonical(normalizedHint, ec);
        if (!ec) normalizedHint = std::move(canon);
    }
    std::wstring cacheKey = normalizedHint.wstring();
    std::transform(cacheKey.begin(), cacheKey.end(), cacheKey.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    });

    std::lock_guard<std::mutex> lock(s_Mutex);
    if (auto it = s_Cache.find(cacheKey); it != s_Cache.end()) {
        return it->second;
    }

    MSVCEnvDelta delta;
    const auto vcvars = FindVcVars64(normalizedHint);
    if (vcvars.empty()) {
        delta.Error = "Unable to locate Visual Studio vcvars64.bat for Ninja/MSVC builds";
        return s_Cache.emplace(std::move(cacheKey), std::move(delta)).first->second;
    }

    const auto baseline = ReadCurrentProcessEnvMap();
    const std::wstring cmd = L"cmd.exe /u /d /s /c \"\"" + vcvars.wstring() + L"\" >nul 2>&1 && set\"";
    std::wstring capturedText;
    if (!RunCaptureUtf16Process(cmd, L"VSCMD_SKIP_SENDTELEMETRY", L"1", capturedText, delta.Error)) {
        return s_Cache.emplace(std::move(cacheKey), std::move(delta)).first->second;
    }

    EnvMap captured;
    size_t pos = 0;
    while (pos < capturedText.size()) {
        size_t eol = capturedText.find_first_of(L"\r\n", pos);
        if (eol == std::wstring::npos) eol = capturedText.size();
        const std::wstring_view line(capturedText.data() + pos, eol - pos);
        if (!line.empty() && line.front() != L'=') {
            if (const size_t eq = line.find(L'='); eq != std::wstring_view::npos && eq > 0) {
                std::wstring key(line.substr(0, eq));
                std::wstring val(line.substr(eq + 1));
                captured[std::move(key)] = std::move(val);
            }
        }
        pos = eol;
        while (pos < capturedText.size() && (capturedText[pos] == L'\r' || capturedText[pos] == L'\n')) {
            ++pos;
        }
    }

    if (captured.find(L"INCLUDE") == captured.end() || captured.find(L"LIB") == captured.end()) {
        delta.Error = "vcvars64.bat completed without defining INCLUDE and LIB";
        return s_Cache.emplace(std::move(cacheKey), std::move(delta)).first->second;
    }

    for (const auto& [k, v] : captured) {
        if (CompareStringOrdinal(k.c_str(), -1, L"PATH", -1, TRUE) == CSTR_EQUAL) {
            EnvMap basePaths;
            if (auto baseIt = baseline.find(L"PATH"); baseIt != baseline.end()) {
                for (const auto& entry : SplitPathList(baseIt->second)) {
                    basePaths.emplace(entry, L"");
                }
            }
            for (const auto& entry : SplitPathList(v)) {
                if (basePaths.find(entry) == basePaths.end()) {
                    delta.PrependPathEntries.push_back(entry);
                }
            }
            continue;
        }
        auto baseIt = baseline.find(k);
        if (baseIt == baseline.end() || baseIt->second != v) {
            delta.Overrides[k] = v;
        }
    }

    delta.Resolved = true;
    return s_Cache.emplace(std::move(cacheKey), std::move(delta)).first->second;
}

#endif // _WIN32

} // namespace

bool GeneratorRequiresMSVCEnvironment(std::string_view generator) noexcept {
    if (generator.empty()) return false;
    return StartsWithInsensitiveAscii(generator, "Ninja") ||
           StartsWithInsensitiveAscii(generator, "NMake");
}

std::string ReadCMakeCacheGenerator(const std::filesystem::path& buildDir) {
    std::error_code ec;
    const auto cachePath = buildDir / "CMakeCache.txt";
    if (!std::filesystem::is_regular_file(cachePath, ec)) return {};
    std::ifstream in(cachePath, std::ios::binary);
    if (!in) return {};
    constexpr std::string_view kPrefix = "CMAKE_GENERATOR:INTERNAL=";
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind(kPrefix, 0) == 0) {
            return line.substr(kPrefix.size());
        }
    }
    return {};
}

bool PathContainsNonAscii(const std::filesystem::path& path) noexcept {
    for (const auto ch : path.native()) {
        if (static_cast<unsigned long>(ch) >= 0x80ul) return true;
    }
    return false;
}

std::vector<wchar_t> BuildMSVCChildEnvironmentBlock(
    const std::filesystem::path& toolchainHint,
    std::string* outError) {
    if (outError) outError->clear();
#ifndef _WIN32
    (void)toolchainHint;
    return {};
#else
    if (HasActiveMSVCEnvironment()) {
        return {};
    }

    const MSVCEnvDelta& delta = ResolveCachedMSVCDelta(toolchainHint);
    if (!delta.Resolved) {
        if (outError) *outError = delta.Error;
        return {};
    }

    EnvMap merged = ReadCurrentProcessEnvMap();
    for (const auto& [k, v] : delta.Overrides) {
        merged[k] = v;
    }
    const std::wstring existingPath = merged.count(L"PATH") ? merged[L"PATH"] : std::wstring{};
    merged[L"PATH"] = MergePathValue(delta.PrependPathEntries, existingPath);

    std::vector<wchar_t> block;
    block.reserve(16384);
    for (const auto& [k, v] : merged) {
        block.insert(block.end(), k.begin(), k.end());
        block.push_back(L'=');
        block.insert(block.end(), v.begin(), v.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
#endif
}

bool EnsureMSVCEnvironmentInCurrentProcess(
    const std::filesystem::path& toolchainHint,
    std::string* outError) {
    if (outError) outError->clear();
#ifndef _WIN32
    (void)toolchainHint;
    return true;
#else
    if (HasActiveMSVCEnvironment()) {
        return true;
    }

    const MSVCEnvDelta& delta = ResolveCachedMSVCDelta(toolchainHint);
    if (!delta.Resolved) {
        if (outError) *outError = delta.Error;
        return false;
    }

    for (const auto& [k, v] : delta.Overrides) {
        SetEnvironmentVariableW(k.c_str(), v.c_str());
    }
    const std::wstring currentPath = GetEnvVarString(L"PATH");
    const std::wstring mergedPath = MergePathValue(delta.PrependPathEntries, currentPath);
    SetEnvironmentVariableW(L"PATH", mergedPath.c_str());
    return HasActiveMSVCEnvironment();
#endif
}

} // namespace Kite
