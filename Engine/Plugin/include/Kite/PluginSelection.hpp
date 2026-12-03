#pragma once
#include <Kite/Export.hpp>

#include <Kite/Plugin.hpp>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Kite::Plugin {

struct ApplyReport {
    bool Applied = false;
    std::string Error;
    Resolution Resolved;
};

// UI-independent transaction model for the Plugins window.  Draft contains
// explicit user choices; dependencies are resolved by the production resolver
// and never written back as explicit selections.
class SelectionModel {
public:
    KITE_API SelectionModel(Catalog catalog, ProductKind product, std::vector<std::string> desired = {});

    const Catalog& GetCatalog() const { return m_Catalog; }
    ProductKind GetProduct() const { return m_Product; }
    const std::vector<std::string>& Desired() const { return m_Desired; }
    const std::vector<std::string>& Draft() const { return m_Draft; }
    const Resolution& DraftResolution() const { return m_DraftResolution; }
    const std::string& LastError() const { return m_LastError; }

    KITE_API bool IsDesired(std::string_view id) const;
    KITE_API bool IsDraft(std::string_view id) const;
    bool HasDraftChanges() const { return m_Draft != m_Desired; }

    // A dependent explicit selection prevents removing its required plugin.
    // This keeps a checkbox transaction valid and lets the UI show the reason.
    KITE_API bool SetDraftSelected(std::string_view id, bool selected);
    KITE_API ApplyReport Apply();
    KITE_API void Revert();
    KITE_API void RefreshCatalog(Catalog catalog);
    KITE_API std::vector<std::string> DependentSelections(std::string_view id) const;
    KITE_API bool RemoveDraftWithDependents(std::string_view id);

    // Returns a stable explanation suitable for a row in the Plugins window.
    // Empty means the plugin is neither selected nor a known dependency.
    KITE_API std::string DependencyReason(std::string_view id) const;

private:
    KITE_API bool Contains(const std::vector<std::string>& ids, std::string_view id) const;
    KITE_API const Manifest* Find(std::string_view id) const;
    KITE_API bool Requires(std::string_view root, std::string_view dependency,
                  std::vector<std::string>& visiting) const;
    KITE_API void RecomputeDraftResolution();

    Catalog m_Catalog;
    ProductKind m_Product = ProductKind::Editor;
    std::vector<std::string> m_Desired;
    std::vector<std::string> m_Draft;
    Resolution m_DraftResolution;
    std::string m_LastError;
};

} // namespace Kite::Plugin
