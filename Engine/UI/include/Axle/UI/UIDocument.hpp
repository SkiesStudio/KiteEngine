#pragma once
#include <Axle/UI/UINode.hpp>
#include <Axle/UI/UICanvasMapping.hpp>
#include <Axle/UI/UIDataContext.hpp>
#include <Axle/UI/UIDocumentDef.hpp>
#include <memory>
#include <vector>
#include <unordered_map>
#include <filesystem>

namespace Axle {

    struct UIPropertyBinding {
        UINode*       TargetNode = nullptr;
        std::string   PropertyName;
        UIBindingType Type = UIBindingType::Direct;
        std::string   SourceKey;
        std::vector<std::string> SourceKeys;
        std::string   TemplateText;
        std::string   TrueValue;
        std::string   FalseValue;
        std::string   DefaultValue;

        UIDataValue   LastValue{};
        bool          HasEvaluated = false;
    };

    class UIDocument {
    public:
        UIDocument();
        ~UIDocument() = default;
        UIDocument(UIDocument&&) noexcept = default;
        UIDocument& operator=(UIDocument&&) noexcept = default;

        template<typename T, typename... Args>
        T* CreateNode(UINode* parent, Args&&... args) {
            auto node = std::make_unique<T>(std::forward<Args>(args)...);
            T* rawPtr = node.get();
            rawPtr->UID = AllocateNodeUID();
            if (parent) {
                rawPtr->Parent = parent;
                parent->Children.push_back(rawPtr);
            } else if (!m_RootNode) {
                m_RootNode = rawPtr;
            }
            m_NodeArena.push_back(std::move(node));
            m_UIDMap[rawPtr->UID] = rawPtr;
            m_IsDirty = true;
            m_LayoutDirty = true;
            return rawPtr;
        }

        void Clear();
        void RebuildIDMap();
        UINode* FindNodeByID(const std::string& id) const;
        UINode* FindNodeByUID(UINodeUID uid) const;

        UIDocumentDef ToDefinition() const;
        void LoadFromDefinition(const UIDocumentDef& def);
        std::shared_ptr<UIDocument> CloneIsolated() const;
        static std::shared_ptr<UIDocument> FromDefinition(const std::shared_ptr<const UIDocumentDef>& def);

        uint64_t GetFileIdentityUUID() const noexcept { return m_FileIdentityUUID; }
        void SetFileIdentityUUID(uint64_t uuid) noexcept { m_FileIdentityUUID = uuid; }

        void UpdateLayout(const glm::vec2& viewportSize, bool force = false);
        void UpdateLayout(const UICanvasMapping& mapping, bool force = false);
        const UICanvasMapping& GetLastMapping() const noexcept { return m_LastMapping; }
        const std::vector<UINodeUID>& GetDisplayOrder() const noexcept { return m_DisplayOrder; }
        void MarkLayoutDirty() { m_LayoutDirty = true; }
        bool IsLayoutDirty() const { return m_LayoutDirty; }
        void Render(Canvas2D& canvas);

        void AddBinding(const UIPropertyBinding& binding) { m_Bindings.push_back(binding); }
        const std::vector<UIPropertyBinding>& GetBindings() const { return m_Bindings; }
        void EvaluateBindings(const UIDataContext& context);
        bool ProcessInput(const glm::vec2& mousePos, bool mouseDown, bool mouseClicked, const UIDataContext& context);
        bool NavigateFocus(std::string_view direction);
        bool ActivateFocusedButton(const UIDataContext& context);

        void SetFilePath(const std::string& path);
        const std::string& GetFilePath() const { return m_FilePath; }
        bool CheckAndHotReload();

        bool IsDirty() const { return m_IsDirty; }
        void SetDirty(bool dirty = true) { m_IsDirty = dirty; }

        std::string Serialize() const;
        bool SaveToFile(const std::string& path = "");
        bool LoadFromFile(const std::string& path);

        UINode* GetRootNode() const { return m_RootNode; }
        void SetRootNode(UINode* root) { m_RootNode = root; }
        float GetComputedDPIScale() const { return m_ComputedDPIScale; }
        const std::shared_ptr<UIFont>& GetDefaultFont() const { return m_DefaultFont; }
        void SetDefaultFont(const std::shared_ptr<UIFont>& font) { m_DefaultFont = font; }

        size_t GetNodeCount() const { return m_NodeArena.size(); }

    private:
        UINodeUID AllocateNodeUID();

    private:
        UINode* m_RootNode = nullptr;
        std::vector<std::unique_ptr<UINode>> m_NodeArena;
        std::unordered_map<std::string, UINode*> m_IDMap;
        std::unordered_map<UINodeUID, UINode*> m_UIDMap;
        std::vector<UINodeUID> m_DisplayOrder;
        std::vector<UIPropertyBinding> m_Bindings;
        std::shared_ptr<UIFont> m_DefaultFont;

        uint64_t m_NextNodeUID = 1;
        uint64_t m_FileIdentityUUID = 0;
        std::string m_FilePath;
        std::filesystem::file_time_type m_LastWriteTime{};
        UICanvasMapping m_LastMapping{};
        float m_ComputedDPIScale = 1.0f;
        bool m_IsDirty = false;

        bool m_LayoutDirty = true;
    };

} // namespace Axle
