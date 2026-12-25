#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <functional>
    #include <optional>
    #include <spectra/fwd.hpp>
    #include <string>
    #include <unordered_map>
    #include <vector>

    #include "core/live_objects.hpp"

struct ImFont;

namespace spectra
{
class UndoManager;
}

namespace spectra::ui
{

// Height of each of @p open tables that share @p avail, each with a line of
// @p extra above it.  Never so low that only a few rows show: then the panel
// scrolls.
inline float data_table_height(float avail, float extra, int open)
{
    const float share = open > 0 ? avail / static_cast<float>(open) - extra : 0.0f;
    return share < 200.0f ? 200.0f : share;
}

class DataEditor
{
   public:
    using PointSelectedCallback = std::function<void(const Series*, size_t)>;

    DataEditor() = default;

    // Draw the data editor content within the inspector panel.
    // Call between ImGui::Begin/End of the inspector window.
    void draw(Figure& figure);

    // Set fonts (called once after font loading)
    void set_fonts(ImFont* body, ImFont* heading, ImFont* title);

    // Optional UndoManager so cell edits support Ctrl+Z / Ctrl+Y.
    void set_undo_manager(UndoManager* mgr) { undo_mgr_ = mgr; }

    // Selected axes index (-1 = auto-select first)
    int  selected_axes() const { return selected_axes_; }
    void select_axes(int idx) { selected_axes_ = idx; }

    // Selected series index within selected axes (-1 = show all)
    int  selected_series() const { return selected_series_; }
    void select_series(int idx) { selected_series_ = idx; }

    // Highlight synchronization with canvas point selection.  @p follow: the
    // point was chosen in the plot, so the table goes to its row, once.
    void set_highlighted_point(const Series* series, size_t point_index, bool follow = false);

    // Callback fired when user selects/clicks a row in the table
    void set_on_point_selected(PointSelectedCallback cb) { on_point_selected_ = std::move(cb); }

    // Runs Undo, or Redo when true: Ctrl+Z in a cell that just opened is not
    // for its text.
    void set_on_history(std::function<void(bool redo)> cb) { on_history_ = std::move(cb); }

   private:
    // The rows and columns of a table of samples.
    struct Grid
    {
        Series& series;
        int     rows;
        int     cols;
        // The text of a cell.
        std::function<std::string(int row, int col)> text;
        // Stores a value (NaN: a gap) and says why it cannot, if so.  Empty
        // for a table that is only shown.
        std::function<std::string(int row, int col, double value)> store;
    };

    void draw_contents(Figure& figure);
    void draw_axes_selector(Figure& figure);
    void draw_series_selector(AxesBase& axes);
    void draw_data_table_2d(Series& series, const AxesBase& axes, int series_idx, float table_h);
    void draw_data_table_3d(Series& series, const AxesBase& axes, int series_idx, float table_h);
    void draw_grid(const Grid&                     grid,
                   const std::vector<std::string>& names,
                   int                             series_idx,
                   float                           table_h);
    void draw_cell(const Grid& grid, int row, int col);
    void draw_edit_field(const Grid& grid, int row, int col);
    // Stores the text of the field; says why it cannot, if so.
    std::string store_text(const Grid& grid, int row, int col);
    // The cell gets the field at the end of the frame.
    void open_cell(const Grid& grid, int row, int col);
    void select_row(Series& series, int row);
    // Runs @p change (a cell edit of point @p point of @p series) as one undo
    // step by node ID on the figure drawn (edit_structure(), a Points op), or
    // plainly without an undo manager.
    void commit_samples(Series&                      series,
                        size_t                       point,
                        std::string                  label,
                        const std::function<void()>& change);

    int selected_axes_   = -1;
    int selected_series_ = -1;

    // Row highlight state synchronized with canvas point selection.
    LivePtr<const Series>          highlighted_series_      = nullptr;
    size_t                         highlighted_point_index_ = 0;
    PointSelectedCallback          on_point_selected_;
    UndoManager*                   undo_mgr_     = nullptr;
    Figure*                        drawn_figure_ = nullptr;   // the figure draw() last showed
    std::function<void(bool redo)> on_history_;

    // The point the table went to last, and the series to go to in this frame.
    LivePtr<const Series> shown_series_ = nullptr;
    size_t                shown_point_  = 0;
    LivePtr<const Series> scroll_to_    = nullptr;

    // Persistent accordion open state for "All Series" view.
    std::unordered_map<std::string, bool> section_open_;

    // Edit state
    bool editing_           = false;
    bool edit_just_started_ = false;
    bool edit_first_clicks_ = false;   // only the click(s) that opened the field so far
    int  edit_row_          = -1;
    int  edit_col_          = -1;
    char edit_buf_[64]      = {};
    // What was typed, for std::format(): of the array itself libc++ writes every
    // byte, also those behind the end of the text.
    const char* typed() const { return edit_buf_; }

    LivePtr<const Series> edit_series_ = nullptr;
    std::string           edit_text_;      // what the field was opened with
    std::string           edit_refused_;   // why its text is not a value, if so

    // What the cells asked for in this frame.
    struct Cell
    {
        const Series* series = nullptr;
        int           row    = 0;
        int           col    = 0;
        unsigned int  id     = 0;   // of its text field
        std::string   text{};
    };
    enum class History
    {
        None,
        Undo,
        Redo,
    };
    std::optional<Cell> next_;
    bool                stay_    = false;   // the text was refused
    History             history_ = History::None;

    // Scroll tracking for large datasets

    // Fonts
    ImFont* font_body_    = nullptr;
    ImFont* font_heading_ = nullptr;
    ImFont* font_title_   = nullptr;
};

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
