#pragma once
#include <Kite/WorldRegionEdit.hpp>
#include <Kite/WorldStream.hpp>
#include <Kite/SceneSerializer.hpp>
#include <Kite/FileSystem.hpp>
#include <Kite/WorldPartitionDocument.hpp>

namespace Kite::Editor {
    // Preserve the complete source outside the transient preview scene.
    class WorldRegionSession {
    public:
        bool Open(const std::filesystem::path& source, std::set<uint64_t> visible, std::string& error) {
            auto text = FileSystem::ReadTextFile(source);
            WorldRegionEdit next;
            if (!next.Begin(text, std::move(visible), error)) return false;
            auto preview = Decode(next.Region(), error);
            if (!preview) return false;
            m_Source = source;
            m_Base = SHA256Hasher::ComputeString(text);
            m_Edit = std::move(next);
            m_Preview = std::move(preview);
            m_Saved = SHA256Hasher::ComputeString(m_Edit.Complete());
            return true;
        }

        Scene& Preview() const { return *m_Preview; }
        std::shared_ptr<Scene> PlayCopy() const { return Scene::Copy(m_Preview); }
        bool Dirty() const { return SHA256Hasher::ComputeString(m_Edit.Complete()) != m_Saved; }
        bool Commit(const std::set<uint64_t>& removed, std::string& error) {
            if (!m_Preview || WorldStream::Get(*m_Preview)) { error = "Invalid preview state"; return false; }
            return m_Edit.Apply(SceneSerializer(m_Preview.get()).SerializeToString(), removed, error);
        }
        bool Undo(std::string& error) { return Restore(false,error); }
        bool Redo(std::string& error) { return Restore(true,error); }
    private:
        bool Restore(bool redo,std::string& error) {
            auto next = m_Edit;
            if (!(redo ? next.Redo() : next.Undo())) return false;
            auto preview = Decode(next.Region(), error);
            if (!preview) return false;
            m_Edit = std::move(next);
            m_Preview = std::move(preview);
            return true;
        }
    public:
        bool SaveAs(const std::filesystem::path& target, std::string& error) {
            if (m_Base != SHA256Hasher::ComputeString(FileSystem::ReadTextFile(m_Source))) {
                error = "World authoring revision conflict";
                return false;
            }
            const auto text = m_Edit.Complete();
            if (!Write(target, text, error)) return false;
            m_Saved = SHA256Hasher::ComputeString(text);
            m_Source = target;
            m_Base = SHA256Hasher::ComputeString(FileSystem::ReadTextFile(target));
            return true;
        }
        static bool Write(const std::filesystem::path& path, const std::string& text, std::string& error) {
            WorldRecords verified;
            if (!verified.Parse(text, error)) return false;
            SceneData header;
            if (!WorldPartitionDocument::BeginLoad(header, text, &error) || !WorldPartitionDocument::Get(header)) return false;
            return FileSystem::WriteIdentifiedTextFile(path, text, &error);
        }
    private:
        static std::shared_ptr<Scene> Decode(const std::string& text, std::string& error) {
            auto scene = std::make_shared<Scene>();
            if (!SceneSerializer(scene.get()).DeserializeFromString(text)) {
                error = "Cannot decode region";
                return {};
            }
            return scene;
        }
        WorldRegionEdit m_Edit;
        std::shared_ptr<Scene> m_Preview;
        std::filesystem::path m_Source;
        SHA256Digest m_Base, m_Saved;
    };
}
