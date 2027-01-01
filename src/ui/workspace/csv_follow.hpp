#pragma once

// csv_follow.hpp — the curves of CSV files that grow or are written again.
//
// Every file with a curve (a csv:// data binding) is watched, and the app is told
// when it has more rows or was written again.  The curves of a file that is followed
// get its new rows as they are written, as if the file had been opened later:
//  - appended rows are no undo steps; a file that started over is one ("Reload"),
//    with every curve that is not a part of the new file read again;
//  - each curve is compared with the rows of the file before it gets any, so one
//    that the user made from other data stays as it is;
//  - what was computed from the curves (Series::computed_from()) is computed again;
//  - an axes that shows all of its data goes on showing all of it, one that shows
//    its newest samples moves with them, any other view stays;
//  - the oldest rows go when there are too many (MAX_ROWS).

#include <spectra/axes.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ui/commands/computed_series.hpp"
#include "ui/data/csv_loader.hpp"
#include "ui/data/csv_watch.hpp"

namespace spectra
{

class Figure;
class UndoManager;

struct CsvFollowEvent
{
    enum class Kind : uint8_t
    {
        Grew,       // not followed: it has new rows
        Changed,    // not followed: it was written again
        Rows,       // followed: `rows` came to `data`, or all of `data` is new
        Reloaded,   // followed: it is another file now, its curves were read again
        Left,       // followed: rows came, and `not_updated` do not get them (said once)
        Trouble,    // followed: it cannot be read now (`text`)
        Trimmed,    // followed: the oldest rows are let go from now on
        Ended,      // a stream has ended; it is followed until its curves have all of it
    };
    Kind                           kind = Kind::Grew;
    std::string                    path{};
    std::shared_ptr<const CsvData> data{};
    std::shared_ptr<const CsvData> rows{};
    CsvFileStamp                   stamp{};
    size_t                         curves = 0;      // Reloaded: that have the new data
    size_t                         kept   = 0;      // and those that stayed
    std::string                    text{};          // why
    std::vector<std::string>       not_updated{};   // Reloaded, Left: see CsvReload
};

class CsvFollow
{
   public:
    struct Host
    {
        // The open figures.
        std::function<std::vector<Figure*>()> figures{};
        // Full path of the file that a binding calls `source`; "" when it is not found.
        std::function<std::string(const Figure&, const std::string& source)> locate{};
        // How a file was read that is listed in the app; nothing when it is not.
        struct Listed
        {
            CsvOptions                  options{};
            std::optional<CsvFileStamp> stamp{};
            size_t                      rows = 0;
        };
        std::function<std::optional<Listed>(const std::string& path)> listed{};
        std::function<UndoManager*(const Figure&)>                    undo{};
        // Around a change of the curves.
        std::function<void()> before{};
        std::function<void()> after{};
        // On another thread: update() has something to do.
        std::function<void()> wake{};
    };

    explicit CsvFollow(Host host, std::chrono::milliseconds every = std::chrono::seconds(1));
    ~CsvFollow();
    CsvFollow(const CsvFollow&)            = delete;
    CsvFollow& operator=(const CsvFollow&) = delete;

    // Once a frame: gives the curves the rows that came.
    std::vector<CsvFollowEvent> update();

    // `stream`: the file is written by this program.
    void follow(const std::string& path, std::shared_ptr<CsvStream> stream = {});
    void unfollow(const std::string& path);
    bool follows(const std::string& path) const;
    // Files that a layout says are followed, as its bindings call them: each from the
    // moment a curve of it is there.
    void follow_later(const std::vector<std::string>& sources);
    // The file was read again by the app: what happened to it before is old news.
    void read_again(const std::string& path);

    // The files that have a curve in one of `figures`, by their full paths.
    std::vector<std::string> files_in(const std::vector<const Figure*>& figures);
    // The rows of a followed file, read like that; null before they are.
    std::shared_ptr<const CsvData> rows_of(const std::string& path,
                                           const CsvOptions&  options) const;
    bool                           follows_any() const;

    // No more rows than this are kept of a followed file, or values in all its
    // columns; as many as it had at first when these are more.
    static constexpr size_t MAX_ROWS   = 5'000'000;
    static constexpr size_t MAX_VALUES = 100'000'000;
    void                    set_max_rows(size_t rows) { max_rows_ = rows; }   // for tests

   private:
    // A curve in a figure, for the time of one update().
    struct Place
    {
        Figure*     figure;
        Axes*       axes;
        Series*     series;
        std::string path;
    };
    // What a curve has of the rows of its file.
    struct Curve
    {
        enum class How : uint8_t
        {
            Rows,     // some of them, in their order
            Sorted,   // the same, sorted by x
            Steps,    // made from all of them (DataBinding::steps)
            Ahead,    // it was read later than the rows that are here
            Own,      // other samples: it is left alone
        };
        struct Computed
        {
            std::vector<double> x{};
            std::vector<double> y{};
            std::string         error{};
            std::atomic<bool>   done{false};
        };

        How           how      = How::Own;
        std::uint64_t revision = 0;   // of the samples, as they were left here
        std::string   uri{};
        size_t        first    = 0;   // row of the file
        size_t        count    = 0;
        bool          half_row = false;    // its last sample is of a row that was not complete
        std::optional<double> first_x{};   // of the file, not on the time base of the axes
        double                last_x  = std::numeric_limits<double>::lowest();   // of the curve
        bool                  forward = true;   // x goes on as the rows do
        // Steps over many rows are worked out on another thread.
        std::shared_ptr<Computed> computed{};
        std::future<void>         computing{};
        bool                      stale = false;   // rows came since it began
    };
    // One way to read a followed file.
    struct Tail
    {
        std::string                              path{};
        CsvOptions                               options{};
        uint64_t                                 id = 0;   // of the watch
        std::shared_ptr<CsvData>                 all{};
        size_t                                   max_rows = 0;
        std::unordered_map<std::uint64_t, Curve> curves{};   // by Series::instance_id()
    };
    struct File
    {
        bool                        followed = false;
        std::shared_ptr<CsvStream>  stream{};
        uint64_t                    id = 0;    // of the watch when not followed
        std::map<std::string, Tail> tails{};   // by csv_options_text()
        bool                        in_trouble = false;
        bool                        trimmed    = false;
        bool                        ended      = false;   // the stream
        std::set<std::uint64_t>     left{};               // curves that were named as such
    };
    // A curve that is being computed from others, on another thread.
    struct Result
    {
        ComputedInputs    inputs{};
        ComputedSamples   samples{};
        std::atomic<bool> done{false};
        std::uint64_t     revision = 0;       // of the curve when it began
        bool              stale    = false;   // the others changed since
        std::future<void> computing{};        // last: ends before the rest goes
    };
    // The live window that an axes got here.
    struct View
    {
        float seconds = 0.0f;
        bool  whole   = false;   // it shows all of the data
        bool  theirs  = false;   // topics are on it too: it stays when following ends
        // These y limits were fixed so that nothing moved.
        std::optional<AxisLimits> frozen_y{};
    };

    std::uint64_t      signature() const;
    std::vector<Place> places();
    void               watch_files(const std::vector<Place>& places);
    void               let_ended_go();
    void               take_news(CsvNews& news, const std::vector<Place>& places);
    void               take_whole(const std::string&        path,
                                  File&                     file,
                                  Tail&                     tail,
                                  const std::vector<Place>& places);
    void               take_rows(Tail& tail, const CsvData& rows, const std::vector<Place>& places);
    bool               let_old_rows_go(Tail& tail, const std::vector<Place>& places);
    std::vector<std::string> newly_left(const std::string&        path,
                                        File&                     file,
                                        const std::vector<Place>& places);

    // The curves of `tail` among `places`.
    std::vector<const Place*> curves_of(const Tail& tail, const std::vector<Place>& places) const;
    void                      attach_changed(Tail& tail, const std::vector<Place>& places);
    // Finds the samples of a curve among the rows and gives it those that came since.
    // `exactly`: all of its values are those of the file.  False: they are other ones.
    bool attach(Tail& tail, const Place& place, bool exactly);
    bool attach_steps(Tail& tail, Curve& curve, const Place& place, bool exactly);
    // `states`: what the y of a state series are indices of.
    void add(Curve&                          curve,
             const Place&                    place,
             std::span<const double>         x,
             std::span<const double>         y,
             const std::vector<std::string>& states);
    void sort_again(Tail& tail, Curve& curve, const Place& place);
    void compute(Tail& tail, Curve& curve, const Place& place);
    bool computed() const;
    void take_computed(const std::vector<Place>& places);

    // The curves that get the rows of followed files, and those that are computed from them,
    // each with whether its x goes forward.
    std::map<const Series*, std::pair<Axes*, bool>> growing(const std::vector<Place>& places) const;
    void update_results(const std::vector<Place>& places);

    void start_view(bool forward, Axes& of);
    void move_views();
    void end_views(const std::vector<Place>& places);
    void changing();

    Host                                                                   host_;
    CsvWatch                                                               watch_;
    size_t                                                                 max_rows_ = MAX_ROWS;
    std::map<std::string, File>                                            files_;
    std::vector<std::string>                                               later_;
    std::unordered_map<std::uint64_t, std::pair<std::string, std::string>> located_;
    std::unordered_map<std::uint64_t, View>          views_;     // by Axes::instance_id()
    std::set<const Series*>                          changed_;   // in this update()
    std::map<std::uint64_t, std::unique_ptr<Result>> results_;   // by Series::instance_id()
    std::vector<CsvFollowEvent>                      events_;
    std::uint64_t                                    signature_ = 0;
    bool                                             look_      = false;
    bool                                             changing_  = false;
};

}   // namespace spectra
