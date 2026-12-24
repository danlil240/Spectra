#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace spectra
{

/**
 * TabBar - the list of figure tabs of a window: titles, order, active tab.
 *
 * FigureManager keeps it in sync; the pane tab headers draw the tabs.
 */
class TabBar
{
   public:
    struct TabInfo
    {
        std::string title;
        bool        can_close   = true;
        bool        is_modified = false;

        TabInfo(const std::string& t, bool close = true, bool modified = false)
            : title(t), can_close(close), is_modified(modified)
        {
        }
    };

    using TabChangeCallback = std::function<void(size_t new_index)>;
    using TabCloseCallback  = std::function<void(size_t index)>;

    TabBar();
    ~TabBar() = default;

    // Disable copying
    TabBar(const TabBar&)            = delete;
    TabBar& operator=(const TabBar&) = delete;

    // Tab management
    size_t add_tab(const std::string& title, bool can_close = true);
    void   remove_tab(size_t index);
    void   clear_tabs();
    // Replace all tabs without calling the callbacks.
    void               set_tabs(const std::vector<std::string>& titles, size_t active);
    void               set_tab_title(size_t index, const std::string& title);
    const std::string& get_tab_title(size_t index) const;

    // State queries
    size_t get_tab_count() const { return tabs_.size(); }
    size_t get_active_tab() const { return active_tab_; }
    void   set_active_tab(size_t index);
    bool   has_active_tab() const { return active_tab_ < tabs_.size(); }

    // Callbacks
    void set_tab_change_callback(TabChangeCallback callback) { on_tab_change_ = callback; }
    void set_tab_close_callback(TabCloseCallback callback) { on_tab_close_ = callback; }

    // Modified indicator
    void set_tab_modified(size_t index, bool modified);
    bool is_tab_modified(size_t index) const;

   private:
    std::vector<TabInfo> tabs_;
    size_t               active_tab_ = 0;

    TabChangeCallback on_tab_change_;
    TabCloseCallback  on_tab_close_;
};

}   // namespace spectra
