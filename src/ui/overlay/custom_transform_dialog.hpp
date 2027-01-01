#pragma once
#ifdef SPECTRA_USE_IMGUI

    #include <cstddef>
    #include <cstdint>
    #include <functional>
    #include <optional>
    #include <spectra/fwd.hpp>
    #include <string>
    #include <vector>

    #include "core/live_objects.hpp"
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

// Radio buttons for where a transform's result goes: same plot, new subplot,
// replace source.  `can_replace` false (one result from several series)
// disables the last one.  True when `mode` was changed.
// `same_plot` is the text of the first one.
bool draw_transform_output_choice(SeriesTransformMode& mode,
                                  bool                 can_replace = true,
                                  const char*          same_plot   = "Same plot");

// A combo box for the unit that x is read in by what works with time (the FFT,
// lowpass, deriv, integ).  "Auto" says which one x_time_unit() finds on `axes`.
// True when `unit` was changed.
bool draw_time_unit_choice(SpectrumTimeUnit& unit, const Axes* axes);

// Puts `text` into `formula` at [begin, end) (a selection, or the cursor when
// they are equal), with " + " where it would otherwise touch an operand.
// Returns the cursor position after the inserted text.
size_t insert_into_formula(std::string& formula, size_t begin, size_t end, const std::string& text);

// What a formula gives, for the dialog's plot.
struct FormulaPreview
{
    std::string         source;   // the series whose samples it is computed on
    std::vector<double> x;        // as stored in the result, relative to its offset
    std::vector<double> y;
    size_t              samples = 0;   // of the whole series; x and y have at most MAX_SAMPLES
    size_t              gaps    = 0;   // samples without a value among those
    double              lo = 0.0, hi = 0.0;   // range of the finite values
    double              rms = 0.0;            // of the finite values

    static constexpr size_t MAX_SAMPLES = 100000;
};

// The line under the dialog's plot: "Result: -21.58 to 351, RMS 62.1".  A formula that
// runs on several series (`one_result` false) says for which one.
std::string formula_preview_text(const FormulaPreview& preview, bool one_result);

// ─── Custom Formula dialog ──────────────────────────────────────────────────
//
// Makes a series from a formula.  The figure's series are buttons that insert
// their name at the cursor; starters are whole formulas made from them; a small
// plot shows the result while typing.
//
// A formula that reads y runs on each series chosen under APPLY TO, like a
// menu transform.  One that reads other series and not y (speed - target)
// gives one series, at the times of all the series it names.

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
    // choices below no longer name what the user picked.
    bool layout_changed() const;

    // Set fonts (called once after font loading)
    void set_fonts(ImFont* body, ImFont* heading);

    // Apply records one undoable step here (may be null).
    void set_undo_manager(UndoManager* undo) { undo_manager_ = undo; }
    // Where the result goes, shared with the Transforms menu.
    void set_output_binding(std::function<SeriesTransformMode()>     get,
                            std::function<void(SeriesTransformMode)> set)
    {
        get_output_ = std::move(get);
        set_output_ = std::move(set);
    }
    // The unit of x, shared with the spectra (Spectrum Time Unit).
    void set_time_unit_binding(std::function<SpectrumTimeUnit()>     get,
                               std::function<void(SpectrumTimeUnit)> set)
    {
        get_time_unit_ = std::move(get);
        set_time_unit_ = std::move(set);
    }
    void set_series_transform_hooks(SeriesTransformHooks hooks) { hooks_ = std::move(hooks); }
    // Where Save Preset keeps presets across restarts (may be null: session only).
    void set_settings_store(settings::SettingsStore* store) { settings_ = store; }

    // Save Preset / Delete as the buttons do (tests / automation).
    void               set_name(const std::string& name);
    void               save_preset();
    void               delete_preset(const std::string& name);
    const std::string& preset_status() const { return preset_status_; }

    // Choose the menu's targets under APPLY TO.  Call after open().
    void preselect(const SeriesTransformTargets& targets);

    // Series the Apply button transforms: the chosen ones, or, when
    // gives_one_result(), the one whose samples the result has.
    std::vector<SeriesTransformTarget> current_targets() const;

    // Formula editing (tests / automation).
    void               set_formula(const std::string& formula);
    std::string        formula() const { return formula_buf_; }
    bool               formula_valid() const { return formula_valid_; }
    const std::string& validation_error() const { return validation_error_; }   // why not valid
    void               set_computes_x(bool x);   // the formula computes x instead of y
    // The formula reads other series and not y: one result, see above.
    bool gives_one_result() const { return one_result_; }

    // The text the button of series k (figure order: s<k>) inserts: its name,
    // or s<k>_y when the name does not mean this series in a formula.
    std::string insert_name(size_t k) const;
    // Formulas made from the figure's series, the chosen ones first.
    std::vector<std::string> starters() const;
    // Replaces the selection, or inserts at the cursor.
    void insert_at_cursor(const std::string& text);
    void set_cursor(size_t begin, size_t end);

    // "Same plot" as another 2D plot of the figure, an index into Figure::axes(), until
    // the dialog opens again.
    void put_result_in_plot(size_t index) { result_plot_ = index; }
    // That plot, or null: the result goes to the plot of its source.  Also null when its x
    // axis counts time in another way than that of the source.
    Axes* result_plot() const;

    // The result on the first of current_targets(); empty when there is none.
    FormulaPreview preview() const;

    // preview() as the dialog shows it at time `now` (seconds): computed again
    // when the formula changed, and at most four times a second when only the
    // data did.
    const FormulaPreview& shown_preview(double now);

    // Applies the formula as the Apply button does; false when nothing applied.
    bool apply();
    // After apply(): "3999 of 3999 samples have no value and are left as gaps"
    // when the formula gave NaN where the series had values (sqrt(-1)), else "".
    // Also shown as a warning toast when a toast queue is set.
    const std::string& apply_gaps() const { return apply_gaps_; }
    void               set_toast_queue(ToastQueue* toasts) { toasts_ = toasts; }

   private:
    void draw_presets();
    void draw_series();
    // Returns where the message under the field begins.
    float draw_formula();
    void  draw_targets();
    void  draw_plot_choice(bool enabled);
    // The message, the plot and its line have one height together, so that a formula does
    // not move what is below: the plot gives way to a long message.
    void draw_preview(float message_top);
    void draw_reference();
    void draw_name();
    void draw_action_buttons(float avail);
    void section_label(const char* text);
    // A row of small buttons that wraps at the window's edge.
    bool chip(const char* text, bool first);
    void validate_formula();

    // The figure's series, in formula order (s0, s1, ...).
    void refresh_series_info();
    bool series_changed() const;
    // Series k with its axes, or nulls when it is gone or has no x-y data.
    SeriesTransformTarget target(size_t k) const;
    SeriesTransformMode   output() const;
    // The plot of the series under current_targets(), an index into Figure::axes(); none
    // when they are in several.
    std::optional<size_t> source_plot() const;
    // True when a result can go to plot `index`, see result_plot().
    bool             can_put_result_in(size_t index) const;
    SpectrumTimeUnit time_unit() const { return get_time_unit_ ? get_time_unit_() : unit_; }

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
    bool        one_result_            = false;
    bool        reads_seconds_         = false;   // it uses deriv, mean or others over time
    size_t      base_series_           = 0;   // when one_result_: whose plot and x offset it has
    std::string result_times_;                // when one_result_: "speed and target"
    std::string starter_;                     // the starter the formula was set to

    // Selection of the formula field, kept while a button has the focus.
    size_t cursor_begin_   = 0;
    size_t cursor_end_     = 0;
    bool   restore_cursor_ = false;   // focus the field and put the cursor back

    bool apply_to_x_ = false;   // the formula computes x (default: y)

    std::optional<size_t> result_plot_;   // see put_result_in_plot()

    struct SeriesInfo
    {
        SeriesRef<Series> series;
        std::string       label;
        std::string       insert_name;
        size_t            axes_index = 0;
        bool              usable     = false;   // x-y data, not a reference line
        bool              states     = false;   // a strip of states, only to compare with
        bool              chosen     = false;   // under APPLY TO
    };
    std::vector<SeriesInfo> series_info_;

    // instance_id() of every axes() entry at the last refresh (null as 0):
    // layout_changed() compares it with the figure's current axes.
    std::vector<std::uint64_t> axes_ids_;

    // The preview is computed again when what it shows changed, and at most
    // four times a second when only the data did (a live series).
    FormulaPreview preview_;
    std::string    preview_key_;
    std::uint64_t  preview_data_ = 0;   // the newest change_generation() it shows
    double         preview_time_ = 0.0;

    UndoManager*                             undo_manager_ = nullptr;
    std::function<SeriesTransformMode()>     get_output_;
    std::function<void(SeriesTransformMode)> set_output_;
    std::function<SpectrumTimeUnit()>        get_time_unit_;
    std::function<void(SpectrumTimeUnit)>    set_time_unit_;
    SeriesTransformMode      local_output_ = SeriesTransformMode::Copy;   // when no binding is set
    SpectrumTimeUnit         unit_         = SpectrumTimeUnit::Auto;      // the same
    SeriesTransformHooks     hooks_;
    settings::SettingsStore* settings_ = nullptr;

    // Fonts
    ImFont* font_body_    = nullptr;
    ImFont* font_heading_ = nullptr;
};

}   // namespace spectra::ui

#endif
