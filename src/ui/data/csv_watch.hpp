#pragma once

// csv_watch.hpp — CSV files that change while they are plotted.
//
// A file that is watched is looked at once a second (size and time of the last
// write): it may have more rows, or it was written again.  A file that is followed
// is read too: its new rows, or all of it once it starts over.  All of that happens
// on threads of its own, a followed file on one that it does not share, so a network
// drive that does not answer holds up nothing else.  Without files there are none.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui/data/csv_loader.hpp"

namespace spectra
{

// A version of a file.
struct CsvFileStamp
{
    std::uintmax_t                  bytes = 0;
    std::filesystem::file_time_type written{};

    bool operator==(const CsvFileStamp&) const = default;
};
// Nothing when there is no such file, or it cannot be asked.
std::optional<CsvFileStamp> csv_file_stamp(const std::string& path);

// A followed file that is written by this program (standard input).
class CsvStream
{
   public:
    virtual ~CsvStream() = default;
    // Nothing is written to it any more.
    virtual bool ended() const = 0;
    // Called once the bytes up to `read` were read.  It may cut out rows it has no
    // room for, from `data_start` on; returns how many bytes that were.
    virtual std::uintmax_t make_room(std::uintmax_t data_start, std::uintmax_t read) = 0;
};

struct CsvNews
{
    enum class Kind : uint8_t
    {
        Grew,      // watched: more was written below what was there
        Changed,   // watched: it was written again, or replaced
        Whole,     // followed: `data` is all of it, at first and when it started over
        Rows,      // followed: `data` is what CsvTail::more() gave
        Trouble,   // followed: `text` says why it cannot be read now; it is tried again
        Ended,     // followed: no more rows will come
    };
    uint64_t                 id   = 0;   // that CsvWatch gave the file
    Kind                     kind = Kind::Grew;
    std::shared_ptr<CsvData> data{};
    CsvFileStamp             stamp{};   // the version it is about
    std::string              text{};    // Ended: why there were no rows
};

// One file.  look() is called once a second, always on the same thread.
class CsvFileWatch
{
   public:
    // Only watched.  `seen`: the version that was read, if known.
    CsvFileWatch(std::string path, std::optional<CsvFileStamp> seen);
    // Followed.
    CsvFileWatch(std::string path, const CsvOptions& options, std::shared_ptr<CsvStream> stream);

    // What happened since the last look.  `cancel` ends a long read.
    std::optional<CsvNews> look(const std::atomic<bool>* cancel = nullptr);
    // The last look left some of the file for the next one, which need not wait.
    bool has_more() const { return more_; }

   private:
    // The bytes around which a file grows: its first ones, and those before a place in it.
    struct Marks
    {
        std::uintmax_t at = 0;
        std::string    head{};
        std::string    tail{};
    };

    std::optional<CsvNews> look_from_outside();
    std::optional<CsvNews> look_inside(const std::atomic<bool>* cancel);
    std::optional<CsvNews> look_further(const CsvFileStamp& now, const std::atomic<bool>* cancel);
    std::optional<CsvNews> read_whole(const CsvFileStamp& now, const std::atomic<bool>* cancel);
    std::optional<CsvNews> read_rows(const CsvFileStamp& now, const std::atomic<bool>* cancel);
    std::optional<CsvNews> trouble(std::string text);
    bool                   goes_on(const CsvFileStamp& now);
    bool                   is_end(const CsvFileStamp& now);
    void                   keep_marks(std::string_view read);
    void                   let_stream_go();

    std::string                 path_;
    bool                        followed_ = false;
    std::optional<CsvFileStamp> stamp_{};   // of the last look
    Marks                       marks_{};

    // Watched.
    CsvFileStamp seen_{};
    bool         told_grew_    = false;
    bool         told_changed_ = false;
    bool         has_marks_    = false;

    // Followed.
    CsvOptions                 options_{};
    CsvTail                    tail_;
    std::shared_ptr<CsvStream> stream_{};
    bool                       reading_   = false;    // it was read once, marks_ say how far
    int                        bad_looks_ = 0;        // since it could be read
    std::string                trouble_{};            // why
    bool                       in_trouble_ = false;   // and that was told
    bool                       took_end_   = false;   // of the stream, its last row too
    bool                       over_       = false;   // and that was told
    bool                       more_       = false;
    int                        differs_    = 0;   // looks since it started over
    std::uint64_t              hash_       = 0;   // of the bytes read
};

// The files of a program, on threads.  Used by one thread.
class CsvWatch
{
   public:
    // `wake` is called on another thread when there is news.
    explicit CsvWatch(std::function<void()>     wake  = {},
                      std::chrono::milliseconds every = std::chrono::seconds(1));
    ~CsvWatch();
    CsvWatch(const CsvWatch&)            = delete;
    CsvWatch& operator=(const CsvWatch&) = delete;

    // An id for the file, never 0.
    uint64_t watch(const std::string& path, std::optional<CsvFileStamp> seen);
    uint64_t follow(const std::string&         path,
                    const CsvOptions&          options,
                    std::shared_ptr<CsvStream> stream = {});
    // Nothing is told about it any more.
    void stop(uint64_t id);

    // What was found since the last call, oldest first.
    std::vector<CsvNews> take();

    size_t file_count() const { return files_.size(); }

   private:
    struct File;
    struct Inbox;
    struct Worker;

    uint64_t add(CsvFileWatch file, bool alone);

    std::shared_ptr<Inbox>             inbox_;
    std::chrono::milliseconds          every_;
    std::shared_ptr<Worker>            shared_worker_;
    std::vector<std::shared_ptr<File>> files_;
    uint64_t                           next_id_ = 1;
};

}   // namespace spectra
