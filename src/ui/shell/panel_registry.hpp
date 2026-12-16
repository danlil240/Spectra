#pragma once
#ifdef SPECTRA_USE_IMGUI
    #include <cstdint>
    #include <map>
    #include <memory>
    #include <string>
    #include <string_view>
    #include <unordered_map>
    #include <vector>
    #include "ui/shell/panel.hpp"

namespace spectra::ui::shell
{
class PanelRegistry
{
   public:
    PanelRegistry()  = default;
    ~PanelRegistry() = default;

    PanelRegistry(const PanelRegistry&)            = delete;
    PanelRegistry& operator=(const PanelRegistry&) = delete;

    Panel* add(std::unique_ptr<Panel> p);
    // The same, placed before the panel @p before_id in menus and the nav rail
    // (at the end when there is none).
    Panel* add_before(std::unique_ptr<Panel> p, std::string_view before_id);
    // Removes and destroys the panel with @p id.  Not during draw_all().
    bool   remove(std::string_view id);
    Panel* find(std::string_view id) const;
    bool   set_visible(std::string_view id, bool v);
    bool   toggle(std::string_view id);

    void draw_all();

    std::vector<Panel*>      all() const;
    std::vector<Panel*>      in_category(std::string_view cat) const;
    std::vector<std::string> categories() const;

    std::map<std::string, bool> capture_visibility() const;
    void                        apply_visibility(const std::map<std::string, bool>& v);

    // Changes with every add and remove (menus built from a snapshot rebuild).
    uint64_t revision() const { return revision_; }

   private:
    std::vector<std::unique_ptr<Panel>>     panels_;
    std::unordered_map<std::string, Panel*> by_id_;
    uint64_t                                revision_ = 0;
};
}   // namespace spectra::ui::shell
#endif   // SPECTRA_USE_IMGUI
