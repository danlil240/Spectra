#pragma once

// binding_resolver.hpp — connects the data bindings of a layout file to data.
//
// When a layout is opened, every series is created empty and its binding URI
// (see data_binding.hpp) is resolved here:
//   topic://  through a TopicBindingProvider (the in-process topic server),
//             which subscribes now or queues a pending subscription that is
//             promoted when the publisher declares the topic;
//   csv://    through a CsvBindingProvider, which finds the file by name and
//             parses it, a large one in the background; the saved per-axes
//             transform steps are applied;
//   ulog://   through a UlogBindingProvider (the PX4 viewer's open log), else
//             a LogBindingFn;
//   log://    through a LogBindingFn (the logs open in the Log Browser).
// The providers are interfaces so tests can use fakes.

#include <atomic>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <spectra/fwd.hpp>
#include <string>
#include <unordered_map>
#include <vector>

#include "ui/data/csv_loader.hpp"
#include "workspace.hpp"

namespace spectra
{

class Series;
class UndoManager;
struct DataBinding;

using LayoutTransformStep = WorkspaceData::TransformState::Step;

// Feeds a live topic into an existing series.
class TopicBindingProvider
{
   public:
    enum class Result
    {
        Subscribed,    // topic exists: samples flow now
        Pending,       // topic not declared yet: subscribed once it is
        Unavailable,   // series / figure unknown, or no topic transport
    };

    virtual ~TopicBindingProvider() = default;

    // Feed samples of @p topic into @p series, which lives on axes
    // @p axes_index of figure @p figure_id.  Main thread only.
    virtual Result bind_topic(const std::string& topic,
                              FigureId           figure_id,
                              uint32_t           axes_index,
                              Series&            series) = 0;
};

// Finds and parses CSV files named by csv:// bindings.
class CsvBindingProvider
{
   public:
    virtual ~CsvBindingProvider() = default;

    // Full path of the file a binding names, or "" if it cannot be found.
    virtual std::string locate(const std::string& file_name) = 0;

    // Contents of @p path, parsed with @p options (CsvData::error is set on
    // failure).  The reference stays valid until the provider is destroyed or
    // its cache cleared.
    virtual const CsvData& load(const std::string& path, const CsvOptions& options) = 0;

    // False while load() would take long: the file is being read in the
    // background, ask again later.
    virtual bool ready(const std::string& /*path*/, const CsvOptions& /*options*/) { return true; }
};

// CsvBindingProvider over the file system.  A file name is looked up in this
// order: a file the user picked for that name (set_file()), then each search
// directory (typically the layout file's directory and the working
// directory).  Absolute names are used as they are.  Parsed files are cached.
// Main thread only.
class FileCsvBindingProvider final : public CsvBindingProvider
{
   public:
    void add_search_dir(const std::string& dir);
    // A layout is opened: its directories come before those of the layouts
    // opened earlier, and before the files that were picked for those.
    void                            search_first(const std::vector<std::string>& dirs);
    const std::vector<std::string>& search_dirs() const { return dirs_; }

    // Use @p path for bindings naming @p file_name (e.g. picked in a dialog).
    void set_file(const std::string& file_name, const std::string& path);

    std::string    locate(const std::string& file_name) override;
    const CsvData& load(const std::string& path, const CsvOptions& options = {}) override;

    void clear_cache() { cache_.clear(); }

    // Files from this size on are parsed on a worker thread.
    static constexpr std::uintmax_t BACKGROUND_BYTES = 4u * 1024u * 1024u;

    bool ready(const std::string& path, const CsvOptions& options = {}) override;
    // Takes in the files that are parsed by now; true when there was one.
    bool poll();
    struct Loading
    {
        std::string path;
        float       fraction = 0.0f;
    };
    // A file that is still being parsed.
    std::optional<Loading> loading() const;

   private:
    struct Job
    {
        std::atomic<float>   progress{0.0f};
        std::future<CsvData> result;
    };

    // A path and csv_options_text().
    using Key = std::pair<std::string, std::string>;

    std::vector<std::string>                     dirs_;
    std::unordered_map<std::string, std::string> picked_;
    std::unordered_map<std::string, std::string> picked_earlier_;   // for other layouts
    std::map<Key, CsvData>                       cache_;
    std::map<Key, std::unique_ptr<Job>>          jobs_;
};

enum class BindingStatus
{
    Bound,        // data loaded / topic subscribed
    Waiting,      // for the publisher of a topic, or a file that is being read
    Unresolved,   // nothing to bind to: see the message
};

struct BindingResult
{
    BindingStatus status = BindingStatus::Unresolved;
    std::string   message;            // reason when unresolved, details otherwise
    std::string   file{};             // csv, logs: path of the file the binding was found in
    bool          no_field = false;   // logs: the log is open, but has no such field
};

// Fills a series from a field of the log a window has open.  Implemented by
// the PX4 viewer (ulog://<topic>[/<multi_id>].<field path>).
class UlogBindingProvider
{
   public:
    virtual ~UlogBindingProvider() = default;

    // Load the field @p field of ULog topic @p topic into @p series.  @p topic
    // is the binding's topic part, an optional "/<multi_id>" included.  Reports
    // Bound, or Unresolved with the reason (no log open, no such topic or
    // field, unsupported series).  Main thread only.
    virtual BindingResult bind_ulog(const std::string& topic,
                                    const std::string& field,
                                    Series&            series) = 0;
    // The same for the open log that the binding names: DataBinding::file, "" for the one
    // that bind_ulog() reads.  BindingResult::file says which it was.
    virtual BindingResult bind_ulog_of(const std::string& /*file*/,
                                       const std::string& topic,
                                       const std::string& field,
                                       Series&            series)
    {
        return bind_ulog(topic, field, series);
    }
};

// Fills @p series on axes @p axes_index of @p figure_id from a field of an open
// log: a ulog:// or log:// binding, whose steps are applied afterwards.
using LogBindingFn = std::function<BindingResult(const DataBinding& binding,
                                                 Series&            series,
                                                 FigureId           figure_id,
                                                 uint32_t           axes_index)>;

// Fills the empty @p series on axes @p axes_index of @p figure_id from an
// add-on's own kind of source, or arranges that it is filled later.
using BindingFn = std::function<
    BindingResult(const std::string& uri, Series& series, FigureId figure_id, uint32_t axes_index)>;
// Add-ons' URI schemes without "://" ("ros").
using BindingFns = std::map<std::string, BindingFn, std::less<>>;

class BindingResolver
{
   public:
    // Any provider may be null: bindings of that kind are then unresolved.
    BindingResolver(TopicBindingProvider* topics,
                    CsvBindingProvider*   csv,
                    UlogBindingProvider*  ulog   = nullptr,
                    const BindingFns*     addons = nullptr,
                    LogBindingFn          logs   = {})
        : topics_(topics), csv_(csv), ulog_(ulog), addons_(addons), logs_(std::move(logs))
    {
    }

    // Resolve @p uri into @p series (on axes @p axes_index of figure
    // @p figure_id).  @p steps is the axes' saved transform pipeline, applied
    // to file data (not yet to live topics).  @p axes, when given, says on which
    // time base the x values of a CSV file go.
    BindingResult resolve(const std::string&                   uri,
                          Series&                              series,
                          FigureId                             figure_id,
                          uint32_t                             axes_index,
                          std::span<const LayoutTransformStep> steps = {},
                          const Axes*                          axes  = nullptr) const;

   private:
    TopicBindingProvider* topics_ = nullptr;
    CsvBindingProvider*   csv_    = nullptr;
    UlogBindingProvider*  ulog_   = nullptr;
    const BindingFns*     addons_ = nullptr;
    LogBindingFn          logs_;
};

// Of a line or scatter series; others have none to set.
void set_samples(Series& series, std::span<const double> x, std::span<const double> y);

// The samples that the csv:// binding @p binding names in @p data, x on the time
// base of @p axes (if given).  Its steps are not applied.  "", or why there are none.
// A column of words only has them for a state series (@p states): see
// csv_binding_words().
std::string csv_binding_samples(const CsvData&       data,
                                const DataBinding&   binding,
                                const Axes*          axes,
                                std::vector<double>& x,
                                std::vector<double>& y,
                                bool                 states = false);

// The words that the y of those samples are indices of; null when they are numbers.
const std::vector<std::string>* csv_binding_words(const CsvData& data, const DataBinding& binding);

// Applies saved transform steps (DataTransform types; disabled steps and
// unknown / custom types are skipped) to (x, y).  The step parameter is the
// Scale factor, Offset value, Clamp bound (clamps to [-|param|, |param|]) or
// FFT sample rate.
void apply_transform_steps(std::span<const LayoutTransformStep> steps,
                           std::vector<double>&                 x,
                           std::vector<double>&                 y);

// Shows the data of an axes whose series got other samples: all of it when
// @p fit_view (it did before), else what the view has to change to show any.
void show_data(Axes& axes, bool fit_view);

// The import options (csv_options_from_text()) with which the series of @p figures
// that were plotted from the CSV file at @p path read it.
std::string csv_read_options(std::span<Figure* const> figures, const std::string& path);

// How many series of @p figures were plotted from the CSV file or the log at @p path.
size_t count_csv_series(std::span<Figure* const> figures, const std::string& path);

// Which ones: their Series::instance_id().
std::vector<std::uint64_t> csv_series_ids(std::span<Figure* const> figures,
                                          const std::string&       path);

struct CsvReload
{
    size_t      series = 0;   // that have new samples
    size_t      kept   = 0;   // that kept their own
    std::string failed{};     // why the first of those did, if any
    // The other tables of the file that some of them are from (CsvOptions::table).
    std::vector<std::shared_ptr<const CsvData>> other_tables{};
    // logs: the fields that the new one does not have ("battery_status.current_a").
    std::vector<std::string> missing{};
    // Curves beside them that no file is behind and that were not computed again, by name: a
    // fit's, or a formula's that is not known or lacks a curve.
    std::vector<std::string> not_updated{};
    // Those that were: see Series::computed_from().
    std::vector<const Series*> computed{};
    std::string shift{};   // the time shift ("+1.70 s") that another file does not get
};

// "a, b, c and 4 more"
std::string first_names(const std::vector<std::string>& names);
// What a message about a file that was read again ends with: "\nNot updated: a, b", "" for none.
std::string not_updated_text(const std::vector<std::string>& names);
// The curves that have no data binding, such as the result of a formula or a fit: no file is
// read for them.  Not reference lines, shapes and what the legend leaves out.
std::vector<const Series*> curves_of_no_file(std::span<Figure* const> figures);
// Its label, or "(no name)".
std::string curve_name(const Series& series);

// Gives those series the samples of @p data, the file read again, as one undo
// step, and computes what was computed from them again.  They keep their style, and an axes the
// user zoomed keeps its view while that shows some of the data.
// @p only: the series with these IDs instead, whatever their bindings call the file
// ("../day2/run.csv" in a layout).
CsvReload reload_csv(UndoManager*                      undo,
                     std::span<Figure* const>          figures,
                     const std::string&                path,
                     std::shared_ptr<const CsvData>    data,
                     const std::vector<std::uint64_t>* only = nullptr);

// The same with another file: the series of @p from get the columns of the same
// names of @p data, the contents of the file @p to.  Their bindings name @p to
// from then on, and so do labels that tell files apart ("alt (run1)").  The time shift
// of @p from (Series::time_shift()) goes: another run starts at another time.  A series
// whose columns @p to does not have stays one of @p from, as it is.
// @p was: the contents of @p from, if at hand, which say how its dates were read.
// @p only: of the series of @p from those with these IDs (csv_series_ids()), when
// others may have come to it since.
CsvReload replace_csv(UndoManager*                      undo,
                      std::span<Figure* const>          figures,
                      const std::string&                from,
                      const std::string&                to,
                      std::shared_ptr<const CsvData>    data,
                      const CsvData*                    was  = nullptr,
                      const std::vector<std::uint64_t>* only = nullptr);

// Fills a series on @p axes with what the binding @p uri names; one that it cannot fill
// stays as it is.
using ReadSeriesFn =
    std::function<BindingResult(const std::string& uri, Series& series, Axes& axes)>;

// The same for the log @p from: its series get the fields of the same names of the log
// @p to, which @p read reads.  @p from "": those that name no log.  Plots without other
// curves that count from the start of the recording count from that of @p to.
CsvReload replace_log_curves(UndoManager*             undo,
                             std::span<Figure* const> figures,
                             const std::string&       from,
                             const std::string&       to,
                             const ReadSeriesFn&      read);

// What the csv:// binding @p binding reads and @p data does not have ("no column
// 'alt'"); "" when nothing is missing.
std::string missing_in_csv(const CsvData& data, const DataBinding& binding);

}   // namespace spectra
