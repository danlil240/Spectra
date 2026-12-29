// data_sidebar.hpp — docked "Data" sidebar: every data source in one tree.
//
// Drawn in LayoutManager::left_panel_rect() (between the nav rail and the
// canvas) when the "core.data" shell panel is visible.  Lists the sources and
// fields of every registered DataProvider with a live search box; a field is
// plotted by double-click, Enter, the "Plot" context-menu item, or by dragging
// it onto a plot.  Ctrl+click, Shift+click, Shift+arrows and Ctrl+A select
// several fields for the same actions.  The floating panels (Log Browser,
// Topics) stay available through each provider's context menu.

#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ui/data_sidebar/data_sidebar_model.hpp"

struct ImFont;

namespace spectra
{
struct CsvData;
class LayoutManager;
class UndoManager;
}   // namespace spectra

namespace spectra::ui::data_sidebar
{

class CsvProvider;

// The part of a source / provider row's context menu below the field items,
// in menu order.  Close (it removes the source from the list) comes last,
// after a separator, so it is never the item under the pointer when the
// menu opens (QA S1-14).
enum class RowMenuItem
{
    Start,
    Stop,
    Load,   // a file that is not read yet
    ExpandOrCollapse,
    Open,         // the provider's open_label(), e.g. "Open Table..."
    Details,      // the provider's details_label()
    Table,        // the rows of the file in the Data Table panel
    Follow,       // show what is added to the file: a check mark
    Reload,       // read the file again
    Replace,      // another file in place of this one
    AddToPlots,   // next to the curves of other files
    Shift,        // move its curves along x
    Separator,
    Close,
};
struct RowMenuState
{
    bool              source_row       = false;   // a Source row (Start/Stop/Close apply)
    DataSource::State state            = DataSource::State::Static;
    bool              can_close        = false;
    bool              can_follow       = false;
    bool              can_reload       = false;
    bool              can_replace      = false;
    bool              can_add_to_plots = false;
    bool              can_shift        = false;
    bool              can_expand       = false;   // a container row while not searching
    bool              provider_actions = false;   // a Provider or Source row
    bool              has_open         = false;
    bool              has_details      = false;
    bool              can_show_table   = false;
};
std::vector<RowMenuItem> row_menu_items(const RowMenuState& s);

class DataSidebar
{
   public:
    DataSidebar()                              = default;
    ~DataSidebar()                             = default;
    DataSidebar(const DataSidebar&)            = delete;
    DataSidebar& operator=(const DataSidebar&) = delete;

    DataSidebarModel&       model() { return model_; }
    const DataSidebarModel& model() const { return model_; }

    // Layout zone (rect, width, visibility).  Not owned.
    void           set_layout_manager(LayoutManager* lm) { layout_ = lm; }
    LayoutManager* layout_manager() const { return layout_; }

    // Files behind the listed sources, for a workspace to keep, and the way
    // back: the ones not open yet are listed as not loaded.
    std::vector<std::string> files() const;
    void                     add_unloaded_files(const std::vector<std::string>& paths);

    // CSV provider installed by install_builtin_providers() (may be null).
    void         set_csv_provider(CsvProvider* p) { csv_ = p; }
    CsvProvider* csv_provider() const { return csv_; }
    // Shows a file in the Data Table panel, `table` being one of several in it; without
    // it the menu has no entry for that.
    using TableOpener = std::function<void(const std::string& path, const std::string& table)>;
    void set_table_opener(TableOpener open) { open_table_ = std::move(open); }

    // Window undo stack: closing a CSV file is one undo step.  Not owned.
    // Plotting several fields is one step too.
    void set_undo_manager(UndoManager* undo);

    // Context menu > Close on a source row: close it, and for a CSV file
    // push an undo step that brings it back.  The series already plotted
    // from it stay.  False when nothing was closed.
    bool close_source_row(size_t row);

    // The curves of the CSV file @p from show the file @p to now, whose contents are
    // @p data: list that one in its place, plotted against the column of the same
    // name.  @p keep: some curves still show @p from, so it stays listed too.  Pushes
    // an undo step that brings the list back.
    void replace_csv_file(const std::string&             from,
                          const std::string&             to,
                          std::shared_ptr<const CsvData> data,
                          bool                           keep);

    // Context menu > Shift in Time... on the row of a file: @p shift gets its path;
    // disabled unless @p plotted says that a curve of it is plotted.
    void set_shift_file(std::function<void(const std::string&)> shift,
                        std::function<bool(const std::string&)> plotted)
    {
        shift_file_   = std::move(shift);
        plotted_file_ = std::move(plotted);
    }

    // Give the search box keyboard focus on the next draw (on open).
    void focus_search() { focus_search_ = true; }

    // Draw the sidebar in layout_manager()->left_panel_rect().  No-op when the
    // rect is empty or ImGui is not compiled in.
    void draw(ImFont* heading_font = nullptr, ImFont* icon_font = nullptr);

   private:
    void draw_rows(ImFont* icon_font);
    void draw_selection_menu();
    void draw_xy_drag();
    void run_pending_actions();
    void run_selection_action();

    DataSidebarModel model_;
    LayoutManager*   layout_ = nullptr;
    CsvProvider*     csv_    = nullptr;
    TableOpener      open_table_;
    UndoManager*     undo_ = nullptr;

    std::function<void(const std::string&)> shift_file_;
    std::function<bool(const std::string&)> plotted_file_;

    char   search_buf_[128]   = {};
    bool   focus_search_      = false;
    bool   scroll_to_sel_     = false;
    bool   was_visible_       = false;
    double last_refresh_time_ = -1.0;
    // When the current status message was first drawn (it fades, S2-17).
    uint64_t status_seen_serial_ = 0;
    double   status_shown_at_    = 0.0;

    // Actions picked in this frame's rows / menus, run after drawing so the
    // provider lists are not changed while they are being drawn.
    enum class Pending
    {
        None,
        PlotRow,
        PlotAgain,   // context menu "Plot": always adds a series
        PlotAs,      // context menu "Plot as > <kind>" (pending_kind_)
        PlotInNewSubplot,
        PlotApart,   // several fields: a new subplot for each
        PlotInNewFigure,
        Remove,   // several fields
        PlotXy,   // two fields: pending_xy_
        PlotSameFields,
        AddToPlots,
        ToggleRow,
        StartSource,
        StopSource,
        CloseSource,
        FollowSource,   // or no longer
        ReloadSource,
        ReplaceSource,
        ShowTable,
        OpenProvider,
        DetailsProvider,
    };
    Pending pending_     = Pending::None;
    size_t  pending_row_ = 0;
    // The action is for all selected fields, not only for pending_row_.
    bool pending_several_ = false;

    PlotKind pending_kind_ = PlotKind::Line;   // for Pending::PlotAs
    XyFields pending_xy_;

    // The two selected fields while the right button is held that was pressed on them.
    std::optional<XyFields> xy_press_;
};

}   // namespace spectra::ui::data_sidebar
