#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "settings_layout.hpp"

struct ImFont;

namespace spectra
{
class ShortcutConfig;
}

namespace spectra::ui
{
class ThemeManager;
}

namespace spectra::ui::settings
{

class SettingsStore;

class SettingsPanel
{
   public:
    void set_settings_store(SettingsStore* store);
    void set_theme_manager(ui::ThemeManager* tm) { theme_mgr_ = tm; }
    void set_shortcut_config(ShortcutConfig* sc) { shortcut_cfg_ = sc; }
    // SemiBold fonts for section headings (nullptr: the current font).
    void set_fonts(ImFont* section) { font_section_ = section; }

    bool is_visible() const { return visible_; }
    void set_visible(bool v)
    {
        visible_ = v;
        if (!v)
            cancel_shortcut_capture();
    }
    void open() { visible_ = true; }
    bool is_capturing_shortcut() const { return capturing_shortcut_; }
    void cancel_shortcut_capture()
    {
        capturing_shortcut_ = false;
        capturing_command_id_.clear();
        pending_conflict_cmd_.clear();
        pending_conflict_sc_.clear();
        pending_conflict_existing_cmd_.clear();
    }

    // Programmatically select a tab: 0=Appearance, 1=Shortcuts, 2=UI Defaults.
    // Safe to call from automation — takes effect on the next draw() call.
    void select_tab(int idx) { pending_tab_ = idx; }
    // Opens Settings on a tab with its field @p label under the heading @p section in view and
    // with the keyboard (ui/imgui/field_focus.hpp).
    void show_field(int tab, const char* section, const char* label);
    // Tab whose body was drawn last frame (0=Appearance, 1=Shortcuts, 2=UI Defaults).
    int active_tab() const { return active_tab_; }

    void draw();

    // "Reset all settings...": everything but shortcuts and what the user collected (recent
    // files, plugins, formula presets, last export).
    void reset_all_settings();

    // Every change of a key binding goes through here: applied, saved, and
    // picked up by the other windows (sync_shortcuts(), called by draw()).
    void edit_shortcuts(const std::function<void(ShortcutConfig&)>& change);
    void sync_shortcuts();

    // Text of the search box above the tabs (empty: tabs are shown).
    const std::string& search_query() const { return search_; }
    void               set_search_query(std::string q) { search_ = std::move(q); }

   private:
    // One searchable block of a tab.  With a search query every matching
    // section of every tab is drawn in one list instead of the tabs.
    struct Section
    {
        int         tab;
        const char* title;
        const char* keywords;
        void (SettingsPanel::*draw)();
    };
    static const Section* sections(size_t& count);

    void draw_section_heading(const char* title);
    void draw_search_results();
    void draw_appearance_tab();
    void draw_theme_section();
    void draw_palette_section();
    void draw_cvd_section();
    void draw_scale_section();
    void draw_motion_section();
    void draw_files_section();
    void draw_glass_section();
    void draw_appearance_footer();
    void draw_shortcuts_tab();
    void draw_shortcuts_footer();
    void draw_ui_defaults_tab();
    void draw_startup_section();
    void draw_plot_defaults_section();
    void draw_updates_section();
    bool shortcuts_match(const std::string& lowered_query) const;

    SettingsStore*    store_           = nullptr;
    ui::ThemeManager* theme_mgr_       = nullptr;
    ShortcutConfig*   shortcut_cfg_    = nullptr;
    bool              visible_         = false;
    bool              was_visible_     = false;   // to clear the search on close
    int               pending_tab_     = -1;      // tab to switch to (-1 = no pending switch)
    int               active_tab_      = 0;       // tab whose body is drawn
    int               recenter_frames_ = 0;       // frames left to re-center after opening
    float             body_max_h_      = 0.0f;    // height budget of the scrolling tab body
    float             body_origin_y_   = 0.0f;    // cursor y where the tab body starts
    char              filter_buf_[128] = {};
    SettingsVec2      last_pos_;   // window rect last frame
    SettingsVec2      last_size_;
    SettingsVec2      last_work_size_;
    // Natural tab-body height per tab (+ search results), measured when last
    // shown (-1 = unknown).
    float body_content_h_[4] = {-1.0f, -1.0f, -1.0f, -1.0f};

    ImFont*     font_section_ = nullptr;
    std::string search_;
    // Result of the last import / export / reload in the Files section.
    std::string files_status_;
    bool        files_status_error_ = false;
    std::string last_export_dir_;   // folder of the last theme / palette export

    uint64_t    shortcuts_revision_ = 0;   // of the bindings in shortcut_cfg_
    bool        capturing_shortcut_ = false;
    std::string capturing_command_id_;
    std::string pending_conflict_cmd_;
    std::string pending_conflict_sc_;
    std::string pending_conflict_existing_cmd_;
};

}   // namespace spectra::ui::settings
