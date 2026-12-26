#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <functional>
    #include <span>
    #include <spectra/color.hpp>
    #include <string>
    #include <string_view>
    #include <vector>

    #include "ui/theme/design_tokens.hpp"
    #include "ui/theme/icons.hpp"

struct ImDrawList;
struct ImFont;
struct ImVec2;

namespace spectra::ui::widgets
{

// ─── Section Animation State ─────────────────────────────────────────────────
// Tracks per-section animation progress for smooth collapse/expand.

struct SectionAnimState
{
    float anim_t              = 1.0f;   // Linear progress: 0 = collapsed, 1 = expanded
    float content_height      = 0.0f;   // Measured intrinsic height when content is laid out
    float clip_height         = 0.0f;   // Height baseline frozen when a fold animation starts
    bool  target_open         = true;
    bool  was_open            = true;    // Previous frame's open state
    bool  remeasure_on_expand = false;   // One invisible layout pass before height animation
};

// Global section animation registry (keyed by section label pointer or ID).
// Call update_section_animations() once per frame to advance all animations.
// @p at_once: they open and close without one.
void              update_section_animations(float dt, bool at_once = false);
bool              any_section_animations_active();
SectionAnimState& get_section_anim(const char* id);

// Section header with collapsible state and smooth chevron animation.
// Returns true if the section is open (content should be drawn).
// When animated=true, content fades in/out with smooth height clipping.
// @p as_written: for a name of the user's, which is not turned into capitals.
bool section_header(const char* label, bool* open, ImFont* font = nullptr, bool as_written = false);

// Begin/end animated section content. Call after section_header returns true.
// begin_animated_section returns false if the section is fully collapsed
// (caller can skip drawing). end_animated_section must always be called if
// begin returned true.
bool begin_animated_section(const char* id);
void end_animated_section();

// A name of the user's as the label of a widget, or any other text of Dear ImGui, which
// draws the letters from left to right, and not what follows "##".
std::string name_label(std::string_view name);

// Horizontal separator with theme-aware color
void separator();

// Read-only info row: "Label    Value" (label left-aligned, value right-aligned)
void info_row(const char* label, const char* value);

// Color picker field with inline swatch + label
bool color_field(const char* label, spectra::Color& color);

// Float slider with label
bool slider_field(const char* label, float& value, float min, float max, const char* fmt = "%.2f");

// Float drag field with label
bool drag_field(const char* label,
                float&      value,
                float       speed = 0.5f,
                float       min   = 0.0f,
                float       max   = 0.0f,
                const char* fmt   = "%.1f");

// Two-component float drag (e.g. axis limits)
// Two number boxes (min, max) for an axis range: editable with a single
// click, full double precision, shortest "%g" style display.  A change is
// reported once, on Enter or when the focus leaves the pair; a minimum that is
// not below the maximum is marked and not reported.  @p active (optional)
// receives whether either box is being edited.
bool range_field(const char* label, double& v0, double& v1, bool* active = nullptr);

// Two-component double drag (preserves epoch-scale timestamp precision)
bool drag_field2(const char* label,
                 double&     v0,
                 double&     v1,
                 float       speed = 0.0f,
                 const char* fmt   = "%.6g");

// Checkbox with theme styling
bool checkbox_field(const char* label, bool& value);

// The radio button that goes with it: true when it is clicked.
bool radio_field(const char* label, bool active);

// The box of checkbox_field() alone, for a row that draws its own label:
// check_box_size() wide and high, at @p min.  The caller handles the click.
float check_box_size();
void  draw_check_box(ImDrawList* dl, const ImVec2& min, bool checked, bool enabled = true);

// Toggle switch (visual alternative to checkbox)
bool toggle_field(const char* label, bool& value);

// Combo dropdown
bool combo_field(const char* label, int& current, const char* const* items, int count);

// Combo dropdown whose items (and the closed box) show a sample before their
// name: @p draw_sample draws item @p index into the box [min, max] in colour
// @p col (a dash pattern, a marker glyph...).
using ComboSampleFn = std::function<
    void(ImDrawList* dl, const ImVec2& min, const ImVec2& max, int index, unsigned int col)>;
bool combo_field_with_samples(const char*          label,
                              int&                 current,
                              const char* const*   items,
                              int                  count,
                              const ComboSampleFn& draw_sample);

// Combo dropdown for one of many names, with a box to search them.  @p first
// are listed before @p names, each with the value it stands for.
struct NamedChoice
{
    std::string label;
    std::string value;
};
bool search_combo(const char*                     label,
                  std::string&                    value,
                  std::span<const NamedChoice>    first,
                  const std::vector<std::string>& names);
// The same as a field of the inspector.
bool search_combo_field(const char*                     label,
                        std::string&                    value,
                        std::span<const NamedChoice>    first,
                        const std::vector<std::string>& names);

// "Local time (Europe/Berlin)", for a list of time zones.
NamedChoice local_time_choice(std::string value);

// ImGui::SetTooltip() with the padding, corners and border of the theme, also in
// a window that has pushed its own (a flat bar without padding).
void tooltip(const char* text);

// Tooltip for the last item, placed just above it and kept inside the
// window's viewport (a mouse-placed tooltip covers the row below and runs
// off the right edge).  Call when the item is hovered.
void item_tooltip_above(const char* text);

// Text input field, outlined so an empty one reads as a field; @p hint is
// shown greyed while it is empty ("Add a title").
bool text_field(const char* label, std::string& value, const char* hint = nullptr);

// The title of a page that can be typed over: plain text in the current font and colour
// until the pointer is on it.  @p hint is shown greyed while it is empty.
bool title_field(const char* id, std::string& value, const char* hint);

// Button spanning full width
bool button_field(const char* label);

// The buttons that end a dialog, at its right edge: Cancel, then @p main_label
// in the accent color.  @p main_enabled greys the main one out.
enum class DialogButton
{
    None,
    Cancel,
    Main,
};
DialogButton dialog_buttons(const char* main_label, bool main_enabled = true);

// Small inline icon button
bool icon_button_small(const char* icon, const char* tooltip = nullptr, bool active = false);

// Icon button with 32px hitbox, hover background, and active indicator.
// cmdId: unique string ID for ImGui (e.g. "play", "pause", "view.reset")
// icon:  Icon enum value rendered as FA6 glyph
// tooltip: hover tooltip text (nullptr to disable)
// active: whether this button shows the active/selected indicator
// Returns true if clicked.
bool icon_button(const char* cmdId,
                 ui::Icon    icon,
                 const char* tooltip = nullptr,
                 bool        active  = false);

// ─── Panel Component Language ─────────────────────────────────────────────────

// Secondary grouped card / sub-panel. Draws a rounded Surface-2 background with
// a subtle border and internal padding, auto-sizing to its content height.
// Always pair with end_card(). Returns true if the card body is visible (so the
// caller can early-out, mirroring BeginChild semantics).
bool begin_card(const char* id,
                float       rounding = tokens::CARD_RADIUS,
                float       padding  = tokens::CARD_PADDING);
void end_card();

// Interactive chip / pill. Compact rounded control used for quick-insert tokens,
// filters, and tag-like toggles. Returns true when clicked.
bool chip(const char* label, bool active = false);

struct EmptyStateAction
{
    const char* label{nullptr};
    const char* id{nullptr};
    bool        primary{false};
};

// Centered empty state with an icon, title, subtitle, and optional actions.
// Returns the clicked action index, or -1 when no action was activated.
int empty_state(ui::Icon                          icon,
                const char*                       title,
                const char*                       subtitle = nullptr,
                std::span<const EmptyStateAction> actions  = {});

// The empty-state action row on its own: buttons centred in [start_x, start_x + max_w)
// (window-local x), stacked when they do not fit. Shares empty_state()'s button style.
// Returns the clicked action index, or -1 when no action was activated.
int empty_state_actions(std::span<const EmptyStateAction> actions, float start_x, float max_w);

// Square toolbar control used by ROS and plot tooling.
bool toolbar_button(ui::Icon icon, const char* tooltip = nullptr, bool active = false);

// Elevated metric card for dense stat grids.
void stat_card(const char* label,
               const char* value,
               const char* unit  = nullptr,
               const char* trend = nullptr);

// Search input with leading icon and inline clear button.
bool search_box(char* buf, size_t buf_size, const char* placeholder, bool* changed = nullptr);

// Filter chip convenience wrapper over chip().
bool filter_chip(const char* label, bool active);

// Status pill with optional dot.
void status_pill(const char* label, const Color& color = {}, bool dot = true);

// Placeholder rows for non-blocking refresh states.
void skeleton_rows(int count, float row_height = 24.0f);

// Indented group (pushes indent + draws subtle left border)
void begin_group(const char* id);
void end_group();

// Color swatch (small inline preview, no picker)
void color_swatch(const spectra::Color& color, float size = 14.0f);

// Spacing helpers
void small_spacing();
void section_spacing();

// ─── New Widgets ─────────────────────────────────────────────────────────────

// Sparkline: inline mini line chart for data preview
void sparkline(const char*            id,
               std::span<const float> values,
               float                  width  = -1.0f,
               float                  height = 32.0f,
               const spectra::Color&  color  = {});

// Labeled separator (centered text in a horizontal line)
void separator_label(const char* label, ImFont* font = nullptr);

// Integer drag field
bool int_drag_field(const char* label,
                    int&        value,
                    int         speed = 1,
                    int         min   = 0,
                    int         max   = 0,
                    const char* fmt   = "%d");

// Stat row: label + value + optional unit, with monospace value
void stat_row(const char* label, const char* value, const char* unit = nullptr);

// Draw a keyboard focus ring around the last item if it is keyboard-focused.
// Call immediately after the widget you want to decorate.  @p pad_right: more
// room on the right, for a widget that ends in its label.
void draw_focus_ring_if_needed(float pad_right = 0.0f);

// ─── Hover Animation System ─────────────────────────────────────────────────
// Tracks per-widget hover state for smooth 80ms transitions (see theme.hpp
// smooth_hover_state).  Call widget_hover_t() BEFORE drawing to get the
// current interpolation value, then update_widget_hover() AFTER the widget
// to record the new hover state for next frame.
float widget_hover_t(unsigned int id);
void  update_widget_hover(unsigned int id, bool hovered);

}   // namespace spectra::ui::widgets

#endif   // SPECTRA_USE_IMGUI
