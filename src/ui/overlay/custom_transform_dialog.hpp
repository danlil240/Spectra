#pragma once
#ifdef SPECTRA_USE_IMGUI

    #include <cstdint>
    #include <functional>
    #include <spectra/fwd.hpp>
    #include <string>
    #include <vector>

    #include "ui/commands/series_transform.hpp"

struct ImFont;

namespace spectra
{
class UndoManager;
}

namespace spectra::ui::settings
{
class SettingsStore;
}

namespace spectra::ui
{

class ToastQueue;

// True when `formula` reads other series (s0_y, a series name): such a
// preset needs the series of a figure.
bool formula_reads_series(const std::string& formula);

// Lists a formula in the Transforms menu as `name` (TransformRegistry).  A
// formula that reads other series gets a copy of `series_from`'s series.
// False when the formula does not compile or the name is empty.
bool register_formula_preset(const std::string& name,
                             const std::string& formula,
                             bool               to_x,
                             const Figure*      series_from = nullptr);

// ─── Custom Transform Dialog ────────────────────────────────────────────────
//
// A popup window that allows users to create custom data transformations
// by writing mathematical formulas. The dialog provides:
//   - A text input for the formula
//   - A list of available variables (series data, x, y, etc.)
//   - A list of available math functions
//   - Live syntax validation with error feedback
//   - Preview of the transformation result
//   - Optional name for saving as a reusable transform

class CustomTransformDialog
{
   public:
    CustomTransformDialog() = default;

    // Open the dialog for a specific figure
    void open(Figure* figure);

    // Close the dialog
    void close();

    // Draw the dialog (call every frame when open)
    void draw();

    // Check if the dialog is open
    bool is_open() const { return open_; }

    // True when an axes was added or removed while the dialog was open: the
    // target indices below no longer name what the user picked.
    bool layout_changed() const;

    // Set fonts (called once after font loading)
    void set_fonts(ImFont* body, ImFont* heading, ImFont* title);

    // Apply records one undoable step here (may be null).
    void set_undo_manager(UndoManager* undo) { undo_manager_ = undo; }
    // Shared "Overwrite current series" choice (Transforms menu setting).
    void set_overwrite_binding(std::function<bool()> get, std::function<void(bool)> set)
    {
        get_overwrite_ = std::move(get);
        set_overwrite_ = std::move(set);
    }
    void set_series_transform_hooks(SeriesTransformHooks hooks) { hooks_ = std::move(hooks); }
    // Where Save Preset keeps presets across restarts (may be null: session only).
    void set_settings_store(settings::SettingsStore* store) { settings_ = store; }

    // Save Preset / Delete as the buttons do (tests / automation).
    void               set_name(const std::string& name);
    void               save_preset();
    void               delete_preset(const std::string& name);
    const std::string& preset_status() const { return preset_status_; }

    // Point the APPLY TO selectors at the menu's targets: a single selected
    // series, else the axes of the targets (all visible series).  Call after open().
    void preselect(const SeriesTransformTargets& targets);

    // Series the Apply button transforms with the current selectors.
    std::vector<SeriesTransformTarget> current_targets() const;

    // Formula editing (tests / automation).
    void               set_formula(const std::string& formula);
    bool               formula_valid() const { return formula_valid_; }
    const std::string& validation_error() const { return validation_error_; }   // why not valid
    // Applies the formula as the Apply button does; false when nothing applied.
    bool apply();
    // After apply(): "3999 of 3999 samples have no value and are left as gaps"
    // when the formula gave NaN where the series had values (sqrt(-1)), else "".
    // Also shown as a warning toast when a toast queue is set.
    const std::string& apply_gaps() const { return apply_gaps_; }
    void               set_toast_queue(ToastQueue* toasts) { toasts_ = toasts; }

   private:
    void draw_formula_input();
    void draw_variable_reference();
    void draw_function_reference();
    // Adds a snippet at the end of the formula ("a + snippet" after an operand).
    void insert_snippet(const char* snip);
    void draw_preview();
    void draw_action_buttons(float avail);
    void validate_formula();
    void apply_transform();

    // Collect available variables from the figure's series
    void refresh_series_info();

    bool    open_         = false;
    bool    reset_scroll_ = false;   // start the body at the top on (re)open
    Figure* figure_       = nullptr;

    // Formula input
    char        formula_buf_[1024] = {};
    char        name_buf_[256]     = {};
    std::string validation_error_;
    std::string apply_gaps_;
    ToastQueue* toasts_ = nullptr;
    std::string preset_status_;
    bool        preset_status_is_warn_ = false;
    bool        formula_valid_         = false;
    bool        formula_changed_       = true;

    // Target configuration
    int  target_axes_   = 0;       // Which axes to apply to (-1 = all)
    int  target_series_ = -1;      // Which series to apply to (-1 = all visible)
    bool apply_to_x_    = false;   // Apply formula to x (default: y)

    // Series information for the variable reference panel
    struct SeriesInfo
    {
        std::string label;
        std::string formula_name;   // series_formula_name() of the label; "" when unnamed
        size_t      point_count  = 0;
        int         axes_index   = 0;
        int         series_index = 0;
    };
    std::vector<SeriesInfo> series_info_;

    // instance_id() of every axes() entry at the last refresh (null as 0):
    // layout_changed() compares it with the figure's current axes.
    std::vector<std::uint64_t> axes_ids_;

    UndoManager*              undo_manager_ = nullptr;
    std::function<bool()>     get_overwrite_;
    std::function<void(bool)> set_overwrite_;
    bool                      local_overwrite_ = false;   // when no binding is set
    SeriesTransformHooks      hooks_;
    settings::SettingsStore*  settings_ = nullptr;

    // Fonts
    ImFont* font_body_    = nullptr;
    ImFont* font_heading_ = nullptr;
    ImFont* font_title_   = nullptr;
};

}   // namespace spectra::ui

#endif
