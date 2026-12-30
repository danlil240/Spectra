// data_provider.hpp — source-agnostic interface behind the Data sidebar.
//
// The Data sidebar lists every data source the app knows about (open log
// files, live topics, plugin data sources, loaded CSV files, ...) as one
// searchable tree:
//
//   provider ("Log files")  →  source ("flight.ulg")  →  [group]  →  field
//
// Each kind of source plugs in through a thin DataProvider adapter that lists
// its sources and fields and turns a field into a series on a plot.  The
// adapters wrap the existing panels (Log Browser, Topics, CSV loader), which
// stay available as the "details" windows.
//
// Everything here is headless (no ImGui), so providers and the sidebar model
// are unit-testable.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui/theme/icons.hpp"

namespace spectra
{
class Axes;
class AxesBase;
class Series;
}   // namespace spectra

namespace spectra::ui::data_sidebar
{

// DataField::detail of a field that its log reader leaves out.
inline constexpr const char* NOT_LISTED = "not listed";

// One plottable signal.
struct DataField
{
    std::string group;              // optional sub-folder (e.g. the log topic); "" for none
    std::string name;               // label in the tree (e.g. "q[0]", "/imu/accel_x")
    std::string detail;             // secondary text (sample count, unit, rate, ...)
    uint64_t    key      = 0;       // provider-defined, stable while the source exists
    bool        disabled = false;   // listed but not plottable (e.g. a text column)
    std::string reason{};           // why it is disabled ("" = it is not numeric)
    std::string unit{};             // "rad", "" when the source does not say
    bool        words = false;      // holds words: plotted as states, cannot be an x

    bool operator==(const DataField&) const = default;
};

// A container of fields (a file, a publisher, a plugin source, ...).
struct DataSource
{
    enum class State
    {
        Static,    // a file or other source with no run state
        Stopped,   // a live source that can be started
        Running,
        Faulted,
        NotLoaded,   // a file of the opened workspace, read once it is clicked
    };

    std::string            name;
    std::string            detail;
    uint64_t               key   = 0;
    State                  state = State::Static;
    std::vector<DataField> fields;      // fields sharing a group are contiguous
    std::string            tooltip{};   // more about it, under its name ("" = nothing)
    std::string            warning{};   // something is wrong with it: marked on its row

    bool operator==(const DataSource&) const = default;
};

// Where "Plot" puts a field: the axes to add a series to (file-backed
// providers) and the figure id / axes index (topic subscriptions).
// figure_id 0 asks the topic transport to create a figure.
struct PlotTarget
{
    Axes*    axes       = nullptr;
    uint64_t figure_id  = 0;
    uint32_t axes_index = 0;
    // The 3D plot that the field was dropped on, if any: it can be the z of its curves.
    AxesBase* solid = nullptr;
};

struct PlotResult
{
    bool        ok = false;
    std::string message;            // shown in the sidebar's status line
    Series*     series = nullptr;   // the series that was added (optional)
};

// Drag-and-drop payload for a field row.  A provider whose fields already
// have a canvas drop target (log fields, topics) returns that payload; an
// empty type makes the sidebar use its generic DATA_FIELD_DRAG_TYPE.
struct DragPayload
{
    std::string                type;
    std::vector<unsigned char> data;

    bool empty() const { return type.empty(); }
};

class DataProvider
{
   public:
    DataProvider()                               = default;
    virtual ~DataProvider()                      = default;
    DataProvider(const DataProvider&)            = delete;
    DataProvider& operator=(const DataProvider&) = delete;

    // Stable id ("logs", "topics", "csv") and the provider row's title.
    virtual std::string_view id() const    = 0;
    virtual std::string_view title() const = 0;
    virtual Icon             icon() const { return Icon::Database; }

    // Append the current sources (called about once per frame while the
    // sidebar is open; providers may use it to request fresh data).
    virtual void list_sources(std::vector<DataSource>& out) = 0;

    // Add field `field_key` of source `source_key` to `target`.
    virtual PlotResult plot_field(uint64_t          source_key,
                                  uint64_t          field_key,
                                  const PlotTarget& target) = 0;

    // Whether a field can be drawn over another one of its source, and doing that, as an undo
    // step.  fits_xy(): whether @p axes has no curves over something else, such as the time.
    virtual bool can_plot_xy(uint64_t /*source_key*/,
                             uint64_t /*x_field*/,
                             uint64_t /*y_field*/) const
    {
        return false;
    }
    virtual bool       fits_xy(const Axes& /*axes*/) const { return false; }
    virtual PlotResult plot_xy(uint64_t /*source_key*/,
                               uint64_t /*x_field*/,
                               uint64_t /*y_field*/,
                               const PlotTarget& /*target*/)
    {
        return {};
    }

    // False when the curve comes only after plot_field() returned (a topic that
    // another process draws).  It cannot be plotted in a new subplot then, which
    // goes away again when nothing is in it.
    virtual bool plots_at_once() const { return true; }

    // Data binding URI (core/data_binding.hpp) a series plotted from
    // this field carries, "" when fields are not bound.  The sidebar uses it to
    // find a field's series that was plotted some other way (e.g. by the CSV
    // Column Picker).
    virtual std::string field_binding(uint64_t /*source_key*/, uint64_t /*field_key*/) const
    {
        return {};
    }

    // Native drag payload for a field (see DragPayload).
    virtual DragPayload drag_payload(uint64_t /*source_key*/, uint64_t /*field_key*/) const
    {
        return {};
    }

    // Start / stop a live source.  Returns false if unsupported.
    virtual bool set_source_running(uint64_t /*source_key*/, bool /*run*/) { return false; }

    // The file behind a source that is read, "" when it is none.
    virtual std::string source_path(uint64_t /*source_key*/) const { return {}; }
    // Files behind the sources, NotLoaded ones too: a workspace keeps them.
    virtual void list_files(std::vector<std::string>& /*out*/) const {}
    // List @p path as NotLoaded; set_source_running(key, true) opens it.
    // False when it is not a file of this provider.
    virtual bool add_unloaded(const std::string& /*path*/) { return false; }

    // Close / forget a source (e.g. a log file).  Returns false if unsupported.
    virtual bool supports_close() const { return false; }
    virtual bool close_source(uint64_t /*source_key*/) { return false; }
    // Brings back a source close_source() closed, under the same key (undo of Close).  False
    // when it was not closed, or when it has been opened again since.
    virtual bool supports_reopen() const { return false; }
    virtual bool reopen_source(uint64_t /*source_key*/) { return false; }

    // Asks for another file that takes the place of a source in every plot.
    virtual bool supports_replace() const { return false; }
    virtual void replace_source(uint64_t /*source_key*/) {}
    // Reads a file again, for its curves too.
    virtual bool supports_reload(uint64_t /*source_key*/) const { return false; }
    virtual void reload_source(uint64_t /*source_key*/) {}
    // Shows what is added to a file as it is written.
    virtual bool supports_follow(uint64_t /*source_key*/) const { return false; }
    virtual bool is_followed(uint64_t /*source_key*/) const { return false; }
    virtual void follow_source(uint64_t /*source_key*/, bool /*on*/) {}

    // Draws the fields of a source next to those of the same names of other sources, in the
    // plots on screen.  can_...: whether they show any that it has too.
    virtual bool        supports_add_to_plots() const { return false; }
    virtual bool        can_add_to_plots(uint64_t /*source_key*/) const { return false; }
    virtual std::string add_to_plots(uint64_t /*source_key*/) { return {}; }   // what it did

    // The field and those of the same name of the other sources, as (source key, field key).
    virtual std::vector<std::pair<uint64_t, uint64_t>> same_fields(uint64_t source_key,
                                                                   uint64_t field_key) const
    {
        return {{source_key, field_key}};
    }

    // Optional "open more" action shown on the provider row and in its empty
    // state (e.g. "Open Log..."), and the floating window with more detail.
    virtual std::string open_label() const { return {}; }
    virtual void        open() {}
    virtual std::string details_label() const { return {}; }
    virtual void        open_details() {}

    // Text shown under the provider when it has no sources.
    virtual std::string empty_hint() const { return {}; }
};

}   // namespace spectra::ui::data_sidebar
