#pragma once

#ifdef SPECTRA_USE_IMGUI

    #include <functional>
    #include <spectra/fwd.hpp>
    #include <string>
    #include <unordered_map>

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

    // Highlight synchronization with canvas point selection
    void set_highlighted_point(const Series* series, size_t point_index);

    // Callback fired when user selects/clicks a row in the table
    void set_on_point_selected(PointSelectedCallback cb) { on_point_selected_ = std::move(cb); }

   private:
    void draw_axes_selector(Figure& figure);
    void draw_series_selector(AxesBase& axes);
    void draw_data_table_2d(Series& series, int series_idx, float table_h);
    void draw_data_table_3d(Series& series, int series_idx, float table_h);
    // The text field of the cell being edited; true when Enter was pressed.
    bool draw_edit_field(const char* id);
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
    LivePtr<const Series> highlighted_series_      = nullptr;
    size_t                highlighted_point_index_ = 0;
    PointSelectedCallback on_point_selected_;
    UndoManager*          undo_mgr_     = nullptr;
    Figure*               drawn_figure_ = nullptr;   // the figure draw() last showed

    // Persistent accordion open state for "All Series" view.
    std::unordered_map<std::string, bool> section_open_;

    // Edit state
    bool editing_           = false;
    bool edit_just_started_ = false;
    bool edit_first_clicks_ = false;   // only the click(s) that opened the field so far
    int  edit_row_          = -1;
    int  edit_col_          = -1;
    int  edit_series_       = -1;
    char edit_buf_[64]      = {};

    // Scroll tracking for large datasets

    // Fonts
    ImFont* font_body_    = nullptr;
    ImFont* font_heading_ = nullptr;
    ImFont* font_title_   = nullptr;
};

}   // namespace spectra::ui

#endif   // SPECTRA_USE_IMGUI
