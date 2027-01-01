#pragma once

// events_panel.hpp — the Events window: Find (where a condition over the curves holds) and
// Marked (the marked ranges of the figure), the marks of the hits in the plots, and the
// dialog that names an event.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <spectra/color.hpp>
#include <spectra/fwd.hpp>
#include <string>
#include <utility>
#include <vector>

#include "ui/overlay/event_search.hpp"
#include "ui/overlay/marked_events.hpp"

struct ImDrawList;
struct ImVec2;

namespace spectra
{
class AxisLinkManager;
class UndoManager;
}   // namespace spectra

namespace spectra::ui
{

class ThemeManager;
struct FormulaCurve;

class EventsPanel
{
   public:
    static constexpr const char* TITLE = "Events";
    static ImVec2                first_size();

    enum class Tab : std::uint8_t
    {
        Find,
        Marked,
    };

    /// What a click asks of the window that owns this one.
    struct Action
    {
        enum class Kind : std::uint8_t
        {
            Show,         // bring it into view, as wide as the view is
            ZoomTo,       // fill the plot with it
            CopyData,     // the samples in it, of this plot
            ExportData,   // to a file
            ExportList,   // `text` to a file named `name`
        };
        Kind        kind      = Kind::Show;
        Axes*       axes      = nullptr;
        double      start     = 0.0;
        double      end       = 0.0;
        bool        all_plots = false;   // CopyData, ExportData: of every plot with this x
        std::string name{};
        std::string text{};
    };

    /// See events::Finder::set_background().
    void set_background_search(std::function<void()> wake)
    {
        finder_.set_background(std::move(wake));
    }

    bool is_open() const { return open_; }
    void set_open(bool open) { open_ = open; }
    /// Opens the window; Find has the keyboard in its field.
    void open(Tab tab);

    /// Goes to the next (+1) or the previous (-1) row of the tab in front.
    void step(int by);
    /// step() has or will have rows to go to.
    bool can_step(Figure* figure) const;

    /// Asks for the name of a new event from @p start to @p end over the x of @p axes.
    void ask_to_keep(const Axes& axes, double start, double end);
    /// Asks for the name, note and colour of an event of the figure.
    void ask_to_edit(const events::Event& event);

    /// Call in every frame.  @p themes: has the colours to choose from.
    std::optional<Action> draw(Figure*                figure,
                               const AxisLinkManager* links,
                               UndoManager*           undo,
                               const ThemeManager*    themes);
    /// Marks the hits on the x axis of the plots, and the row gone to last.
    void draw_marks(Figure& figure, const AxisLinkManager* links, ImDrawList& dl) const;
    /// The items of a menu for @p event, opened in the plot @p here or, when null, not in one.
    std::optional<Action> draw_event_items(Figure&                figure,
                                           const events::Event&   event,
                                           Axes*                  here,
                                           const AxisLinkManager* links,
                                           UndoManager*           undo);

    /// How many rows were copied since the last call.
    std::size_t take_copied() { return std::exchange(copied_, 0); }
    /// The dialog made an event since the last call.
    bool take_kept() { return std::exchange(kept_, false); }
    bool wants_frame() const;

   private:
    struct Row
    {
        Axes*  axes  = nullptr;
        double start = 0.0;
        double end   = 0.0;
    };
    struct Asked   // by the dialog
    {
        bool                            open   = false;   // ImGui::OpenPopup() in the next frame
        std::uint64_t                   figure = 0;
        std::optional<events::EventKey> event;   // else a new one:
        std::uint64_t                   axes  = 0;
        double                          start = 0.0;
        double                          end   = 0.0;
        std::array<char, 128>           name{};
        std::array<char, 512>           note{};
        std::optional<spectra::Color>   color;
    };

    std::optional<Action> draw_window(Figure&                figure,
                                      const AxisLinkManager* links,
                                      UndoManager*           undo);
    void                  draw_query(Figure& figure);
    void                  draw_options(const Axes* x_axes);
    std::optional<Action> draw_find(Figure& figure, const AxisLinkManager* links);
    std::optional<Action> draw_marked(Figure&                figure,
                                      const AxisLinkManager* links,
                                      UndoManager*           undo);
    void                  draw_dialog(Figure*                figure,
                                      const AxisLinkManager* links,
                                      UndoManager*           undo,
                                      const ThemeManager*    themes);
    // The row that step() asked for; rows are read with @p row.
    std::optional<Action> take_step(std::size_t                            count,
                                    const std::function<Row(std::size_t)>& row,
                                    double                                 view_start);
    // The size for a list: what is left of the window, and room for a few rows at least.
    ImVec2      list_size();
    std::string hits_text(char sep) const;
    // What formulas call these curves.
    const std::vector<std::string>& names_of(const std::vector<FormulaCurve>& curves);
    bool                            is_current(double start, double end) const
    {
        return current_ && current_->first == start && current_->second == end;
    }

    bool           open_        = false;
    bool           shown_       = false;   // draw() had the window open, not collapsed
    Tab            tab_         = Tab::Find;
    bool           select_tab_  = false;
    bool           tab_settles_ = false;
    bool           to_front_    = false;
    bool           to_field_    = false;   // the keyboard, to what is typed first
    events::Finder finder_;
    events::Query  query_;
    // What is typed.
    std::array<char, 512> condition_{};
    std::array<char, 40>  value_{};
    std::array<char, 40>  ignore_{};
    std::array<char, 40>  shortest_{};
    std::array<char, 40>  join_{};
    // The cursor or the selection in condition_, for a name put into it.
    std::size_t caret_begin_  = 0;
    std::size_t caret_end_    = 0;
    bool        caret_set_    = false;
    bool        select_all_   = false;
    bool        show_options_ = false;
    bool        options_open_ = false;
    bool        grow_         = false;   // the options opened: room for the list below them
    // names_of() and what they were found for.
    std::vector<std::string>                           names_;
    std::vector<std::pair<std::uint64_t, std::string>> named_;

    int                                      step_   = 0;
    std::uint64_t                            figure_ = 0;   // that current_ is in
    std::optional<std::pair<double, double>> current_;      // the row gone to last
    bool                                     scroll_ = false;
    std::size_t                              copied_ = 0;
    bool                                     kept_   = false;
    Asked                                    asked_;
};

}   // namespace spectra::ui
