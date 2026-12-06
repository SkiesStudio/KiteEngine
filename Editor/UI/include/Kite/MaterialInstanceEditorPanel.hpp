#pragma once

#include <Kite/MaterialInstance.hpp>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace Kite {

    class MaterialInstanceEditorPanel {
    public:
        struct UndoCommand {
            std::string Label;
            MaterialInstanceDocument Before;
            MaterialInstanceDocument After;
        };

        MaterialInstanceEditorPanel() = default;
        ~MaterialInstanceEditorPanel() = default;

        bool OpenFile(const std::filesystem::path& path);
        void SetDocument(const MaterialInstanceDocument& doc,
                         std::optional<std::filesystem::path> filePath = std::nullopt,
                         const MaterialInstanceLookupFn& lookupFn = nullptr);
        void Clear();

        bool Save(std::string* outError = nullptr);

        // Pure-CPU editable operations with Undo/Redo support
        bool SetScalarOverride(const std::string& paramName, const MaterialValue& value, std::string label = "Edit Scalar Override");
        bool ClearScalarOverride(const std::string& paramName);
        bool SetTextureOverride(const std::string& slotName, const std::string& texturePath);
        bool ClearTextureOverride(const std::string& slotName);
        bool SetStaticSwitchOverride(const std::string& switchName, bool value);
        bool ClearStaticSwitchOverride(const std::string& switchName);
        bool ResetAllToParent();

        bool CanUndo() const noexcept { return !m_UndoStack.empty(); }
        bool CanRedo() const noexcept { return !m_RedoStack.empty(); }
        bool Undo();
        bool Redo();

        bool IsDirty() const noexcept { return m_Document != m_SavedDocument; }
        bool IsLoaded() const noexcept { return m_Loaded; }
        bool IsOpen() const noexcept { return m_Open; }
        void SetOpen(bool open) noexcept { m_Open = open; }

        const MaterialInstanceDocument& Document() const noexcept { return m_Document; }
        const ResolvedMaterialInstance& Resolved() const noexcept { return m_Resolved; }
        bool IsResolvedValid() const noexcept { return m_ResolvedValid; }
        const std::string& Diagnostic() const noexcept { return m_Diagnostic; }
        const std::optional<std::filesystem::path>& CurrentPath() const noexcept { return m_FilePath; }

        void SetOnOpenMasterCallback(std::function<void(const std::filesystem::path&)> callback) {
            m_OnOpenMasterCallback = std::move(callback);
        }
        void SetOnSavedCallback(std::function<void(const std::filesystem::path&)> callback) {
            m_OnSavedCallback = std::move(callback);
        }

        void OnImGuiRender(bool* pOpen = nullptr);

    private:
        void RefreshResolved();
        void PushUndoAndApply(std::string label, const MaterialInstanceDocument& nextDoc);

        bool m_Open = false;
        bool m_Loaded = false;
        bool m_ResolvedValid = false;
        std::optional<std::filesystem::path> m_FilePath;
        MaterialInstanceLookupFn m_LookupFn;
        MaterialInstanceDocument m_Document;
        MaterialInstanceDocument m_SavedDocument;
        ResolvedMaterialInstance m_Resolved;
        std::string m_Diagnostic;
        std::vector<UndoCommand> m_UndoStack;
        std::vector<UndoCommand> m_RedoStack;
        std::function<void(const std::filesystem::path&)> m_OnOpenMasterCallback;
        std::function<void(const std::filesystem::path&)> m_OnSavedCallback;
    };

} // namespace Kite
