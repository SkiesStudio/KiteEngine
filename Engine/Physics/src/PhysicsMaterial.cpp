#include <Kite/PhysicsMaterial.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace Kite {

    namespace {
        std::string TrimCopy(std::string_view sv) {
            size_t start = 0;
            while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) {
                ++start;
            }
            size_t end = sv.size();
            while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
                --end;
            }
            return std::string(sv.substr(start, end - start));
        }

        std::string ToLowerCopy(std::string_view sv) {
            std::string out(sv);
            for (char& c : out) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return out;
        }

        std::string ParseValueToken(std::string_view raw) {
            size_t start = raw.find_first_not_of(" \t\r\n\":");
            if (start == std::string_view::npos) return {};
            size_t end = raw.find_last_not_of(" \t\r\n\",");
            if (end == std::string_view::npos || end < start) return {};
            return std::string(raw.substr(start, end - start + 1));
        }

        std::string EscapeQuotedString(std::string_view sv) {
            std::string out;
            out.reserve(sv.size());
            for (char c : sv) {
                if (c == '\\' || c == '"') {
                    out.push_back('\\');
                }
                out.push_back(c);
            }
            return out;
        }
    } // namespace

    float PhysicsMaterial::CombineValues(float a, float b, PhysicsCombineMode modeA, PhysicsCombineMode modeB) noexcept {
        const float va = std::isfinite(a) ? a : 0.0f;
        const float vb = std::isfinite(b) ? b : 0.0f;
        switch (ResolveCombineMode(modeA, modeB)) {
            case PhysicsCombineMode::Max:      return std::max(va, vb);
            case PhysicsCombineMode::Multiply: return va * vb;
            case PhysicsCombineMode::Min:      return std::min(va, vb);
            case PhysicsCombineMode::Average:
            default:                           return 0.5f * (va + vb);
        }
    }

    const char* PhysicsMaterial::CombineModeToString(PhysicsCombineMode mode) noexcept {
        switch (mode) {
            case PhysicsCombineMode::Average:  return "Average";
            case PhysicsCombineMode::Min:      return "Min";
            case PhysicsCombineMode::Max:      return "Max";
            case PhysicsCombineMode::Multiply: return "Multiply";
            default:                           return "Average";
        }
    }

    bool PhysicsMaterial::CombineModeFromString(std::string_view text, PhysicsCombineMode& outMode) noexcept {
        const std::string lower = ToLowerCopy(TrimCopy(text));
        if (lower.empty()) return false;
        if (lower == "average" || lower == "0") {
            outMode = PhysicsCombineMode::Average;
            return true;
        }
        if (lower == "min" || lower == "minimum" || lower == "1") {
            outMode = PhysicsCombineMode::Min;
            return true;
        }
        if (lower == "max" || lower == "maximum" || lower == "2") {
            outMode = PhysicsCombineMode::Max;
            return true;
        }
        if (lower == "multiply" || lower == "mul" || lower == "3") {
            outMode = PhysicsCombineMode::Multiply;
            return true;
        }
        return false;
    }

    std::string PhysicsMaterial::Serialize(const PhysicsMaterial& mat) {
        const std::string safeName = mat.Name.empty() ? "PhysicsMaterial" : mat.Name;
        const std::string safeTag = mat.SurfaceTag.empty() ? "Default" : mat.SurfaceTag;

        std::ostringstream ss;
        ss << "PhysicsMaterial {\n";
        ss << "    name: \"" << EscapeQuotedString(safeName) << "\"\n";
        ss << "    friction: " << std::fixed << std::setprecision(4) << mat.Friction << "\n";
        ss << "    restitution: " << std::fixed << std::setprecision(4) << mat.Restitution << "\n";
        ss << "    density: " << std::fixed << std::setprecision(2) << mat.Density << "\n";
        ss << "    surfaceTag: \"" << EscapeQuotedString(safeTag) << "\"\n";
        ss << "    frictionCombine: \"" << CombineModeToString(mat.FrictionCombine) << "\"\n";
        ss << "    restitutionCombine: \"" << CombineModeToString(mat.RestitutionCombine) << "\"\n";
        ss << "}\n";
        return ss.str();
    }

    bool PhysicsMaterial::Deserialize(std::string_view source, PhysicsMaterial& outMat) {
        std::istringstream fin{ std::string(source) };
        std::string line;
        bool foundKey = false;
        while (std::getline(fin, line)) {
            const std::string trimmed = TrimCopy(line);
            if (trimmed.empty() || trimmed[0] == '#' || trimmed.rfind("//", 0) == 0) continue;

            const size_t colonPos = trimmed.find(':');
            if (colonPos == std::string::npos) continue;

            const std::string key = ToLowerCopy(TrimCopy(trimmed.substr(0, colonPos)));
            const std::string val = ParseValueToken(trimmed.substr(colonPos + 1));

            if (key == "name") {
                if (!val.empty()) outMat.Name = val;
                foundKey = true;
            } else if (key == "friction") {
                try {
                    const float parsed = std::stof(val);
                    if (std::isfinite(parsed)) {
                        outMat.Friction = std::max(0.0f, parsed);
                        foundKey = true;
                    }
                } catch (...) {}
            } else if (key == "restitution") {
                try {
                    const float parsed = std::stof(val);
                    if (std::isfinite(parsed)) {
                        outMat.Restitution = std::clamp(parsed, 0.0f, 1.0f);
                        foundKey = true;
                    }
                } catch (...) {}
            } else if (key == "density") {
                try {
                    const float parsed = std::stof(val);
                    if (std::isfinite(parsed) && parsed > 0.0f) {
                        outMat.Density = parsed;
                        foundKey = true;
                    }
                } catch (...) {}
            } else if (key == "surfacetag" || key == "surface_tag") {
                outMat.SurfaceTag = val.empty() ? "Default" : val;
                foundKey = true;
            } else if (key == "frictioncombine" || key == "friction_combine") {
                PhysicsCombineMode parsedMode = outMat.FrictionCombine;
                if (CombineModeFromString(val, parsedMode)) {
                    outMat.FrictionCombine = parsedMode;
                    foundKey = true;
                }
            } else if (key == "restitutioncombine" || key == "restitution_combine") {
                PhysicsCombineMode parsedMode = outMat.RestitutionCombine;
                if (CombineModeFromString(val, parsedMode)) {
                    outMat.RestitutionCombine = parsedMode;
                    foundKey = true;
                }
            }
        }
        if (outMat.SurfaceTag.empty()) {
            outMat.SurfaceTag = "Default";
        }
        return foundKey;
    }

    bool PhysicsMaterial::Save(const std::filesystem::path& path, const PhysicsMaterial& mat) {
        if (path.extension() == ".kiteasset") {
            return FileSystem::WriteTextFile(path, Serialize(mat));
        }
        std::ofstream fout(path);
        if (!fout.is_open()) return false;
        const std::string safeTag = mat.SurfaceTag.empty() ? "Default" : mat.SurfaceTag;
        fout << "# Kite Physics Material Asset\n";
        fout << "PhysicsMaterial:\n";
        fout << "  Friction: " << mat.Friction << "\n";
        fout << "  Restitution: " << mat.Restitution << "\n";
        fout << "  Density: " << mat.Density << "\n";
        fout << "  SurfaceTag: " << safeTag << "\n";
        fout << "  FrictionCombine: " << CombineModeToString(mat.FrictionCombine) << "\n";
        fout << "  RestitutionCombine: " << CombineModeToString(mat.RestitutionCombine) << "\n";
        fout.close();
        return true;
    }

    bool PhysicsMaterial::Load(const std::filesystem::path& path, PhysicsMaterial& outMat) {
        std::filesystem::path actualPath = path;
        if (!FileSystem::Exists(actualPath)) {
            if (actualPath.extension() == ".physmat") {
                actualPath.replace_extension(".kiteasset");
            }
        }
        const std::string content = FileSystem::ReadTextFile(actualPath);
        if (content.empty()) return false;
        outMat.Name = actualPath.stem().string();
        return Deserialize(content, outMat);
    }

    SurfaceTagRegistry& SurfaceTagRegistry::Get() {
        static SurfaceTagRegistry s_Instance;
        return s_Instance;
    }

    std::string SurfaceTagRegistry::NormalizeTag(std::string_view tag) {
        return ToLowerCopy(TrimCopy(tag));
    }

    uint32_t SurfaceTagRegistry::ComputeTagId(std::string_view tag) {
        const std::string normalized = NormalizeTag(tag);
        if (normalized.empty() || normalized == "default") {
            return 0u;
        }
        // FNV-1a 32-bit over canonical lowercase trimmed tag; 0u is reserved for Default.
        uint32_t hash = 2166136261u;
        for (unsigned char c : normalized) {
            hash ^= c;
            hash *= 16777619u;
        }
        return (hash == 0u) ? 1u : hash;
    }

    uint32_t SurfaceTagRegistry::Register(std::string_view tag) {
        const std::string trimmed = TrimCopy(tag);
        const std::string normalized = NormalizeTag(trimmed);
        if (normalized.empty() || normalized == "default") {
            return 0u;
        }

        std::lock_guard<std::mutex> lock(m_Mutex);
        if (auto it = m_NormalizedTagToId.find(normalized); it != m_NormalizedTagToId.end()) {
            return it->second;
        }

        uint32_t id = ComputeTagId(normalized);
        while (id == 0u || m_IdToTag.contains(id)) {
            ++id;
            if (id == 0u) ++id;
        }

        m_NormalizedTagToId.emplace(normalized, id);
        m_IdToTag.emplace(id, trimmed);
        return id;
    }

    uint32_t SurfaceTagRegistry::Find(std::string_view tag) const {
        const std::string normalized = NormalizeTag(tag);
        if (normalized.empty() || normalized == "default") {
            return 0u;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (auto it = m_NormalizedTagToId.find(normalized); it != m_NormalizedTagToId.end()) {
            return it->second;
        }
        return ComputeTagId(normalized);
    }

    std::string SurfaceTagRegistry::Resolve(uint32_t tagId) const {
        if (tagId == 0u) {
            return "Default";
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (auto it = m_IdToTag.find(tagId); it != m_IdToTag.end()) {
            return it->second;
        }
        return {};
    }

    bool SurfaceTagRegistry::Contains(std::string_view tag) const {
        const std::string normalized = NormalizeTag(tag);
        if (normalized.empty() || normalized == "default") {
            return true;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_NormalizedTagToId.contains(normalized);
    }

    bool SurfaceTagRegistry::Contains(uint32_t tagId) const {
        if (tagId == 0u) {
            return true;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_IdToTag.contains(tagId);
    }

    std::vector<std::pair<uint32_t, std::string>> SurfaceTagRegistry::GetAllRegisteredTags() const {
        std::lock_guard<std::mutex> lock(m_Mutex);
        std::vector<std::pair<uint32_t, std::string>> result;
        result.reserve(m_IdToTag.size() + 1u);
        result.emplace_back(0u, "Default");
        for (const auto& [id, name] : m_IdToTag) {
            result.emplace_back(id, name);
        }
        return result;
    }

    void SurfaceTagRegistry::Clear() {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_IdToTag.clear();
        m_NormalizedTagToId.clear();
    }

} // namespace Kite
