#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <cmath>
    #include <cstddef>
    #include <functional>
    #include <string>
    #include <string_view>
    #include <utility>
    #include <vector>

    #include "ui/commands/palette_field.hpp"
    #include "ui/commands/palette_signal.hpp"

struct ImFont;

namespace spectra
{

class CommandRegistry;
class ShortcutManager;
struct Command;
struct CommandListingOptions;

// ImGui-based command palette overlay (Ctrl+K).
// Renders a centered floating search box with fuzzy-matched command results.
// Arrow keys navigate, Enter executes, Escape closes.
//
// It also finds signals, the fields of the open files and the live topics
// (set_signal_source()).  Typing lists them between the commands; "@" as the
// first character lists signals only.  Enter plots one into the active plot,
// Shift+Enter into a new subplot, and with Ctrl the palette stays open for the
// next one; a click does the same with the same keys held.
//
// Typing also finds the fields of the Inspector and of Settings (set_field_source()); Enter
// goes to one.
class CommandPalette
{
   public:
    CommandPalette()  = default;
    ~CommandPalette() = default;

    CommandPalette(const CommandPalette&)            = delete;
    CommandPalette& operator=(const CommandPalette&) = delete;

    // Set dependencies (not owned).
    void set_command_registry(CommandRegistry* registry) { registry_ = registry; }
    void set_shortcut_manager(ShortcutManager* shortcuts) { shortcuts_ = shortcuts; }

    // Open/close the palette.
    void open();
    void close();
    void toggle();
    bool is_open() const { return open_; }

    // Read-only state for automation / QA assertions.
    const char* query() const { return search_buf_; }
    size_t      result_count() const { return results_.size(); }
    // Of the i-th listed result: the command id, "signal:<source>/<name>" or
    // "field:<where>/<name>"; "" past the end.
    std::string result_id(size_t i) const;
    int         selected_index() const { return selected_index_; }
    float       scroll_offset() const { return scroll_offset_; }

    // Draw the palette UI. Call each frame inside an ImGui context.
    // Returns true if a command was executed or a signal plotted this frame.
    bool draw(float window_width, float window_height);

    // Set fonts for rendering (optional — uses defaults if null).
    void set_body_font(ImFont* font) { font_body_ = font; }
    void set_heading_font(ImFont* font) { font_heading_ = font; }

    // Keys shown next to a command: every key bound to it, the menu shortcut
    // first ("Ctrl+T, Ctrl+N"), so no binding is hidden.  Empty = none.
    std::string shortcut_text(const std::string& command_id) const;

    // Empty-query listing: recent commands, then common actions, then the rest.
    // Without a figure the common actions are the ways to get data in (open a
    // file, a recent file, a log, a new figure) instead of view commands.
    static CommandListingOptions default_listing_options(bool has_figure = true);

    // Whether the window shows a figure (the start page does not).  Unset:
    // always true.
    void set_has_figure_fn(std::function<bool()> fn) { has_figure_fn_ = std::move(fn); }
    // Run by open() before the first search, e.g. to refresh the recent-file
    // commands.
    void set_before_open(std::function<void()> fn) { before_open_ = std::move(fn); }

    // Lists the signals; asked by open() and after each plot.
    void set_signal_source(std::function<std::vector<PaletteSignal>()> fn)
    {
        signal_source_ = std::move(fn);
    }
    // Plots a signal and reports a failure to the user itself.
    void set_signal_plotter(std::function<void(const PaletteSignal&, PaletteSignalPlace)> fn)
    {
        signal_plotter_ = std::move(fn);
    }

    // Lists the fields of the Inspector and of Settings; asked by open().
    void set_field_source(std::function<std::vector<PaletteField>()> fn)
    {
        field_source_ = std::move(fn);
    }
    // Opens the field's panel and gives the field the keyboard.
    void set_field_opener(std::function<void(const PaletteField&)> fn)
    {
        field_opener_ = std::move(fn);
    }

   private:
    // One line of the list: a command, a signal or a field.
    struct Result
    {
        const Command*      command = nullptr;
        const PaletteField* field   = nullptr;   // in fields_
        size_t              signal  = 0;         // index into signals_, when the others are null
        int                 score   = 0;
        std::string_view    section{};
    };

    void update_search();
    void search_signals_only(std::string_view query);
    void search_all(const std::string& query);
    void load_signals();
    bool handle_keyboard();
    // Runs the i-th result as Enter and a click do; `mods` are the ImGuiMod_ keys
    // held with it.  False when it cannot run.
    bool activate(size_t i, int mods);
    // The signal's marker, name and file; the row's selection is drawn already.
    void draw_signal_row(const PaletteSignal& signal,
                         float                left,
                         float                right,
                         float                top,
                         float                height) const;
    // A text and, in the room that is left, where it comes from.
    void draw_name_and_place(const std::string& name,
                             const std::string& place,
                             float              left,
                             float              right,
                             float              text_y,
                             bool               usable) const;
    bool lists_signals() const;
    // What Enter does with a signal, below the list.
    void draw_signal_footer() const;

    CommandRegistry* registry_  = nullptr;
    ShortcutManager* shortcuts_ = nullptr;

    std::function<bool()>                                         has_figure_fn_;
    std::function<void()>                                         before_open_;
    std::function<std::vector<PaletteSignal>()>                   signal_source_;
    std::function<void(const PaletteSignal&, PaletteSignalPlace)> signal_plotter_;
    std::function<std::vector<PaletteField>()>                    field_source_;
    std::function<void(const PaletteField&)>                      field_opener_;

    bool        open_            = false;
    bool        focus_input_     = false;   // Focus the input field next frame
    char        search_buf_[256] = {};
    std::string last_query_;

    // Cached search results
    std::vector<Result>        results_;
    std::vector<PaletteSignal> signals_;                  // as listed when the palette opened
    std::vector<PaletteField>  fields_;                   // likewise
    size_t                     signals_found_      = 0;   // may be more than are listed
    size_t                     signals_listed_     = 0;
    int                        selected_index_     = 0;
    bool                       scroll_to_selected_ = false;   // Set true only on keyboard nav

    // Returns true when the palette is open and should consume all mouse input
    bool wants_mouse() const { return open_ && opacity_ > 0.01f; }

    // Animation
    float opacity_ = 0.0f;
    float scale_   = 0.98f;

    // Smooth scroll state
    float scroll_offset_     = 0.0f;   // Current smooth scroll position (pixels)
    float scroll_target_     = 0.0f;   // Target scroll position (pixels)
    float scroll_velocity_   = 0.0f;   // Inertial velocity (pixels/sec)
    float content_height_    = 0.0f;   // Total content height used for scroll math
    float visible_height_    = 0.0f;   // Visible region height
    float measured_overhead_ = 0.0f;   // Non-results space (input + separator + padding), measured
    float measured_content_  = 0.0f;   // Actual rendered content height, measured from ImGui cursor

    // Scrollbar state
    float scrollbar_opacity_     = 0.0f;   // Animated opacity (fades in on scroll, out on idle)
    float scrollbar_hover_t_     = 0.0f;   // Hover animation (widens on hover)
    bool  scrollbar_dragging_    = false;
    float scrollbar_drag_offset_ = 0.0f;   // Offset from thumb top when drag started

    // Fonts
    ImFont* font_body_    = nullptr;
    ImFont* font_heading_ = nullptr;

    // Layout constants
    static constexpr float PALETTE_WIDTH          = 560.0f;
    static constexpr float PALETTE_MAX_HEIGHT     = 420.0f;
    static constexpr float RESULT_ITEM_HEIGHT     = 30.0f;
    static constexpr float CATEGORY_HEADER_HEIGHT = 34.0f;
    static constexpr float INPUT_HEIGHT           = 44.0f;
    static constexpr float ANIM_SPEED             = 12.0f;   // Lerp speed for open/close
    static constexpr float SCROLL_SPEED           = 50.0f;   // Pixels per scroll tick
    static constexpr float SCROLL_SMOOTHING       = 14.0f;   // Exponential lerp rate
    static constexpr float SCROLL_DECEL           = 8.0f;    // Velocity damping rate
    static constexpr float SCROLL_VEL_THRESHOLD   = 0.5f;    // Stop threshold
};

}   // namespace spectra

#endif   // SPECTRA_USE_IMGUI
