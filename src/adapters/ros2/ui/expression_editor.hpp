#pragma once

// ExpressionEditor — ImGui panel for editing computed series (expressions over
// message fields).
//
// Provides:
//   - Multi-line expression input with `$` field completion and an inline
//     error banner (message and column)
//   - Target plot (the active plot, a new plot, or a numbered plot) and an
//     optional series name
//   - Variable table: where every `$variable` of the expression reads from
//   - Explicit variable bindings ("$ax" = topic + field) for short names
//   - Preset save/load/delete with a scrollable list
//   - Syntax reference
//
// The editor owns no plot.  Apply hands the expression to its owner,
// which adds a line to a plot and answers with an error text, or an empty one when it worked.
//
// All ImGui code is gated on SPECTRA_USE_IMGUI.  Without ImGui the class
// still compiles but draw() is a no-op.
//
// Thread-safety:
//   Not thread-safe — must be called from the render thread.

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "math/expression_engine.hpp"

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// VariableBindingRequest — a variable bound to a (topic, field) pair: issued
// by the "Add binding" form, and returned by the variable resolver to show
// where a variable reads from.
// ---------------------------------------------------------------------------

struct VariableBindingRequest
{
    std::string var_name;     // e.g. "$ax"
    std::string topic;        // e.g. "/imu"
    std::string field_path;   // e.g. "linear_acceleration.x"
    std::string type_name;    // optional; empty = auto-detect
};

// ---------------------------------------------------------------------------
// ExpressionEditor
// ---------------------------------------------------------------------------

class ExpressionEditor
{
   public:
    ExpressionEditor();
    ~ExpressionEditor() = default;

    // Non-copyable, non-movable.
    ExpressionEditor(const ExpressionEditor&)            = delete;
    ExpressionEditor& operator=(const ExpressionEditor&) = delete;
    ExpressionEditor(ExpressionEditor&&)                 = delete;
    ExpressionEditor& operator=(ExpressionEditor&&)      = delete;

    // ------------------------------------------------------------------
    // Target
    // ------------------------------------------------------------------

    // Which plot Apply adds the series to.
    static constexpr int TARGET_ACTIVE   = -1;   // the selected plot (the shell picks one if none)
    static constexpr int TARGET_NEW_PLOT = 0;    // a new plot
    // >= 1: that plot.

    void set_target(int target) { target_ = target; }
    int  target() const { return target_; }

    // What the target list offers: how many plots there are and which one is
    // selected (< 1: none).  Call once per frame before draw().
    void set_plot_context(int plot_count, int active_slot)
    {
        plot_count_  = plot_count;
        active_slot_ = active_slot;
    }

    // ------------------------------------------------------------------
    // Drawing (ImGui)
    // ------------------------------------------------------------------

    // Draw the full editor panel inside the caller's current ImGui window.
    // Call once per frame.  Returns true if Apply succeeded this frame.
    bool draw();

    // Draw only the expression input + compile/error line (compact form).
    bool draw_inline();

    // ------------------------------------------------------------------
    // Callbacks
    // ------------------------------------------------------------------

    struct ApplyRequest
    {
        std::string expression;
        std::string label;            // empty = the expression text
        int         target_slot{0};   // TARGET_ACTIVE, TARGET_NEW_PLOT or a plot number
    };

    // Called when the user clicks "Apply" or presses Ctrl+Enter, with an
    // expression that compiles.  Returns an error message, or an empty string
    // when the series was added.
    using ApplyCallback = std::function<std::string(const ApplyRequest&)>;
    void set_on_apply(ApplyCallback cb) { on_apply_cb_ = std::move(cb); }

    // Called when the user fills in the variable binding form and clicks "Add".
    // Returns an error message, or an empty string when the binding was taken.
    using BindingCallback = std::function<std::string(const VariableBindingRequest&)>;
    void set_on_binding(BindingCallback cb) { on_binding_cb_ = std::move(cb); }

    // Where a variable of the expression reads from (a binding, or a topic and
    // field found in the graph); nullopt when it cannot be resolved.  Used by
    // the variable table.
    using VariableResolver =
        std::function<std::optional<VariableBindingRequest>(const std::string& variable)>;
    void set_variable_resolver(VariableResolver cb) { resolver_ = std::move(cb); }

    // ------------------------------------------------------------------
    // Field autocomplete
    // ------------------------------------------------------------------

    // One entry in the autocomplete list: "$topic/field.path"
    struct FieldEntry
    {
        std::string topic;        // e.g. "/imu"
        std::string field_path;   // e.g. "linear_acceleration.x"
        std::string display;      // e.g. "$/imu/linear_acceleration.x" — shown in popup

        // Convenience ctor.
        FieldEntry(std::string t, std::string f)
            : topic(std::move(t)), field_path(std::move(f)), display("$" + topic + "/" + field_path)
        {
        }
    };

    // Replace the entire autocomplete list.  Call after discovery changes.
    void set_field_entries(std::vector<FieldEntry> entries) { field_entries_ = std::move(entries); }

    const std::vector<FieldEntry>& field_entries() const { return field_entries_; }

    // ------------------------------------------------------------------
    // State
    // ------------------------------------------------------------------

    // Current text in the expression input buffer.
    const std::string& pending_expression() const { return expr_buf_; }

    // Force the input buffer to a specific string (e.g. after loading preset).
    void set_pending_expression(const std::string& expr);

    // The last error message from the most recent compile attempt (empty = ok).
    const std::string& last_error() const { return last_error_; }
    int                last_error_col() const { return last_error_col_; }

    // The variables of the current text (empty when it does not compile).
    const std::vector<std::string>& variables() const { return engine_.variables(); }

    // Compile and apply the current text now, as the Apply button does.
    // Returns true when the series was added; otherwise last_error() says why.
    bool apply();

    // ------------------------------------------------------------------
    // Presets
    // ------------------------------------------------------------------

    std::vector<ExpressionPreset> presets() const { return engine_.presets(); }
    void                          set_presets(const std::vector<ExpressionPreset>& presets);

   private:
    // ------------------------------------------------------------------
    // Private drawing helpers
    // ------------------------------------------------------------------

#ifdef SPECTRA_USE_IMGUI
    void draw_target_row();
    bool draw_expression_input();
    void draw_field_list(unsigned int popup_id, bool scroll_to_selected);
    void draw_error_banner();
    void draw_variable_table();
    void draw_variable_add_row();
    void draw_preset_section();
    void draw_preset_list(const std::vector<ExpressionPreset>& presets);
    void draw_help_tooltip();
#endif

    // The '$' word at the caret: word_begin_, word_end_ and autocomplete_prefix_.  False when
    // there is none.
    bool find_field_word();
    // Indices in field_entries_ that match autocomplete_prefix_.
    std::vector<int> matching_fields() const;

    // Compile expr_buf_ into engine_ and record the result.
    bool validate();

    // ------------------------------------------------------------------
    // Members
    // ------------------------------------------------------------------

    // Compiles the text for the error line and the variable table, and keeps
    // the presets.
    ExpressionEngine engine_;

    int target_{TARGET_ACTIVE};
    int plot_count_{0};
    int active_slot_{-1};

    // Expression input buffer.
    static constexpr size_t EXPR_BUF_SIZE = 1024;
    char                    expr_buf_raw_[EXPR_BUF_SIZE]{};
    std::string             expr_buf_;   // mirrors expr_buf_raw_ after edits

    // Series name.
    static constexpr size_t LABEL_BUF_SIZE = 128;
    char                    label_buf_raw_[LABEL_BUF_SIZE]{};
    std::string             label_buf_;

    // Variable-add form buffers.
    static constexpr size_t FIELD_BUF_SIZE = 256;
    char                    new_var_buf_[FIELD_BUF_SIZE]{};
    char                    new_topic_buf_[FIELD_BUF_SIZE]{};
    char                    new_field_buf_[FIELD_BUF_SIZE]{};
    char                    new_type_buf_[FIELD_BUF_SIZE]{};
    std::string             binding_error_;

    // Preset save form.
    static constexpr size_t PRESET_NAME_SIZE = 128;
    char                    preset_name_buf_[PRESET_NAME_SIZE]{};

    std::optional<ExpressionPreset> deleted_preset_;   // what Undo brings back

    // Last compile / apply result.
    std::string last_error_;
    int         last_error_col_{-1};
    bool        last_ok_{false};
    std::string last_applied_;   // the expression most recently applied; for the note

    ApplyCallback    on_apply_cb_;
    BindingCallback  on_binding_cb_;
    VariableResolver resolver_;

    // Field autocomplete.
    std::vector<FieldEntry> field_entries_;

    // Autocomplete popup state (render-thread only).
    bool        autocomplete_open_{false};
    int         autocomplete_selected_{0};
    std::string autocomplete_prefix_;   // from the '$' to the caret
    std::string accepted_field_;        // goes into the text field in its next callback
    int         caret_{0};              // of the text field when it was last active
    int         word_begin_{0};         // the '$'
    int         word_end_{0};
    float       list_x_{0.0f};
    float       list_y_{0.0f};
    bool        list_above_{false};
};

}   // namespace spectra::adapters::ros2
