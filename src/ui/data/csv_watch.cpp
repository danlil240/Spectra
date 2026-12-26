#include "ui/data/csv_watch.hpp"

#include <spectra/logger.hpp>

#include <algorithm>
#include <fstream>
#include <new>
#include <system_error>
#include <thread>
#include <utility>

#include "ui/data/table_file.hpp"

namespace spectra
{

namespace fs = std::filesystem;

namespace
{

// Enough of a file to tell it from another one.
constexpr size_t MARK_BYTES = 4096;
// More than this is read in several looks.
constexpr std::uintmax_t MOST_AT_ONCE = 256u * 1024u * 1024u;
// A file that is being written again is short for a moment: it has started over when
// it still is another one at the next look.
constexpr int LOOKS_TO_START_OVER = 2;
// A log that is rotated is gone for a moment.
constexpr int LOOKS_TO_TELL_TROUBLE = 5;

// The bytes [from, to) of a file; fewer when it is shorter, nothing when it cannot be read.
std::optional<std::string> read_bytes(const std::string& path,
                                      std::uintmax_t     from,
                                      std::uintmax_t     to)
{
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open() || !in.seekg(static_cast<std::streamoff>(from)))
        return std::nullopt;
    std::string bytes(static_cast<size_t>(to - from), '\0');
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (in.bad())
        return std::nullopt;
    bytes.resize(static_cast<size_t>(std::max<std::streamsize>(in.gcount(), 0)));
    return bytes;
}

// The bytes one after the other, so that a file can be hashed in any pieces.
std::uint64_t add_to_hash(std::uint64_t hash, std::string_view bytes)
{
    for (const char c : bytes)
        hash = (hash ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
    return hash;
}
constexpr std::uint64_t HASH_START = 14695981039346656037ULL;

std::optional<std::uint64_t> hash_file(const std::string&       path,
                                       std::uintmax_t           bytes,
                                       const std::atomic<bool>* cancel)
{
    static constexpr std::uintmax_t PIECE = 4u * 1024u * 1024u;
    std::uint64_t                   hash  = HASH_START;
    for (std::uintmax_t at = 0; at < bytes; at += PIECE)
    {
        const auto piece = read_bytes(path, at, std::min(bytes, at + PIECE));
        if (!piece || (cancel && cancel->load()))
            return std::nullopt;
        hash = add_to_hash(hash, *piece);
    }
    return hash;
}

}   // namespace

std::optional<CsvFileStamp> csv_file_stamp(const std::string& path)
{
    std::error_code ec;
    CsvFileStamp    stamp;
    stamp.bytes = fs::file_size(path, ec);
    if (ec)
        return std::nullopt;
    stamp.written = fs::last_write_time(path, ec);
    return ec ? std::nullopt : std::optional(stamp);
}

// ─── CsvFileWatch ────────────────────────────────────────────────────────────

CsvFileWatch::CsvFileWatch(std::string path, std::optional<CsvFileStamp> seen)
    : path_(std::move(path)), stamp_(seen), seen_(seen.value_or(CsvFileStamp{}))
{
}

CsvFileWatch::CsvFileWatch(std::string                path,
                           const CsvOptions&          options,
                           std::shared_ptr<CsvStream> stream)
    : path_(std::move(path)), followed_(true), options_(options), tail_(options),
      stream_(std::move(stream))
{
}

std::optional<CsvNews> CsvFileWatch::look(const std::atomic<bool>* cancel)
{
    more_ = false;
    return followed_ ? look_inside(cancel) : look_from_outside();
}

// True when the file still has what it had around marks_.
bool CsvFileWatch::goes_on(const CsvFileStamp& now)
{
    if (now.bytes < marks_.at)
        return false;
    const auto head = read_bytes(path_, 0, marks_.head.size());
    const auto tail = read_bytes(path_, marks_.at - marks_.tail.size(), marks_.at);
    return head && tail && *head == marks_.head && *tail == marks_.tail;
}

std::optional<CsvNews> CsvFileWatch::look_from_outside()
{
    const auto now = csv_file_stamp(path_);
    if (!now)
        return std::nullopt;   // gone, or away for a moment: its curves are what is left of it
    const bool settled = stamp_ == now;
    if (!stamp_)
        seen_ = *now;
    stamp_ = now;
    if (*now == seen_)
    {
        if (has_marks_)
            return std::nullopt;
        const std::uintmax_t length = std::min<std::uintmax_t>(now->bytes, MARK_BYTES);
        const auto           head   = read_bytes(path_, 0, length);
        const auto           tail   = read_bytes(path_, now->bytes - length, now->bytes);
        has_marks_                  = head && tail;
        if (has_marks_)
            marks_ = {now->bytes, *head, *tail};
        return std::nullopt;
    }
    if (told_changed_)
        return std::nullopt;
    // Without marks (it changed before the first look) only its size tells.
    const bool  grew = has_marks_ ? goes_on(*now) : now->bytes > seen_.bytes;
    std::string why_not;
    // Only text can be followed: a workbook or an array file that grew is another one.
    if (grew && now->bytes > seen_.bytes && !find_table_reader(path_, why_not))
    {
        if (std::exchange(told_grew_, true))
            return std::nullopt;
        return CsvNews{.kind = CsvNews::Kind::Grew, .stamp = *now};
    }
    // Who writes it again is not done yet.
    if (!settled && ++differs_ < LOOKS_TO_START_OVER)
        return std::nullopt;
    told_changed_ = true;
    return CsvNews{.kind = CsvNews::Kind::Changed, .stamp = *now};
}

std::optional<CsvNews> CsvFileWatch::trouble(std::string text)
{
    trouble_   = std::move(text);
    bad_looks_ = std::min(bad_looks_ + 1, LOOKS_TO_TELL_TROUBLE);
    if (in_trouble_ || bad_looks_ < LOOKS_TO_TELL_TROUBLE)
        return std::nullopt;
    in_trouble_ = true;
    return CsvNews{.kind  = CsvNews::Kind::Trouble,
                   .stamp = stamp_.value_or(CsvFileStamp{}),
                   .text  = trouble_};
}

std::optional<CsvNews> CsvFileWatch::look_inside(const std::atomic<bool>* cancel)
{
    if (over_)
        return std::nullopt;
    const bool at_end = stream_ && !took_end_ && stream_->ended();   // before its size is asked
    const auto now    = csv_file_stamp(path_);
    if (!now)
    {
        stamp_.reset();
        return trouble("The file is not there");
    }
    try
    {
        std::optional<CsvNews> news;
        // A look that fails is made again, whatever the date of the file says.
        const bool look_again = std::exchange(stamp_, std::nullopt) != now || at_end;
        if (!look_again)
        {
            stamp_ = now;
            if (bad_looks_ > 0)
                news = trouble(trouble_);
        }
        else if (!reading_)
            news = read_whole(*now, cancel);
        else
            news = look_further(*now, cancel);
        if (took_end_ && !news)
        {
            over_ = true;
            return CsvNews{.kind = CsvNews::Kind::Ended, .stamp = *now, .text = trouble_};
        }
        return news;
    }
    catch (const std::bad_alloc&)
    {
        return trouble("Not enough memory to read this file");
    }
}

std::optional<CsvNews> CsvFileWatch::look_further(const CsvFileStamp&      now,
                                                  const std::atomic<bool>* cancel)
{
    const bool grew = now.bytes > marks_.at;
    bool       same = goes_on(now);
    if (same && !grew && !stream_)
    {
        // Written, but not more of it: was it changed in between?
        const auto hash = hash_file(path_, marks_.at, cancel);
        if (!hash)
            return trouble("The file cannot be read");
        same = *hash == hash_;
    }
    if (same)
    {
        differs_ = 0;
        return read_rows(now, cancel);
    }
    return ++differs_ < LOOKS_TO_START_OVER ? std::nullopt : read_whole(now, cancel);
}

// All that was written to the stream is in the bytes of `now`.
bool CsvFileWatch::is_end(const CsvFileStamp& now)
{
    const bool end = stream_ && stream_->ended() && csv_file_stamp(path_) == now;
    took_end_      = took_end_ || end;
    return end;
}

std::optional<CsvNews> CsvFileWatch::read_whole(const CsvFileStamp&      now,
                                                const std::atomic<bool>* cancel)
{
    const auto text = read_bytes(path_, 0, now.bytes);
    if (!text)
        return trouble("The file cannot be read");
    auto data = std::make_shared<CsvData>(tail_.start(*text, is_end(now), nullptr, cancel));
    stamp_    = now;
    if (!data->error.empty())
        // One that has just started over has no rows yet; its curves stay until it has.
        return reading_ ? std::nullopt : trouble(data->error);
    const std::string_view read = std::string_view(*text).substr(0, tail_.taken());
    marks_                      = {.at = read.size()};
    keep_marks(read);
    hash_       = add_to_hash(HASH_START, read);
    reading_    = true;
    differs_    = 0;
    in_trouble_ = false;
    bad_looks_  = 0;
    trouble_.clear();
    let_stream_go();
    return CsvNews{.kind = CsvNews::Kind::Whole, .data = std::move(data), .stamp = now};
}

// `read`: the bytes up to marks_.at that came last.
void CsvFileWatch::keep_marks(std::string_view read)
{
    marks_.head += read.substr(0, MARK_BYTES - marks_.head.size());
    marks_.tail += read.substr(read.size() - std::min(read.size(), MARK_BYTES));
    marks_.tail.erase(0, marks_.tail.size() - std::min(marks_.tail.size(), MARK_BYTES));
}

// A stream may cut out what was read of it.
void CsvFileWatch::let_stream_go()
{
    const std::uintmax_t cut =
        stream_ && tail_.data_start() > 0 ? stream_->make_room(tail_.data_start(), marks_.at) : 0;
    if (cut == 0)
        return;
    // The rows that are left stand further up now.
    more_ = true;
    marks_.at -= cut;
    const auto length = std::min<std::uintmax_t>(marks_.at, MARK_BYTES);
    const auto head   = read_bytes(path_, 0, length);
    const auto tail   = read_bytes(path_, marks_.at - length, marks_.at);
    if (head && tail)
        marks_ = {marks_.at, *head, *tail};
    stamp_.reset();
}

std::optional<CsvNews> CsvFileWatch::read_rows(const CsvFileStamp&      now,
                                               const std::atomic<bool>* cancel)
{
    const std::uintmax_t end  = std::min(now.bytes, marks_.at + MOST_AT_ONCE);
    const auto           text = read_bytes(path_, marks_.at, end);
    if (!text)
        return trouble("The file cannot be read");
    const bool all  = end == now.bytes;
    auto       rows = tail_.more(*text, all && is_end(now));
    if (!rows)
        return read_whole(now, cancel);
    const std::string_view read = std::string_view(*text).substr(0, tail_.taken());
    hash_                       = add_to_hash(hash_, read);
    marks_.at += read.size();
    keep_marks(read);
    more_ = !all;
    if (all)
        stamp_ = now;
    let_stream_go();
    bad_looks_ = 0;
    trouble_.clear();
    // None, but it can be read again.
    if (!std::exchange(in_trouble_, false) && rows->num_rows == 0)
        return std::nullopt;
    return CsvNews{.kind  = CsvNews::Kind::Rows,
                   .data  = std::make_shared<CsvData>(std::move(*rows)),
                   .stamp = now};
}

// ─── CsvWatch ────────────────────────────────────────────────────────────────

struct CsvWatch::File
{
    File(uint64_t the_id, CsvFileWatch the_watch) : id(the_id), watch(std::move(the_watch)) {}

    uint64_t                id;
    CsvFileWatch            watch;   // of the worker's thread alone
    std::atomic<bool>       stop{false};
    std::shared_ptr<Worker> worker{};
};

struct CsvWatch::Inbox
{
    std::mutex            mutex;
    std::vector<CsvNews>  news;
    std::function<void()> wake;
};

// Looks at its files on a thread, until it has none.
struct CsvWatch::Worker
{
    std::mutex                         mutex;
    std::condition_variable            changed;
    std::vector<std::shared_ptr<File>> files;
    bool                               news_of_files = false;
    bool                               running       = false;

    // Keeps itself alive: a read that does not come back must not hold up the program.
    static void run(const std::shared_ptr<Worker>& self,
                    const std::shared_ptr<Inbox>&  inbox,
                    std::chrono::milliseconds      every)
    {
        std::unique_lock lock(self->mutex);
        while (!self->files.empty())
        {
            const std::vector<std::shared_ptr<File>> files = self->files;
            self->news_of_files                            = false;
            bool more                                      = false;
            lock.unlock();
            for (const auto& file : files)
            {
                std::optional<CsvNews> news =
                    file->stop ? std::nullopt : file->watch.look(&file->stop);
                more = more || file->watch.has_more();
                if (!news || file->stop)
                    continue;
                news->id = file->id;
                {
                    const std::scoped_lock in(inbox->mutex);
                    inbox->news.push_back(std::move(*news));
                }
                if (inbox->wake)
                    inbox->wake();
            }
            lock.lock();
            if (!more)
                self->changed.wait_for(lock, every, [&] { return self->news_of_files; });
        }
        self->running = false;
        self->changed.notify_all();
    }
};

CsvWatch::CsvWatch(std::function<void()> wake, std::chrono::milliseconds every)
    : inbox_(std::make_shared<Inbox>()), every_(every)
{
    inbox_->wake = std::move(wake);
}

CsvWatch::~CsvWatch()
{
    std::vector<std::shared_ptr<Worker>> workers;
    for (const auto& file : files_)
        workers.push_back(file->worker);
    while (!files_.empty())
        stop(files_.back()->id);
    // Those that are in the middle of a file that does not answer are left behind.
    const auto patience = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    for (const auto& worker : workers)
    {
        std::unique_lock lock(worker->mutex);
        worker->changed.wait_until(lock, patience, [&] { return !worker->running; });
    }
}

uint64_t CsvWatch::watch(const std::string& path, std::optional<CsvFileStamp> seen)
{
    return add(CsvFileWatch(path, seen), false);
}

uint64_t CsvWatch::follow(const std::string&         path,
                          const CsvOptions&          options,
                          std::shared_ptr<CsvStream> stream)
{
    return add(CsvFileWatch(path, options, std::move(stream)), true);
}

uint64_t CsvWatch::add(CsvFileWatch file, bool alone)
{
    auto added    = std::make_shared<File>(next_id_++, std::move(file));
    auto worker   = alone || !shared_worker_ ? std::make_shared<Worker>() : shared_worker_;
    added->worker = worker;
    if (!alone)
        shared_worker_ = worker;
    files_.push_back(added);

    const std::scoped_lock lock(worker->mutex);
    worker->files.push_back(std::move(added));
    worker->news_of_files = true;
    worker->changed.notify_all();
    if (worker->running)
        return files_.back()->id;
#ifndef __EMSCRIPTEN__   // no threads, and no file that another program writes
    try
    {
        std::thread(&Worker::run, worker, inbox_, every_).detach();
        worker->running = true;
    }
    catch (const std::system_error& e)
    {
        SPECTRA_LOG_WARN("csv", "Files are not watched: no more threads ({})", e.what());
    }
#endif
    return files_.back()->id;
}

void CsvWatch::stop(uint64_t id)
{
    const auto it = std::ranges::find(files_, id, [](const auto& file) { return file->id; });
    if (it == files_.end())
        return;
    const std::shared_ptr<File> file = *it;
    files_.erase(it);
    file->stop                    = true;
    Worker&                worker = *file->worker;
    const std::scoped_lock lock(worker.mutex);
    std::erase(worker.files, file);
    worker.news_of_files = true;
    worker.changed.notify_all();
}

std::vector<CsvNews> CsvWatch::take()
{
    std::vector<CsvNews> news;
    {
        const std::scoped_lock lock(inbox_->mutex);
        news.swap(inbox_->news);
    }
    std::erase_if(news,
                  [&](const CsvNews& n) {
                      return std::ranges::find(files_, n.id, [](const auto& f) { return f->id; })
                             == files_.end();
                  });
    return news;
}

}   // namespace spectra
