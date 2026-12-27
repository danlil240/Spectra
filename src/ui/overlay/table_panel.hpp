#pragma once

// table_panel.hpp — the Data Table panel: the samples of the figure on screen, or of an
// open CSV file, in rows and columns (ui/data/data_table.hpp).  It only reads; values are
// changed in the Data Editor.
//
// A figure can have more rows than a scrolling child of Dear ImGui can hold (its scroll
// position is a float), so the panel counts the rows itself and draws those in view.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <spectra/fwd.hpp>
#include <spectra/series.hpp>
#include <string>
#include <utility>
#include <vector>

#include "core/live_objects.hpp"
#include "ui/data/data_table.hpp"
#include "ui/overlay/series_probe.hpp"

namespace spectra
{
class AxisLinkManager;
}

namespace spectra::ui::data_sidebar
{
class CsvProvider;
}

namespace spectra::ui
{

class TablePanel
{
   public:
    static constexpr const char* TITLE = "Data Table";
    // The most text that Ctrl+C takes.
    static constexpr std::size_t MAX_COPY = 32u << 20;

    TablePanel();

    // What there is to show, and where the crosshair is.
    struct Input
    {
        const Figure*                    figure         = nullptr;
        const AxisLinkManager*           links          = nullptr;
        probe::ProbeMode                 mode           = probe::ProbeMode::Interpolate;
        const data_sidebar::CsvProvider* files          = nullptr;
        const Axes*                      crosshair_axes = nullptr;
        double                           crosshair_x    = 0.0;
    };
    // The x of a row, in the plots that show it.
    struct Place
    {
        AxesRef<const Axes>     axes;
        double                  x = 0.0;
        SeriesRef<const Series> series;   // the curve whose samples are the rows
    };
    struct Output
    {
        std::optional<Place> chosen;             // the row clicked, or reached with a key or Go To
        std::optional<Place> show;               // the row double-clicked, or Enter
        std::size_t          copied   = 0;       // cells
        bool                 too_much = false;   // to copy
    };
    Output draw(const Input& in);

    bool is_visible() const { return visible_; }
    void set_visible(bool v) { visible_ = v; }

    /// Show the CSV file at @p path; "" for the figure on screen.  @p table: which one of
    /// a file with several (CsvOptions::table).
    void show_file(std::string path, std::string table = {})
    {
        file_       = std::move(path);
        file_table_ = std::move(table);
    }
    const std::string& file() const { return file_; }
    /// The next frame puts the keyboard into the Go To field.
    void focus_go_to() { focus_go_to_ = true; }
    /// The row chosen last, when the panel drew it.
    std::optional<Place> marked() const;
    /// The keyboard is in the cells: Ctrl+C and Delete are not for the plot.
    bool has_keys() const { return visible_ && has_keys_; }
    bool wants_frame() const;

    const DataTable& table() const { return table_; }
    // Long tables are sorted and filtered on another thread, see DataTable::set_background().
    void set_background(std::function<void()> wake) { table_.set_background(std::move(wake)); }
    /// The cells selected; nothing without one.
    std::optional<CellRange> selection() const;
    /// The first row in view.
    std::size_t first_row() const { return top_; }

   private:
    struct Cell
    {
        std::size_t   row    = 0;
        std::uint64_t id     = 0;   // DataTable::id_of()
        std::uint64_t column = 0;   // TableColumn::key
    };
    // What the user made of a column.
    struct Look
    {
        float       width  = 0.0f;
        bool        hidden = false;
        std::size_t order  = 0;
    };

    void  draw_tools(const Input& in);
    void  draw_filter(float width);
    void  draw_go_to(float width);
    void  draw_cells(const Input& in, float height, Output& out);
    void  draw_headers();
    void  draw_rows(std::size_t count, std::optional<std::size_t> crosshair_row);
    void  draw_menu(Output& out);
    void  draw_status();
    void  use_mouse(float top, float bottom, Output& out);
    void  use_keys(Output& out);
    void  remember_looks();
    float usual_width(std::size_t column) const;

    void                       go_to(Output& out);
    void                       copy(bool header, Output& out);
    void                       follow_order();
    void                       choose(Cell cell, bool extend, Output& out);
    std::optional<Cell>        cell_at(std::size_t row, std::size_t shown) const;
    std::optional<std::size_t> shown_index(std::uint64_t column) const;
    void                       reveal_row(std::size_t row, bool center = false);
    void                       reveal_column(std::uint64_t column) const;
    Place                      place_of(double x) const;

    bool                visible_ = false;
    bool                drawn_   = false;   // in the last frame
    std::string         file_;
    std::string         file_table_;
    DataTable           table_;
    AxesRef<const Axes> file_axes_;   // where the file shown is plotted

    char                  filter_[256] = {};
    std::optional<double> filter_typed_at_;   // and not applied yet
    char                  go_to_[64]    = {};
    bool                  go_to_failed_ = false;
    bool                  go_to_now_    = false;
    bool                  focus_go_to_  = false;

    // The cells between these two are selected.  The first one was clicked.
    std::optional<Cell>  anchor_;
    std::optional<Cell>  at_;
    std::optional<Place> marked_;
    bool                 again_       = false;   // the next frame shows more
    bool                 dragging_    = false;
    bool                 has_keys_    = false;
    bool                 open_menu_   = false;
    float                wheel_       = 0.0f;
    float                drag_rows_   = 0.0f;
    std::uint64_t        order_seen_  = 0;
    double               crosshair_x_ = 0.0;

    // Rows.
    std::size_t top_    = 0;
    std::size_t full_   = 1;       // rows that fit
    bool        at_end_ = false;   // and stays there as rows are added
    std::size_t rows_   = 0;

    // Columns.
    std::vector<std::uint64_t>    keys_;
    std::uint64_t                 source_ = 0;
    int                           layout_ = 0;   // counts the tables of Dear ImGui
    std::map<std::uint64_t, Look> looks_;
    std::vector<std::size_t>      shown_;   // the visible ones, from the left

    bool summary_open_ = false;   // more to read
};

}   // namespace spectra::ui
