// test_csv_follow.cpp — CSV files that grow or are written again: what the watch
// says about them, and what the curves that were plotted from them get.

#include <gtest/gtest.h>
#include <spectra/axes.hpp>
#include <spectra/figure.hpp>
#include <spectra/series.hpp>
#include <spectra/series_states.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "computed_curves.hpp"
#include "core/data_binding.hpp"
#include "core/stored_samples.hpp"
#include "io/file_type.hpp"
#include "io/shared_file.hpp"
#include "table_file_makers.hpp"
#include "ui/app/stdin_spool.hpp"
#include "ui/commands/computed_series.hpp"
#include "ui/commands/doc_edit.hpp"
#include "ui/commands/undo_manager.hpp"
#include "ui/data/csv_plot.hpp"
#include "ui/data/csv_watch.hpp"
#include "ui/data/time_axis.hpp"
#include "ui/workspace/binding_resolver.hpp"
#include "ui/workspace/csv_follow.hpp"

using namespace spectra;
using Kind = CsvNews::Kind;

namespace
{

// A file in a folder of its own.  Every write gives it a later date, whatever the
// clock of the file system can tell apart.
class LogFile
{
   public:
    explicit LogFile(const std::string& name = "run1.csv")
    {
        static std::atomic<int> next{0};
        dir_ = std::filesystem::temp_directory_path()
               / ("spectra_follow_"
                  + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())
                  + "_" + std::to_string(next++));
        std::filesystem::create_directories(dir_);
        path_ = dir_ / name;
    }
    ~LogFile()
    {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }
    LogFile(const LogFile&)            = delete;
    LogFile& operator=(const LogFile&) = delete;

    std::string path() const { return path_.string(); }
    void        write(const std::string& text) { put(text, std::ios::trunc); }
    void        append(const std::string& text) { put(text, std::ios::app); }
    void        touch()
    {
        date_ += std::chrono::seconds(1);
        std::filesystem::last_write_time(path_, date_);
    }
    void remove() { std::filesystem::remove(path_); }

   private:
    void put(const std::string& text, std::ios::openmode how)
    {
        {
            std::ofstream out(path_, std::ios::binary | how);
            out << text;
        }
        touch();
    }

    std::filesystem::path           dir_;
    std::filesystem::path           path_;
    std::filesystem::file_time_type date_ = std::filesystem::file_time_type::clock::now();
};

std::string rows(int from, int to, const std::string& end = "\n")
{
    std::string out;
    for (int i = from; i < to; ++i)
        out += std::to_string(i) + "," + std::to_string(i * 10) + end;
    return out;
}

// The y values of news with data.
std::vector<double> values(const std::optional<CsvNews>& news)
{
    return news && news->data ? news->data->columns.at(1) : std::vector<double>{-1.0};
}

std::optional<Kind> kind(const std::optional<CsvNews>& news)
{
    return news ? std::optional(news->kind) : std::nullopt;
}

// Standard input that a test writes.
class TestStream : public CsvStream
{
   public:
    bool           ended() const override { return done; }
    std::uintmax_t make_room(std::uintmax_t data_start, std::uintmax_t read) override
    {
        if (!file || read < 2000)
            return 0;
        // Everything read goes; the names stay.
        std::ifstream in(file->path(), std::ios::binary);
        std::string   text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        in.close();
        file->write(text.substr(0, data_start) + text.substr(read));
        return read - data_start;
    }

    std::atomic<bool> done{false};
    LogFile*          file = nullptr;
};

}   // namespace

TEST(CsvFileWatch, AFollowedFileGivesAllOfItThenItsNewRows)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 3));
    CsvFileWatch watch(file.path(), {}, nullptr);
    auto         news = watch.look();
    ASSERT_EQ(kind(news), Kind::Whole);
    EXPECT_EQ(values(news), (std::vector<double>{0, 10, 20}));
    EXPECT_FALSE(watch.look()) << "nothing was written";

    file.append("3,30\n4,4");
    news = watch.look();
    ASSERT_EQ(kind(news), Kind::Rows);
    EXPECT_EQ(values(news), std::vector<double>{30}) << "4,4 is the start of 4,40";
    EXPECT_EQ(news->data->rows_before, 3u);
    file.append("0\r");
    EXPECT_FALSE(watch.look());
    file.append("\n");
    EXPECT_EQ(values(watch.look()), std::vector<double>{40});
}

TEST(CsvFileWatch, AFileThatStartsOverIsReadWholeOnceItIsSure)
{
    for (const std::string next : {"t,v\n0,7\n", "t,v\n0,7\n1,7\n2,7\n3,7\n4,7\n5,7\n6,7\n"})
    {
        LogFile file;
        file.write("t,v\n" + rows(0, 3));
        CsvFileWatch watch(file.path(), {}, nullptr);
        ASSERT_EQ(kind(watch.look()), Kind::Whole);
        file.write(next);
        EXPECT_FALSE(watch.look()) << "it may be half written";
        const auto news = watch.look();
        ASSERT_EQ(kind(news), Kind::Whole);
        EXPECT_EQ(values(news).front(), 7.0);
        file.append("9,8\n");
        EXPECT_EQ(values(watch.look()), std::vector<double>{8});
    }
}

TEST(CsvFileWatch, AFileThatStartsOverWithoutRowsIsWaitedFor)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 3));
    CsvFileWatch watch(file.path(), {}, nullptr);
    ASSERT_EQ(kind(watch.look()), Kind::Whole);
    file.write("");
    EXPECT_FALSE(watch.look());
    EXPECT_FALSE(watch.look());
    file.append("t,v\n");
    EXPECT_FALSE(watch.look());
    file.append("0,5\n");
    EXPECT_EQ(values(watch.look()), std::vector<double>{5});
}

TEST(CsvFileWatch, WritingItAgainWithMoreRowsIsNoStartOver)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 3000));
    CsvFileWatch watch(file.path(), {}, nullptr);
    ASSERT_EQ(kind(watch.look()), Kind::Whole);
    // Half of it when looked at, as while a program saves it.
    file.write("t,v\n" + rows(0, 100));
    EXPECT_FALSE(watch.look());
    file.write("t,v\n" + rows(0, 3002));
    const auto news = watch.look();
    ASSERT_EQ(kind(news), Kind::Rows);
    EXPECT_EQ(values(news), (std::vector<double>{30000, 30010}));
}

TEST(CsvFileWatch, AChangeInTheMiddleIsSeenAndATouchIsNone)
{
    LogFile     file;
    std::string text = "t,v\n" + rows(0, 3000);
    file.write(text);
    CsvFileWatch watch(file.path(), {}, nullptr);
    ASSERT_EQ(kind(watch.look()), Kind::Whole);
    file.touch();
    EXPECT_FALSE(watch.look());
    EXPECT_FALSE(watch.look());
    const size_t at = text.find("\n1500,") + 6;
    text[at]        = '9';   // far from both ends, and as long as before
    file.write(text);
    EXPECT_FALSE(watch.look());
    const auto news = watch.look();
    ASSERT_EQ(kind(news), Kind::Whole);
    EXPECT_EQ(values(news)[1500], 95000.0);
}

TEST(CsvFileWatch, AFileThatGoesAwayIsWaitedFor)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 3));
    CsvFileWatch watch(file.path(), {}, nullptr);
    ASSERT_EQ(kind(watch.look()), Kind::Whole);
    // Gone for a moment, as a log that is rotated: nothing to say.
    file.remove();
    EXPECT_FALSE(watch.look());
    file.write("t,v\n" + rows(0, 3));
    EXPECT_FALSE(watch.look());
    file.remove();
    std::optional<CsvNews> news;
    for (int i = 0; i < 5; ++i)
    {
        EXPECT_FALSE(news);
        news = watch.look();
    }
    ASSERT_EQ(kind(news), Kind::Trouble);
    EXPECT_EQ(news->text, "The file is not there");
    EXPECT_FALSE(watch.look()) << "said once";
    file.write("t,v\n" + rows(0, 3));
    ASSERT_EQ(kind(watch.look()), Kind::Rows) << "says that it is back";
    file.append(rows(3, 4));
    EXPECT_EQ(values(watch.look()), std::vector<double>{30});
}

TEST(SharedFile, StaysTheSameFileWhenItIsRenamedAndDeleted)
{
    LogFile file;
    file.write("first");
    const std::filesystem::path rotated = file.path() + ".1";
    SharedFile                  open(file.path());
    ASSERT_TRUE(open.is_open());
    std::error_code ec;
    std::filesystem::rename(file.path(), rotated, ec);
    EXPECT_FALSE(ec) << ec.message();
    file.write("the next one");
    EXPECT_EQ(open.read(0, 100), "first");
    EXPECT_EQ(open.read(1, 3), "irs") << "also after its end was read";
    EXPECT_EQ(open.read(5, 3), "");
    EXPECT_EQ(SharedFile(file.path()).read(4, 4), "next");
    EXPECT_TRUE(std::filesystem::remove(rotated, ec)) << ec.message();
    EXPECT_EQ(open.read(0, 100), "first");

    SharedFile missing(rotated.string());
    EXPECT_FALSE(missing.is_open());
    EXPECT_FALSE(missing.read(0, 1));
}

// A logger that rotates its files does not fail because one of them is plotted.  Windows
// renames no file that somebody has open without allowing it.
TEST(CsvFileWatch, OthersCanRenameAFileWhileItIsRead)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 3));
    const std::filesystem::path path    = file.path();
    const std::filesystem::path rotated = file.path() + ".1";
    std::atomic<bool>           stop{false};
    std::atomic<int>            looks{0};
    std::thread                 reader(
        [&]
        {
            while (!stop)
            {
                // The first look at a file reads it, watched or followed.
                CsvFileWatch(file.path(), std::nullopt).look();
                const auto news = CsvFileWatch(file.path(), {}, nullptr).look();
                if (look_at_file(file.path()).type == FileType::Text && news)
                    ++looks;
            }
        });
    const auto      end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    std::error_code ec;
    int             renames = 0;
    while (!ec && (renames < 1000 || looks < 100) && std::chrono::steady_clock::now() < end)
    {
        std::filesystem::rename(path, rotated, ec);
        if (!ec)
            std::filesystem::rename(rotated, path, ec);
        ++renames;
    }
    stop = true;
    reader.join();
    EXPECT_FALSE(ec) << ec.message() << " (rename " << renames << ")";
    EXPECT_GE(looks, 100);
}

TEST(CsvFileWatch, RowsThatChangeHowTheOthersReadGiveTheWholeFile)
{
    LogFile     file;
    std::string text = "date,v\n";
    for (int i = 0; i < 300; ++i)
        text += (i < 150 ? "03/04/2024," : "05/04/2024,") + std::to_string(i) + "\n";
    file.write(text);
    CsvFileWatch watch(file.path(), {}, nullptr);
    auto         news = watch.look();
    ASSERT_EQ(kind(news), Kind::Whole);
    EXPECT_TRUE(news->data->ambiguous_date(0));
    file.append("13/04/2024,7\n");
    news = watch.look();
    ASSERT_EQ(kind(news), Kind::Whole) << "the 13th settles that the day comes first";
    EXPECT_EQ(news->data->num_rows, 301u);
    EXPECT_EQ(news->data->date_order(0), CsvDateOrder::DayFirst);
}

TEST(CsvFileWatch, AWatchedFileSaysThatItGrewOrChanged)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 3));
    CsvFileWatch watch(file.path(), csv_file_stamp(file.path()));
    EXPECT_FALSE(watch.look());
    file.append(rows(3, 5));
    EXPECT_EQ(kind(watch.look()), Kind::Grew);
    file.append(rows(5, 6));
    EXPECT_FALSE(watch.look()) << "said once";
    file.write("t,v\n0,7\n");
    EXPECT_FALSE(watch.look()) << "it may be half written";
    EXPECT_EQ(kind(watch.look()), Kind::Changed);
    EXPECT_FALSE(watch.look());
}

// New rows are read from the end of text only.
TEST(CsvFileWatch, AnArrayFileWithMoreRowsHasChanged)
{
    LogFile                   file("run1.npy");
    const std::vector<double> values(600, 1.5);
    file.write(test::npy("'<f8'", "(300, 2)", test::bytes_of(values)));
    CsvFileWatch watch(file.path(), csv_file_stamp(file.path()));
    EXPECT_FALSE(watch.look());
    file.append(test::bytes_of(values));
    EXPECT_FALSE(watch.look()) << "it may be half written";
    EXPECT_EQ(kind(watch.look()), Kind::Changed);
}

TEST(CsvFileWatch, AWatchedFileWithOtherRowsHasChangedHoweverLongItIs)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 3));
    CsvFileWatch watch(file.path(), csv_file_stamp(file.path()));
    EXPECT_FALSE(watch.look());
    file.write("t,v\n" + rows(5, 50));
    EXPECT_FALSE(watch.look());
    EXPECT_EQ(kind(watch.look()), Kind::Changed);
}

TEST(CsvFileWatch, AWatchedFileMayHaveChangedBeforeTheFirstLook)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 3));
    const auto seen = csv_file_stamp(file.path());
    file.append(rows(3, 5));
    CsvFileWatch grew(file.path(), seen);
    EXPECT_EQ(kind(grew.look()), Kind::Grew);
    file.write("t,v\n");
    CsvFileWatch changed(file.path(), seen);
    EXPECT_FALSE(changed.look());
    EXPECT_EQ(kind(changed.look()), Kind::Changed);
    // Not known what it was: as it is now.
    CsvFileWatch unknown(file.path(), std::nullopt);
    EXPECT_FALSE(unknown.look());
    EXPECT_FALSE(unknown.look());
}

TEST(CsvFileWatch, AStreamThatEndsGivesItsLastRow)
{
    LogFile file;
    file.write("");
    const auto   stream = std::make_shared<TestStream>();
    CsvFileWatch watch(file.path(), {}, stream);
    EXPECT_FALSE(watch.look()) << "no rows yet";
    file.append("t,v\n" + rows(0, 3) + "3,3");
    EXPECT_EQ(values(watch.look()), (std::vector<double>{0, 10, 20}));
    file.append("0");
    EXPECT_FALSE(watch.look());
    stream->done = true;
    EXPECT_EQ(values(watch.look()), std::vector<double>{30});
    EXPECT_EQ(kind(watch.look()), Kind::Ended);
    EXPECT_FALSE(watch.look());
}

TEST(CsvFileWatch, AStreamWithoutARowSaysThatItEnded)
{
    LogFile file;
    file.write("");
    const auto   stream = std::make_shared<TestStream>();
    CsvFileWatch watch(file.path(), {}, stream);
    EXPECT_FALSE(watch.look());
    stream->done    = true;
    const auto news = watch.look();
    ASSERT_EQ(kind(news), Kind::Ended);
    EXPECT_EQ(news->text, "File is empty");
}

TEST(CsvFileWatch, AFileWithoutRowsIsReadOnceItIsWritten)
{
    LogFile file;
    file.write("t,v\n");
    CsvFileWatch           watch(file.path(), {}, nullptr);
    std::optional<CsvNews> news;
    for (int i = 0; i < 5; ++i)
    {
        EXPECT_FALSE(news);
        news = watch.look();
    }
    ASSERT_EQ(kind(news), Kind::Trouble);
    file.append(rows(0, 2));
    EXPECT_EQ(values(watch.look()), (std::vector<double>{0, 10}));
}

TEST(CsvFileWatch, RowsGoOnAfterAStreamMadeRoom)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 250));
    const auto stream = std::make_shared<TestStream>();
    stream->file      = &file;
    CsvFileWatch watch(file.path(), {}, stream);
    ASSERT_EQ(values(watch.look()).size(), 250u);
    int read = 250;
    for (int to : {300, 400, 401, 900, 903})
    {
        file.append(rows(read, to));
        for (; read < to;)
        {
            const auto news = watch.look();
            ASSERT_EQ(kind(news), Kind::Rows) << "row " << read;
            EXPECT_EQ(news->data->rows_before, static_cast<size_t>(read));
            for (double v : values(news))
                EXPECT_EQ(v, 10.0 * read++);
        }
        EXPECT_FALSE(watch.look());
    }
    EXPECT_LT(std::filesystem::file_size(file.path()), 2000u);
}

TEST(CsvWatch, NewsComesFromAnotherThread)
{
    LogFile followed;
    LogFile watched;
    followed.write("t,v\n" + rows(0, 3));
    watched.write("t,v\n" + rows(0, 3));
    std::atomic<int> wakes{0};
    CsvWatch         files([&] { ++wakes; }, std::chrono::milliseconds(5));
    const uint64_t   a = files.follow(followed.path(), {});
    const uint64_t   b = files.watch(watched.path(), csv_file_stamp(watched.path()));
    EXPECT_NE(a, b);
    EXPECT_EQ(files.file_count(), 2u);

    const auto wait = [&](size_t count)
    {
        std::vector<CsvNews> news;
        const auto           until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (news.size() < count && std::chrono::steady_clock::now() < until)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            for (auto& n : files.take())
                news.push_back(std::move(n));
        }
        return news;
    };
    auto news = wait(1);
    ASSERT_EQ(news.size(), 1u);
    EXPECT_EQ(news[0].id, a);
    EXPECT_EQ(news[0].kind, Kind::Whole);
    EXPECT_GE(wakes, 1);

    std::this_thread::sleep_for(std::chrono::milliseconds(50));   // it has looked at both
    followed.append(rows(3, 4));
    watched.append(rows(3, 4));
    news = wait(2);
    ASSERT_EQ(news.size(), 2u);
    std::ranges::sort(news, {}, &CsvNews::id);
    EXPECT_EQ(news[0].kind, Kind::Rows);
    EXPECT_EQ(news[1].kind, Kind::Grew);

    files.stop(a);
    files.stop(b);
    EXPECT_EQ(files.file_count(), 0u);
    followed.append(rows(4, 5));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    EXPECT_TRUE(files.take().empty());
}

// ─── Standard input ─────────────────────────────────────────────────────────

namespace
{

// An input that a test writes into.
struct Pipe
{
    std::size_t read(char* buffer, std::size_t size)
    {
        std::unique_lock lock(mutex);
        changed.wait(lock, [&] { return closed || !text.empty(); });
        const std::size_t n = std::min(size, text.size());
        text.copy(buffer, n);
        text.erase(0, n);
        taken += n;
        changed.notify_all();
        return n;
    }
    void write(const std::string& more)
    {
        const std::scoped_lock lock(mutex);
        text += more;
        changed.notify_all();
    }
    void close()
    {
        const std::scoped_lock lock(mutex);
        closed = true;
        changed.notify_all();
    }
    bool is_taken()
    {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(20), [&] { return text.empty(); });
    }

    std::mutex              mutex;
    std::condition_variable changed;
    std::string             text;
    std::size_t             taken  = 0;
    bool                    closed = false;
};

bool soon(const std::function<bool()>& done)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < until)
    {
        if (done())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

std::string contents(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}   // namespace

TEST(StdinSpool, IsAFileUntilItIsClosed)
{
    const auto  pipe = std::make_shared<Pipe>();
    std::string error;
    auto        spool =
        StdinSpool::start([pipe](char* b, std::size_t n) { return pipe->read(b, n); }, error);
    ASSERT_TRUE(spool) << error;
    const std::string path = spool->path();
    EXPECT_TRUE(is_stdin_file(path));
    EXPECT_FALSE(is_stdin_file("/data/stdin.csv"));
    pipe->write("t,v\r\n");
    pipe->write("0,1\r\n1,");
    EXPECT_TRUE(soon([&] { return contents(path) == "t,v\r\n0,1\r\n1,"; }));
    EXPECT_FALSE(spool->ended());
    pipe->write("2");
    pipe->close();
    EXPECT_TRUE(soon([&] { return spool->ended(); }));
    EXPECT_EQ(contents(path), "t,v\r\n0,1\r\n1,2");
    EXPECT_EQ(spool->cut_short(), "");
    spool.reset();
    EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(path).parent_path()));
}

// All of it arrives, however long it is, and the file stays short.
TEST(StdinSpool, ALongInputIsCutWhileItIsFollowed)
{
    const auto  pipe = std::make_shared<Pipe>();
    std::string error;
    const auto  spool = StdinSpool::start([pipe](char* b, std::size_t n)
                                         { return pipe->read(b, std::min<std::size_t>(n, 500)); },
                                         error,
                                         4000);
    ASSERT_TRUE(spool) << error;
    pipe->write("t,v\n" + rows(0, 5000));
    pipe->close();
    CsvFileWatch        watch(spool->path(), {}, spool);
    std::vector<double> got;
    std::uintmax_t      longest = 0;
    bool                over    = false;
    ASSERT_TRUE(soon(
        [&]
        {
            const auto news = watch.look();
            if (news && news->data)
                got.insert(got.end(), news->data->columns[1].begin(), news->data->columns[1].end());
            longest = std::max(longest, std::filesystem::file_size(spool->path()));
            over    = news && news->kind == Kind::Ended;
            return over;
        }));
    ASSERT_EQ(got.size(), 5000u);
    for (size_t i = 0; i < got.size(); ++i)
        ASSERT_EQ(got[i], 10.0 * static_cast<double>(i));
    EXPECT_LE(longest, 8500u);
}

TEST(StdinSpool, AnInputThatNobodyReadsDoesNotStandStill)
{
    const auto  pipe = std::make_shared<Pipe>();
    std::string error;
    const auto  spool = StdinSpool::start([pipe](char* b, std::size_t n)
                                         { return pipe->read(b, std::min<std::size_t>(n, 500)); },
                                         error,
                                         1000);
    ASSERT_TRUE(spool) << error;
    pipe->write("t,v\n" + rows(0, 1000));
    EXPECT_TRUE(soon([&] { return contents(spool->path()).size() >= 2000; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_FALSE(spool->ended()) << "it waits for the rows to be read";
    spool->set_followed(false);
    EXPECT_TRUE(pipe->is_taken());
    EXPECT_TRUE(spool->ended()) << "rows are missing now";
    EXPECT_EQ(spool->cut_short(), "It is long, and it was not followed");
    EXPECT_LE(contents(spool->path()).size(), 2500u);
}

// ─── The curves ─────────────────────────────────────────────────────────────

namespace
{

using What    = CsvFollowEvent::Kind;
using Samples = std::vector<std::pair<double, double>>;

Samples samples(const Series& s)
{
    Samples    out;
    const auto x = detail::stored_x(s);
    const auto y = detail::stored_y(s);
    for (size_t i = 0; i < x.size(); ++i)
        out.emplace_back(x[i] + s.x_offset(), y[i] + s.y_offset());
    return out;
}

// Equal, gaps too, but for the rounding of an offset.
void expect_same(const Samples& have, const Samples& want, const std::string& what)
{
    ASSERT_EQ(have.size(), want.size()) << what;
    const auto same = [](double a, double b)
    { return std::isnan(a) ? std::isnan(b) : std::abs(a - b) <= 1e-12 * std::abs(b) + 1e-300; };
    for (size_t i = 0; i < have.size(); ++i)
        ASSERT_TRUE(same(have[i].first, want[i].first) && same(have[i].second, want[i].second))
            << what << ", sample " << i << ": " << have[i].first << ", " << have[i].second
            << " and not " << want[i].first << ", " << want[i].second;
}

// Figures of files in a program that follows them.
struct Plots
{
    explicit Plots(size_t max_rows = 0)
        : follow(
              {.figures =
                   [this]
               {
                   std::vector<Figure*> out;
                   for (const auto& f : figures)
                       out.push_back(f.get());
                   return out;
               },
               .locate = [this](const Figure&, const std::string& source)
               { return std::filesystem::path(source).is_absolute() ? source : folder + source; },
               .listed = [this](const std::string& path) -> std::optional<CsvFollow::Host::Listed>
               { return listed.contains(path) ? std::optional(listed[path]) : std::nullopt; },
               .undo   = [this](const Figure&) { return &undo; },
               .before = [this] { ++changes; },
               .after  = [this] { ++changed; }},
              std::chrono::milliseconds(2))
    {
        if (max_rows > 0)
            follow.set_max_rows(max_rows);
        add_figure();
    }

    Figure& add_figure()
    {
        figures.push_back(std::make_unique<Figure>());
        figures.back()->subplot(1, 1, 1);
        return *figures.back();
    }
    Axes& axes(size_t figure = 0) { return *figures[figure]->axes().front(); }

    // The curve that a layout with this binding has.
    static void load(Series& series, Axes& ax, const std::string& uri, const std::string& path)
    {
        FileCsvBindingProvider files;
        files.set_file(std::string(csv_file_name(path)), path);
        const BindingResult read =
            BindingResolver(nullptr, &files).resolve(uri, series, 0, 0, {}, &ax);
        ASSERT_EQ(read.status, BindingStatus::Bound) << read.message;
        series.set_data_binding(uri);
    }
    LineSeries& plot(Axes& ax, const std::string& uri, const std::string& path)
    {
        LineSeries& line = ax.line();
        load(line, ax, uri, path);
        ax.auto_fit();
        return line;
    }
    LineSeries& plot(const LogFile& file, const std::string& column = "v")
    {
        return plot(axes(), "csv://" + file.path() + "?x=t#" + column, file.path());
    }

    // Until `done`, or for a while when it never is.
    bool settle(const std::function<bool()>& done)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < until)
        {
            for (auto& e : follow.update())
                events.push_back(std::move(e));
            if (done())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
    bool wait_for(What kind)
    {
        return settle(
            [&]
            { return std::ranges::any_of(events, [&](const auto& e) { return e.kind == kind; }); });
    }
    bool wait_for_points(const Series& s, size_t count)
    {
        return settle([&] { return detail::stored_x(s).size() == count; });
    }
    size_t count(What kind) const
    {
        return static_cast<size_t>(
            std::ranges::count_if(events, [&](const auto& e) { return e.kind == kind; }));
    }
    // Long enough for the file to be looked at several times.
    void a_while()
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(60);
        settle([&] { return std::chrono::steady_clock::now() > until; });
    }

    std::string                                    folder;
    std::vector<std::unique_ptr<Figure>>           figures;
    UndoManager                                    undo;
    std::map<std::string, CsvFollow::Host::Listed> listed;
    std::vector<CsvFollowEvent>                    events;
    int                                            changes = 0;
    int                                            changed = 0;
    CsvFollow                                      follow;
};

}   // namespace

// However a curve was made, it gets the samples that it has when the file is opened
// at the end.
TEST(CsvFollow, CurvesAreThoseOfTheFileOpenedLater)
{
    struct Case
    {
        std::string                     binding;
        std::string                     header;
        std::function<std::string(int)> row;
        std::function<void(Axes&)>      axes = {};
    };
    const auto number = [](int i) { return std::format("{},{}\n", 0.1 * i, 0.3 * i - 7.7); };
    const auto date   = [](int i)
    { return std::format("2024-03-10 09:{:02}:{:02}.25,{}\n", i / 60, i % 60, 0.1 * i); };
    const std::vector<Case> cases{
        {"?x=t#v", "t,v\n", number},
        {"#v", "t,v\n", number},
        {"?x=t#v", "t,v\n", [](int i) { return std::format("{},{}\n", (i * 7) % 100, i); }},
        {"?x=t#v", "t,v\n", date, [](Axes& a) { a.xaxis_datetime(true); }},
        {"?x=t#v", "t,v\n", date, [](Axes& a) { a.xaxis_time_origin(1710000000.0); }},
        // Milliseconds of the Unix time on an axis of dates.
        {"?x=t#v",
         "t,v\n",
         [](int i) { return std::format("{},{}\n", 1.71e12 + 40.0 * i, i); },
         [](Axes& a) { a.xaxis_datetime(true); }},
        // A clock that was set only later: the first x says that these are no dates.
        {"?x=t#v",
         "t,v\n",
         [](int i) { return std::format("{},{}\n", i < 60 ? i : 1.71e9 + i, i); },
         [](Axes& a) { a.xaxis_datetime(true); }},
        {"?xformula=sec%20%2B%20ms%20%2F%201e3#v",
         "sec,ms,v\n",
         [](int i) { return std::format("{},{},{}\n", i / 10, i % 10 * 100, i); }},
        {"?x=t&read=separator%3Asemicolon%3Bdecimal%3Acomma#v",
         "t;v\n",
         [](int i) { return std::format("{},5;{},25\r\n", i, i); }},
        {"?x=t#v",
         "t,v\n",
         [](int i) { return i % 7 == 0 ? std::format("{},\n", i) : std::format("{},{}\n", i, i); }},
        // More and more words: a text column in the end.
        {"?x=t#v",
         "t,v\n",
         [](int i) { return i < 50 ? std::format("{},{}\n", i, i) : std::format("{},off\n", i); }},
        {"?x=t&steps=Scale%3A2.5%3BOffset%3A-1#v", "t,v\n", number},
        {"?x=t&steps=FFT%3A10%3Adb%3Ahann#v", "t,v\n", number},
    };
    int n = 0;
    for (const Case& c : cases)
    {
        const std::string what = "case " + std::to_string(n++) + ": " + c.binding;
        LogFile           file;
        std::string       text = c.header;
        for (int i = 0; i < 40; ++i)
            text += c.row(i);
        file.write(text);
        Plots      app;
        const auto uri = "csv://" + file.path() + c.binding;
        if (c.axes)
            c.axes(app.axes());
        LineSeries& line = app.plot(app.axes(), uri, file.path());
        app.follow.follow(file.path());
        ASSERT_TRUE(app.wait_for(What::Rows)) << what;
        for (int i = 40; i < 100;)
        {
            std::string more;
            for (int k = 0; k < 13 && i < 100; ++k)
                more += c.row(i++);
            app.events.clear();
            file.append(more);
            ASSERT_TRUE(app.wait_for(What::Rows)) << what;
        }
        Figure later;
        Axes&  ax = later.subplot(1, 1, 1);
        if (c.axes)
            c.axes(ax);
        LineSeries& want = ax.line();
        Plots::load(want, ax, uri, file.path());
        expect_same(samples(line), samples(want), what);
        EXPECT_EQ(app.count(What::Reloaded), 0u) << what;
        EXPECT_EQ(app.undo.undo_count(), 0u) << what << ": new rows are no undo steps";
        EXPECT_EQ(app.changes, app.changed) << what;
        EXPECT_GT(app.changes, 0) << what;
    }
}

TEST(CsvFollow, EveryCurveOfTheFileGrows)
{
    LogFile file;
    LogFile other("run2.csv");
    file.write("t,a,b\n0,1,2\n1,3,4\n");
    other.write("t,a,b\n0,1,2\n1,3,4\n");
    Plots             app;
    const std::string uri  = "csv://" + file.path() + "?x=t#";
    LineSeries&       a    = app.plot(app.axes(), uri + "a", file.path());
    LineSeries&       twin = app.plot(app.axes().twinx(), uri + "b", file.path());
    app.add_figure();
    LineSeries& second = app.plot(app.axes(1), uri + "b", file.path());
    LineSeries& static_one =
        app.plot(app.axes(1), "csv://" + other.path() + "?x=t#b", other.path());
    app.follow.follow(file.path());
    EXPECT_TRUE(app.follow.follows(file.path()));
    file.append("2,5,6\n");
    other.append("2,5,6\n");
    ASSERT_TRUE(app.wait_for_points(a, 3));
    EXPECT_EQ(samples(a), (Samples{{0, 1}, {1, 3}, {2, 5}}));
    EXPECT_EQ(samples(twin), (Samples{{0, 2}, {1, 4}, {2, 6}}));
    EXPECT_EQ(samples(second), samples(twin));
    EXPECT_EQ(samples(static_one).size(), 2u) << "of a file that is not followed";
    // One that is plotted later, from what the file had at first.
    LineSeries& late = app.axes(1).line(std::vector<double>{0, 1}, std::vector<double>{1, 3});
    late.set_data_binding(uri + "a");
    ASSERT_TRUE(app.wait_for_points(late, 3));
    EXPECT_EQ(samples(late), samples(a));
    app.follow.unfollow(file.path());
    file.append("3,7,8\n");
    app.a_while();
    EXPECT_EQ(samples(a).size(), 3u);
}

namespace
{

using Names = std::vector<std::string>;

// The states of a strip, sample by sample.
Names states_of(const StateSeries& s)
{
    Names out;
    for (size_t i = 0; i < s.point_count(); ++i)
        out.push_back(s.name_at(i));
    return out;
}

// Rows with state "s<i / step>".
std::string state_rows(int from, int to, int step)
{
    std::string out;
    for (int i = from; i < to; ++i)
        out += std::format("{},s{}\n", i, i / step);
    return out;
}

// A strip of the column `column` of a followed file.
StateSeries& plot_states(Plots& app, const LogFile& file, const std::string& column = "state")
{
    StateSeries& strip = app.axes().states();
    Plots::load(strip, app.axes(), "csv://" + file.path() + "?x=t#" + column, file.path());
    app.axes().auto_fit();
    return strip;
}

}   // namespace

TEST(CsvFollow, AStripOfStatesGrows)
{
    LogFile file;
    file.write("t,state,mode\n0,IDLE,3\n1,RUN,3\n2,RUN,4\n");
    Plots        app;
    StateSeries& words = plot_states(app, file);
    StateSeries& modes = plot_states(app, file, "mode");
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append("3,FAULT,4\n4,,7\n5,IDLE,");
    const auto points = [&](size_t n)
    { return app.settle([&] { return words.point_count() == n && modes.point_count() == n; }); };
    ASSERT_TRUE(points(5));
    file.append("3\n");
    ASSERT_TRUE(points(6));
    EXPECT_EQ(states_of(words), (Names{"IDLE", "RUN", "RUN", "FAULT", "", "IDLE"}));
    EXPECT_EQ(words.state_names(), (Names{"IDLE", "RUN", "FAULT"}));
    EXPECT_EQ(states_of(modes), (Names{"3", "3", "4", "4", "7", "3"}));
    EXPECT_EQ(words.x_at(5) + words.x_offset(), 5.0);
    EXPECT_EQ(words.runs().size(), 4u);
    // Its own samples stay where they are: nothing is given to it again.
    const auto position = [&] { return detail::StoredSamples::position(words); };
    const auto before   = position();
    file.append("6,RUN,3\n");
    ASSERT_TRUE(points(7));
    EXPECT_EQ(position().edition, before.edition);
    EXPECT_EQ(words.name_at(6), "RUN");
    EXPECT_EQ(app.count(What::Reloaded), 0u);
    EXPECT_EQ(app.undo.undo_count(), 0u);
    ASSERT_TRUE(app.axes().has_presented_buffer()) << "the view goes on with strips, too";
    EXPECT_EQ(app.axes().presented_buffer_head(), 6.0);
}

// Rows come with the times of the file, whatever the shift that lines it up.
TEST(CsvFollow, WhatWasShiftedInTimeGrowsThere)
{
    LogFile file;
    file.write("t,v,state\n0,10,OK\n1,11,OK\n2,12,FAU");
    Plots        app;
    LineSeries&  line  = app.plot(file);
    StateSeries& strip = plot_states(app, file);
    line.time_shift(100.0);
    strip.time_shift(100.0);
    app.axes().auto_fit();
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append("LT\n3,13,OK\n4,14,OK\n");
    ASSERT_TRUE(app.settle([&] { return line.point_count() == 5 && strip.point_count() == 5; }));
    for (size_t i = 0; i < 5; ++i)
    {
        EXPECT_DOUBLE_EQ(line.x_offset() + line.x_at(i), 100.0 + static_cast<double>(i));
        EXPECT_DOUBLE_EQ(strip.x_offset() + strip.x_at(i), 100.0 + static_cast<double>(i));
    }
    EXPECT_EQ(states_of(strip), (Names{"OK", "OK", "FAULT", "OK", "OK"}));
    EXPECT_EQ(line.time_shift(), 100.0);
    EXPECT_EQ(strip.time_shift(), 100.0);
    EXPECT_EQ(app.axes().presented_buffer_head(), 104.0);
    EXPECT_EQ(app.count(What::Reloaded), 0u);
}

TEST(CsvFollow, AStripThatEndsInHalfAWordIsCompleted)
{
    LogFile file;
    file.write("t,state\n0,OK\n1,OK\n2,FAU");
    Plots        app;
    StateSeries& strip = plot_states(app, file);
    ASSERT_EQ(strip.state_names(), (Names{"OK", "FAU"}));
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append("LT\n3,OK\n");
    ASSERT_TRUE(app.settle([&] { return strip.point_count() == 4; }));
    EXPECT_EQ(states_of(strip), (Names{"OK", "OK", "FAULT", "OK"}));
    EXPECT_EQ(strip.state_names(), (Names{"OK", "FAULT"})) << "FAU never was one";
}

TEST(CsvFollow, AStripKeepsTheNewestRows)
{
    LogFile file;
    file.write("t,state\n" + state_rows(0, 100, 50));
    Plots        app(100);
    StateSeries& strip = plot_states(app, file);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append(state_rows(100, 160, 50));
    ASSERT_TRUE(app.wait_for(What::Trimmed));
    ASSERT_EQ(strip.point_count(), 100u);
    EXPECT_EQ(strip.x_at(0) + strip.x_offset(), 60.0);
    EXPECT_EQ(strip.name_at(0), "s1");
    EXPECT_EQ(strip.name_at(99), "s3");
}

// Too many to tell their colours apart: what is there stays, and that is said.
TEST(CsvFollow, AStripWithTooManyStatesStays)
{
    LogFile file;
    file.write("t,state\n" + state_rows(0, 300, 5));   // 60 of them
    Plots        app;
    StateSeries& strip = plot_states(app, file);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append(state_rows(300, 400, 5));
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    const auto& said = *std::ranges::find(app.events, What::Reloaded, &CsvFollowEvent::kind);
    EXPECT_EQ(said.kept, 1u);
    EXPECT_NE(said.text.find("more than 64 different texts"), std::string::npos) << said.text;
    EXPECT_EQ(strip.point_count(), 300u);
}

TEST(CsvFollow, ARowThatWasHalfWrittenWhenPlottedIsCompleted)
{
    LogFile file;
    file.write("t,v\n0,10\n1,20\n2,3");
    Plots       app;
    LineSeries& line = app.plot(file);
    ASSERT_EQ(samples(line).back(), (std::pair<double, double>{2, 3}));
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    EXPECT_EQ(samples(line).size(), 3u);
    file.append("0\n3,40\n");
    ASSERT_TRUE(app.wait_for_points(line, 4));
    EXPECT_EQ(samples(line), (Samples{{0, 10}, {1, 20}, {2, 30}, {3, 40}}));
    EXPECT_EQ(app.count(What::Reloaded), 0u);
}

// The Column Picker reads the file itself, maybe after the last look at it.
TEST(CsvFollow, ACurveWithNewerRowsGoesOnAfterThem)
{
    for (const std::string steps : {"", "&steps=Scale%3A2"})
    {
        LogFile file;
        file.write("t,v\n0,1\n1,2\n");
        Plots             app;
        const std::string uri = "csv://" + file.path() + "?x=t" + steps + "#v";
        app.plot(app.axes(), uri, file.path());
        app.follow.follow(file.path());
        ASSERT_TRUE(app.wait_for(What::Rows));
        file.append("2,3\n3,4\n4,5\n");
        LineSeries& newer = app.plot(app.axes(), uri, file.path());
        ASSERT_EQ(newer.point_count(), 5u);
        app.a_while();
        EXPECT_EQ(newer.point_count(), 5u);
        file.append("5,6\n");
        EXPECT_TRUE(app.wait_for_points(newer, 6)) << steps;
        EXPECT_EQ(app.undo.undo_count(), 0u);
    }

    LogFile file;
    file.write("t,v\n1,2\n0,1\n2,7\n");
    Plots app;
    app.plot(file);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    LineSeries& sorted = app.plot(file);
    sorted.set_x(std::vector<double>{0, 1, 2, 4, 5}).set_y(std::vector<double>{1, 2, 7, 4, 3});
    app.a_while();   // it has the two rows that are not in the file yet
    file.append("5,3\n4,4\n3,5\n");
    EXPECT_TRUE(app.wait_for_points(sorted, 6));
    EXPECT_EQ(samples(sorted), (Samples{{0, 1}, {1, 2}, {2, 7}, {3, 5}, {4, 4}, {5, 3}}));
}

TEST(CsvFollow, RowsSortedByXStaySorted)
{
    LogFile file;
    file.write("t,v\n3,30\n1,10\n2,20\n");
    Plots       app;
    LineSeries& line = app.plot(file);
    const auto  data = csv_sorted_by(parse_csv(file.path()), 0);
    line.set_x(data.columns[0]).set_y(data.columns[1]);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append("4,40\n");
    ASSERT_TRUE(app.wait_for_points(line, 4));
    file.append("6,60\n5,50\n0,0\n");
    ASSERT_TRUE(app.wait_for_points(line, 7));
    EXPECT_EQ(samples(line),
              (Samples{{0, 0}, {1, 10}, {2, 20}, {3, 30}, {4, 40}, {5, 50}, {6, 60}}));
    EXPECT_EQ(app.count(What::Reloaded), 0u);
    file.write("t,v\n8,1\n7,2\n");
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    EXPECT_EQ(samples(line), (Samples{{7, 2}, {8, 1}}));
}

// Undo puts back the samples from before an edit, without the rows that came since.
TEST(CsvFollow, RowsAreNotLostByUndo)
{
    LogFile file;
    file.write("t,v\n0,10\n1,20\n");
    Plots       app;
    LineSeries& line = app.plot(file);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    // A point edited by hand.
    edit_structure(&app.undo,
                   *app.figures[0],
                   "Edit point",
                   [&](StructureChange& told)
                   {
                       keep_samples(line);
                       line.set_y(std::vector<double>{10, 25});
                       told.resampled.push_back(&line);
                   });
    ASSERT_EQ(app.undo.undo_count(), 1u);
    file.append("2,30\n");
    ASSERT_TRUE(app.wait_for_points(line, 3));
    EXPECT_EQ(samples(line), (Samples{{0, 10}, {1, 25}, {2, 30}})) << "the edit stays";
    EXPECT_EQ(app.undo.undo_count(), 1u);
    ASSERT_TRUE(app.undo.undo());
    ASSERT_TRUE(app.wait_for_points(line, 3));
    EXPECT_EQ(samples(line), (Samples{{0, 10}, {1, 20}, {2, 30}}));
    ASSERT_TRUE(app.undo.redo());
    ASSERT_TRUE(app.wait_for_points(line, 3));
    EXPECT_EQ(samples(line), (Samples{{0, 10}, {1, 25}, {2, 30}}));
}

TEST(CsvFollow, AFileThatStartsOverIsOneUndoStep)
{
    LogFile file;
    file.write("t,v,w\n0,10,1\n1,20,1\n2,30,1\n");
    Plots       app;
    LineSeries& v = app.plot(file, "v");
    LineSeries& w = app.plot(file, "w");
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.write("t,v,w\n0,5,2\n");
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    const auto told = std::ranges::find(app.events, What::Reloaded, &CsvFollowEvent::kind);
    EXPECT_EQ(told->curves, 2u);
    EXPECT_EQ(told->kept, 0u);
    EXPECT_EQ(samples(v), (Samples{{0, 5}}));
    EXPECT_EQ(app.undo.undo_count(), 1u);
    file.append("1,6,3\n");
    ASSERT_TRUE(app.wait_for_points(w, 2));
    EXPECT_EQ(samples(w), (Samples{{0, 2}, {1, 3}}));
    EXPECT_EQ(app.undo.undo_count(), 1u);
    // The old curves come back, and get no rows of a file that they are not from.
    ASSERT_TRUE(app.undo.undo());
    app.a_while();
    EXPECT_EQ(samples(v), (Samples{{0, 10}, {1, 20}, {2, 30}}));
    file.append("2,7,4\n");
    app.a_while();
    EXPECT_EQ(samples(v), (Samples{{0, 10}, {1, 20}, {2, 30}}));
    ASSERT_TRUE(app.undo.redo());
    ASSERT_TRUE(app.wait_for_points(v, 3));
    EXPECT_EQ(samples(v), (Samples{{0, 5}, {1, 6}, {2, 7}}));
}

TEST(CsvFollow, CurvesOfNoFileAreNamedWhenItStartsOver)
{
    LogFile file;
    file.write("t,v\n0,10\n1,20\n");
    Plots       app;
    LineSeries& v = app.plot(file);
    app.axes().line().label("v * 2");
    app.add_figure();
    app.axes(1).line().label("elsewhere");
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.write("t,v\n0,5\n");
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    const auto told = std::ranges::find(app.events, What::Reloaded, &CsvFollowEvent::kind);
    EXPECT_EQ(told->not_updated, std::vector<std::string>{"v * 2"});
    // Said already.
    file.append("1,6\n");
    ASSERT_TRUE(app.wait_for_points(v, 2));
    EXPECT_EQ(app.count(What::Left), 0u);
}

// A curve that stands still beside one that grows looks as if it were up to date.
TEST(CsvFollow, CurvesOfNoFileAreNamedOnceWhenRowsCome)
{
    LogFile file;
    file.write("t,v\n0,10\n1,20\n");
    Plots       app;
    LineSeries& v = app.plot(file);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append("2,30\n");
    ASSERT_TRUE(app.wait_for_points(v, 3));
    EXPECT_EQ(app.count(What::Left), 0u);

    app.axes().line().label("lowpass(v, 1)");
    app.a_while();
    EXPECT_EQ(app.count(What::Left), 0u) << "it has all rows";
    file.append("3,40\n");
    ASSERT_TRUE(app.wait_for(What::Left));
    const auto told = std::ranges::find(app.events, What::Left, &CsvFollowEvent::kind);
    EXPECT_EQ(told->path, std::filesystem::path(file.path()).generic_string());
    EXPECT_EQ(told->not_updated, std::vector<std::string>{"lowpass(v, 1)"});
    file.append("4,50\n");
    ASSERT_TRUE(app.wait_for_points(v, 5));
    EXPECT_EQ(app.count(What::Left), 1u);

    app.axes().line().label("v - 1");
    file.append("5,60\n");
    ASSERT_TRUE(app.settle([&] { return app.count(What::Left) == 2; }));
    EXPECT_EQ(app.events.back().not_updated, std::vector<std::string>{"v - 1"});
}

// Copied, then the file started over, then pasted: it has the rows of the file before.
TEST(CsvFollow, ACurveWithOlderRowsIsNamed)
{
    LogFile file;
    file.write("t,v\n0,10\n1,20\n2,30\n3,40\n");
    Plots       app;
    LineSeries& v = app.plot(file);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.write("t,v\n0,5\n1,6\n2,7\n3,8\n");
    ASSERT_TRUE(app.wait_for(What::Reloaded));

    LineSeries& old = app.axes().line();
    old.set_x(std::vector<double>{0, 1, 2, 3}).set_y(std::vector<double>{10, 20, 30, 40});
    old.label("v (2)").set_data_binding(v.data_binding());
    file.append("4,9\n");
    ASSERT_TRUE(app.wait_for_points(v, 5));
    ASSERT_TRUE(app.wait_for(What::Left));
    EXPECT_EQ(app.events.back().not_updated, std::vector<std::string>{"v (2)"});
    EXPECT_EQ(samples(old), (Samples{{0, 10}, {1, 20}, {2, 30}, {3, 40}}));
    file.write("t,v\n0,1\n");
    ASSERT_TRUE(app.settle([&] { return app.count(What::Reloaded) == 2; }));
    const auto told = std::find_if(app.events.rbegin(),
                                   app.events.rend(),
                                   [](const auto& e) { return e.kind == What::Reloaded; });
    EXPECT_EQ(told->not_updated, std::vector<std::string>{"v (2)"});
}

// ─── Curves that are computed from those of a followed file ─────────────────

namespace
{

// @p of the value of each sample.
Samples mapped(const Series& s, const std::function<double(double)>& of)
{
    Samples out = samples(s);
    for (auto& [x, y] : out)
        y = of(y);
    return out;
}

// The rows @p from to @p to (not included), whose v is twice their t.
std::string doubled_rows(int from, int to)
{
    std::string out;
    for (int i = from; i < to; ++i)
        out += std::to_string(i) + "," + std::to_string(2 * i) + "\n";
    return out;
}

}   // namespace

TEST(CsvFollowComputed, AFormulaGrowsWithItsCurve)
{
    LogFile file;
    file.write("t,v\n0,10\n1,20\n");
    Plots       app;
    LineSeries& v = app.plot(file);
    v.label("v");
    Series& twice  = test::add_formula(*app.figures[0], app.undo, "y * 2 + 1", app.axes(), v);
    Series& change = test::add_formula(*app.figures[0], app.undo, "v - 10", app.axes(), v);
    change.label("change");
    Series& more = test::add_formula(*app.figures[0], app.undo, "change * 3", app.axes(), v);
    app.axes().auto_fit();
    const size_t steps = app.undo.undo_count();
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append("2,30\n");
    ASSERT_TRUE(app.wait_for_points(v, 3));
    EXPECT_EQ(samples(twice), (Samples{{0, 21}, {1, 41}, {2, 61}})) << "in the same frame";
    EXPECT_EQ(samples(change), (Samples{{0, 0}, {1, 10}, {2, 20}}));
    EXPECT_EQ(samples(more), (Samples{{0, 0}, {1, 30}, {2, 60}}));
    EXPECT_GE(app.axes().y_limits().max, 61.0);
    EXPECT_EQ(app.undo.undo_count(), steps) << "rows are no undo steps";
    EXPECT_EQ(app.count(What::Left), 0u);

    file.write("t,v\n0,5\n");
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    const auto told = std::ranges::find(app.events, What::Reloaded, &CsvFollowEvent::kind);
    EXPECT_EQ(told->not_updated, std::vector<std::string>{});
    EXPECT_EQ(samples(twice), (Samples{{0, 11}}));
    EXPECT_EQ(samples(more), (Samples{{0, -15}}));
    EXPECT_EQ(app.undo.undo_count(), steps + 1);
    ASSERT_TRUE(app.undo.undo());
    EXPECT_EQ(samples(twice), (Samples{{0, 21}, {1, 41}, {2, 61}}));
}

TEST(CsvFollowComputed, AResultOfItsOwnPlotGoesOnShowingAll)
{
    LogFile file;
    file.write("t,v\n0,10\n1,20\n");
    Plots       app;
    LineSeries& v     = app.plot(file);
    Series&     twice = test::add_formula(*app.figures[0],
                                      app.undo,
                                      "y * 2",
                                      app.axes(),
                                      v,
                                      SeriesTransformMode::NewSubplot);
    Axes&       apart = *app.figures[0]->axes()[1];
    apart.auto_fit();
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append("2,30\n9,90\n");
    ASSERT_TRUE(app.wait_for_points(v, 4));
    app.a_while();
    EXPECT_EQ(samples(twice), mapped(v, [](double y) { return 2 * y; }));
    EXPECT_GE(apart.x_limits().max, 9.0);
    EXPECT_GE(apart.y_limits().max, 180.0);
}

// As many rows as are worked out on another thread.
TEST(CsvFollowComputed, AFormulaOfManyRowsGetsThemToo)
{
    constexpr int MANY = 120'000;
    LogFile       file;
    file.write("t,v\n" + doubled_rows(0, MANY));
    Plots       app;
    LineSeries& v     = app.plot(file);
    Series&     twice = test::add_formula(*app.figures[0], app.undo, "y * 2", app.axes(), v);
    twice.label("twice");
    Series& more = test::add_formula(*app.figures[0], app.undo, "twice + 1", app.axes(), twice);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    for (int i = 0; i < 5; ++i)
    {
        file.append(doubled_rows(MANY + 10 * i, MANY + 10 * (i + 1)));
        app.a_while();
    }
    ASSERT_TRUE(app.wait_for_points(more, MANY + 50));
    expect_same(samples(twice), mapped(v, [](double y) { return 2 * y; }), "twice");
    expect_same(samples(more), mapped(v, [](double y) { return 2 * y + 1; }), "more");
    EXPECT_EQ(app.count(What::Left), 0u);

    file.write("t,v\n" + doubled_rows(3, MANY));
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    EXPECT_EQ(app.events.back().not_updated, std::vector<std::string>{});
    ASSERT_TRUE(app.wait_for_points(more, MANY - 3));
    expect_same(samples(more), mapped(v, [](double y) { return 2 * y + 1; }), "started over");
}

// As when a program that writes to the app ends.
TEST(CsvFollowComputed, AFormulaGetsTheLastRowsAfterFollowingEnded)
{
    constexpr int MANY = 120'000;
    LogFile       file;
    file.write("t,v\n" + doubled_rows(0, MANY));
    Plots       app;
    LineSeries& v     = app.plot(file);
    Series&     twice = test::add_formula(*app.figures[0], app.undo, "y * 2", app.axes(), v);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append(doubled_rows(MANY, MANY + 1));
    ASSERT_TRUE(app.wait_for_points(v, MANY + 1));
    app.follow.unfollow(file.path());
    ASSERT_TRUE(app.wait_for_points(twice, MANY + 1));
}

TEST(CsvFollowComputed, AResultThatChangesWhileItIsComputedIsLeftAlone)
{
    constexpr int MANY = 120'000;
    LogFile       file;
    file.write("t,v\n" + doubled_rows(0, MANY));
    Plots       app;
    LineSeries& v     = app.plot(file);
    Series&     twice = test::add_formula(*app.figures[0], app.undo, "y * 2", app.axes(), v);
    Series&     gone  = test::add_formula(*app.figures[0], app.undo, "y * 3", app.axes(), v);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append(doubled_rows(MANY, MANY + 1));
    // The frame in which the curve gets the row begins to work out the others.
    ASSERT_TRUE(app.wait_for_points(v, MANY + 1));
    dynamic_cast<LineSeries&>(twice).set_x(std::vector<double>{1}).set_y(std::vector<double>{7});
    twice.set_computed_from({});
    auto& list = app.axes().series_mut();
    std::erase_if(list, [&](const auto& s) { return s.get() == &gone; });
    app.a_while();
    app.a_while();
    EXPECT_EQ(samples(twice), (Samples{{1, 7}}));
    file.append(doubled_rows(MANY + 1, MANY + 2));
    ASSERT_TRUE(app.wait_for(What::Left));
    EXPECT_EQ(app.events.back().not_updated, std::vector<std::string>{twice.label()});
    EXPECT_EQ(samples(twice), (Samples{{1, 7}}));
}

TEST(CsvFollowComputed, OldRowsGoFromAFormulaToo)
{
    LogFile file;
    file.write("t,v\n" + doubled_rows(0, 90));
    Plots       app(100);
    LineSeries& v     = app.plot(file);
    Series&     twice = test::add_formula(*app.figures[0], app.undo, "y * 2", app.axes(), v);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append(doubled_rows(90, 200));
    ASSERT_TRUE(app.wait_for(What::Trimmed));
    app.a_while();
    EXPECT_LE(samples(v).size(), 110u);
    EXPECT_EQ(samples(twice), mapped(v, [](double y) { return 2 * y; }));
}

TEST(CsvFollowComputed, AResultInAnotherFigureIsOfTheSameStep)
{
    LogFile file;
    file.write("t,v\n0,10\n1,20\n");
    Plots       app;
    LineSeries& v     = app.plot(file);
    Series&     twice = test::add_formula(*app.figures[0], app.undo, "y * 2", app.axes(), v);
    app.add_figure();
    LineSeries& there = app.axes(1).line();
    there.set_computed_from(
        computed_from_in(twice.computed_from(), *app.figures[0], *app.figures[1]));
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append("2,30\n");
    ASSERT_TRUE(app.wait_for_points(v, 3));
    EXPECT_EQ(samples(there), (Samples{{0, 20}, {1, 40}, {2, 60}}));
    const size_t steps = app.undo.undo_count();
    file.write("t,v\n0,5\n");
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    EXPECT_EQ(samples(there), (Samples{{0, 10}}));
    EXPECT_EQ(app.undo.undo_count(), steps + 1);
    ASSERT_TRUE(app.undo.undo());
    EXPECT_EQ(samples(there), (Samples{{0, 20}, {1, 40}, {2, 60}}));
}

// A layout can name its file with a folder, from where the layout is.
TEST(CsvFollow, AFileNamedWithAFolderStartsOver)
{
    LogFile file;
    file.write("t,v\n0,10\n1,20\n");
    const std::filesystem::path path(file.path());
    const std::string           in = path.parent_path().filename().string();
    Plots                       app;
    app.folder             = path.parent_path().parent_path().generic_string() + "/";
    const std::string name = in + "/" + path.filename().string();
    LineSeries&       v    = app.axes().line();
    app.load(v, app.axes(), "csv://" + file.path() + "?x=t#v", file.path());
    v.set_data_binding("csv://" + name + "?x=t#v");
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.write("t,v\n0,5\n");
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    EXPECT_EQ(std::ranges::find(app.events, What::Reloaded, &CsvFollowEvent::kind)->curves, 1u);
    EXPECT_EQ(samples(v), (Samples{{0, 5}}));
    EXPECT_EQ(v.data_binding(), "csv://" + name + "?x=t#v");
}

// A simulation that is run again writes the same rows again.
TEST(CsvFollow, ARunThatStartsAgainWithTheSameValuesIsShownFromItsStart)
{
    LogFile file;
    file.write("t,v\n0,10\n1,20\n2,30\n");
    Plots       app;
    LineSeries& v = app.plot(file);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.write("t,v\n0,10\n");
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    EXPECT_EQ(samples(v), (Samples{{0, 10}}));
    EXPECT_EQ(app.undo.undo_count(), 1u);
    file.append("1,20\n");
    ASSERT_TRUE(app.wait_for_points(v, 2));
}

TEST(CsvFollow, WhatIsComputedFromAFileThatStartsOverIsComputedAgain)
{
    LogFile file;
    file.write("t,v\n0,10\n1,20\n2,30\n");
    Plots app;
    app.listed[file.path()] = {.options = {}, .rows = 3};
    LineSeries& twice =
        app.plot(app.axes(), "csv://" + file.path() + "?x=t&steps=Scale%3A2#v", file.path());
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.write("t,v\n0,5\n");
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    EXPECT_EQ(samples(twice), (Samples{{0, 10}}));
}

// The next run of a test has the same times.
TEST(CsvFollow, OtherValuesAtTheSameTimesAreAnotherFile)
{
    LogFile file;
    file.write("t,v\n0,10\n1,20\n2,30\n3,40\n");
    Plots       app;
    LineSeries& v = app.plot(file);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.write("t,v\n0,10\n1,21\n2,30\n3,40\n4,50\n");
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    EXPECT_EQ(samples(v), (Samples{{0, 10}, {1, 21}, {2, 30}, {3, 40}, {4, 50}}));
}

// What the user or a program made of a curve is not taken for the file's.
TEST(CsvFollow, ACurveWithOtherSamplesThanTheFileStays)
{
    LogFile file;
    file.write("t,v,w\n0,10,1\n1,20,2\n2,30,3\n");
    Plots       app;
    LineSeries& v = app.plot(file, "v");
    LineSeries& w = app.plot(file, "w");
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    v.set_y(std::vector<double>{-1, -2, -3});
    file.append("3,40,4\n");
    ASSERT_TRUE(app.wait_for_points(w, 4));
    EXPECT_EQ(samples(v), (Samples{{0, -1}, {1, -2}, {2, -3}}));

    file.write("t,v,w\n0,11,5\n");
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    EXPECT_EQ(samples(w), (Samples{{0, 5}}));
    EXPECT_EQ(samples(v), (Samples{{0, -1}, {1, -2}, {2, -3}}));
}

TEST(CsvFollow, ACurveOfAColumnThatIsGoneStays)
{
    LogFile file;
    file.write("t,v,w\n0,10,1\n1,20,1\n");
    Plots       app;
    LineSeries& v = app.plot(file, "v");
    LineSeries& w = app.plot(file, "w");
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.write("t,v\n0,5\n");
    ASSERT_TRUE(app.wait_for(What::Reloaded));
    const auto told = std::ranges::find(app.events, What::Reloaded, &CsvFollowEvent::kind);
    EXPECT_EQ(told->curves, 1u);
    EXPECT_EQ(told->kept, 1u);
    EXPECT_NE(told->text.find("no column 'w'"), std::string::npos) << told->text;
    EXPECT_EQ(samples(v).size(), 1u);
    EXPECT_EQ(samples(w).size(), 2u);
}

TEST(CsvFollow, OldRowsGoWhenThereAreTooMany)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 100));
    Plots       app(1000);
    LineSeries& line   = app.plot(file);
    LineSeries& by_row = app.plot(app.axes(), "csv://" + file.path() + "#v", file.path());
    LineSeries& doubled =
        app.plot(app.axes(), "csv://" + file.path() + "?x=t&steps=Scale%3A2#v", file.path());
    app.follow.follow(file.path());
    for (int i = 100; i < 5000; i += 100)
    {
        file.append(rows(i, i + 100));
        ASSERT_TRUE(app.settle([&] { return samples(line).back().first == i + 99; })) << i;
    }
    ASSERT_TRUE(app.settle([&] { return samples(doubled).back().first == 4999; }));
    const Samples have = samples(line);
    EXPECT_GE(have.size(), 1000u);
    EXPECT_LE(have.size(), 1100u);
    for (size_t i = 0; i < have.size(); ++i)
    {
        const double t = 5000.0 - static_cast<double>(have.size() - i);
        ASSERT_EQ(have[i], (std::pair{t, 10 * t}));
    }
    EXPECT_EQ(samples(by_row), have) << "rows are counted from the start of the file";
    EXPECT_EQ(samples(doubled).size(), have.size());
    EXPECT_EQ(app.count(What::Trimmed), 1u) << "said once";
    // A curve of the rows that are left.
    const auto& all = *app.events.back().data;
    EXPECT_EQ(all.num_rows, have.size());
    LineSeries* late = plot_csv_column(app.axes(), all, file.path(), CSV_ROW_INDEX, 1);
    ASSERT_NE(late, nullptr);
    EXPECT_EQ(samples(*late), have);
    file.append(rows(5000, 5001));
    ASSERT_TRUE(app.wait_for_points(*late, have.size() + 1));
    EXPECT_EQ(samples(*late), samples(line));
}

TEST(CsvFollow, ALargeFileKeepsTheRowsItHad)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 300));
    Plots       app(100);
    LineSeries& line = app.plot(file);
    app.follow.follow(file.path());
    file.append(rows(300, 310));
    ASSERT_TRUE(app.wait_for_points(line, 310));
    EXPECT_EQ(app.count(What::Trimmed), 0u);
}

TEST(CsvFollow, AFileThatIsNotFollowedIsOnlyWatched)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 3));
    Plots app;
    app.a_while();
    LineSeries& line = app.plot(file);
    app.a_while();
    EXPECT_TRUE(app.events.empty());
    file.append(rows(3, 5));
    ASSERT_TRUE(app.wait_for(What::Grew));
    EXPECT_EQ(app.events[0].path, std::filesystem::path(file.path()).generic_string());
    file.write("t,v\n9,9\n");
    ASSERT_TRUE(app.wait_for(What::Changed));
    EXPECT_EQ(samples(line).size(), 3u);
    EXPECT_EQ(app.changes, 0);
    // Read again by the app: news starts over.
    app.follow.read_again(file.path());
    app.a_while();
    app.events.clear();
    file.append(rows(10, 11));
    EXPECT_TRUE(app.wait_for(What::Grew));
}

TEST(CsvFollow, FollowingEndsWithTheLastCurveOfAFileThatIsNotListed)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 3));
    Plots app;
    app.plot(file);
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    app.listed[std::filesystem::path(file.path()).generic_string()] = {};
    app.figures.clear();
    app.a_while();
    EXPECT_TRUE(app.follow.follows(file.path())) << "it is in the Data panel";
    app.listed.clear();
    app.add_figure();
    app.plot(file);
    app.a_while();
    EXPECT_TRUE(app.follow.follows(file.path()));
    app.figures.clear();
    app.a_while();
    EXPECT_FALSE(app.follow.follows(file.path()));
}

TEST(CsvFollow, ALayoutSaysWhichFilesAreFollowed)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 3));
    Plots app;
    app.folder = std::filesystem::path(file.path()).parent_path().string() + "/";
    app.follow.follow_later({"run1.csv", "run2.csv"});
    app.a_while();
    LineSeries& line = app.plot(app.axes(), "csv://run1.csv?x=t#v", file.path());
    file.append(rows(3, 5));
    ASSERT_TRUE(app.wait_for_points(line, 5));
    EXPECT_TRUE(app.follow.follows(file.path()));
    EXPECT_EQ(app.follow.files_in({app.figures[0].get()}),
              std::vector<std::string>{std::filesystem::path(file.path()).generic_string()});
    EXPECT_TRUE(app.follow.files_in({}).empty());
}

TEST(CsvFollow, AStreamEnds)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 3));
    Plots      app;
    const auto stream = std::make_shared<TestStream>();
    app.follow.follow(file.path(), stream);
    ASSERT_TRUE(app.wait_for(What::Rows)) << "before a curve is there";
    LineSeries& line = app.plot(file);
    file.append("3,3");
    app.a_while();
    EXPECT_EQ(samples(line).size(), 3u);
    stream->done = true;
    ASSERT_TRUE(app.wait_for(What::Ended));
    EXPECT_EQ(samples(line).size(), 4u);
    EXPECT_EQ(app.events.back().data->num_rows, 4u);
    app.follow.update();
    EXPECT_FALSE(app.follow.follows(file.path()));
    EXPECT_FALSE(app.axes().has_presented_buffer());
}

// From what the Column Picker had read before the last rows came.
TEST(CsvFollow, AStreamThatEndedBeforeItWasPlottedIsWhole)
{
    LogFile file;
    file.write("t,v\n" + rows(0, 5));
    Plots      app;
    const auto stream = std::make_shared<TestStream>();
    stream->done      = true;
    app.follow.follow(file.path(), stream);
    ASSERT_TRUE(app.wait_for(What::Ended));
    app.a_while();
    LineSeries& line = app.plot(file);
    line.set_x(std::vector<float>{0, 1, 2}).set_y(std::vector<float>{0, 10, 20});
    app.a_while();
    EXPECT_EQ(samples(line).size(), 5u);
    EXPECT_FALSE(app.follow.follows(file.path()));
}

// ─── Units in the row under the names ───────────────────────────────────────

TEST(CsvFileWatch, ARowOfUnitsIsNoRow)
{
    for (const std::string options : {"", "header:1;separator:semicolon;decimal:comma"})
    {
        SCOPED_TRACE(options);
        LogFile file;
        file.write("t;v\ns;V\n");
        CsvFileWatch watch(file.path(), csv_options_from_text(options), nullptr);
        EXPECT_FALSE(watch.look()) << "no numbers so far";
        file.append("0,5;1\n");
        auto news = watch.look();
        ASSERT_EQ(kind(news), Kind::Whole);
        EXPECT_EQ(values(news), std::vector<double>{1});
        EXPECT_EQ(news->data->units, (std::vector<std::string>{"s", "V"}));
        EXPECT_EQ(news->data->unreadable_cells, 0u);
        file.append("1,5;2\n2,5;3\n3,");
        news = watch.look();
        ASSERT_EQ(kind(news), Kind::Rows);
        EXPECT_EQ(values(news), (std::vector<double>{2, 3}));
        EXPECT_EQ(news->data->rows_before, 1u);
        EXPECT_EQ(news->data->units, (std::vector<std::string>{"s", "V"}));
        file.touch();
        EXPECT_FALSE(watch.look());
        // It starts over.
        file.write("t;v\ns;V\n0,5;7\n");
        EXPECT_FALSE(watch.look());
        news = watch.look();
        ASSERT_EQ(kind(news), Kind::Whole);
        EXPECT_EQ(values(news), std::vector<double>{7});
        EXPECT_EQ(news->data->rows_before, 0u);
    }
}

TEST(CsvFileWatch, UnitsStayWhenAStreamMakesRoom)
{
    const std::string names = "t,v\n(s),(V)\n";
    LogFile           file;
    file.write(names + rows(0, 250));
    const auto stream = std::make_shared<TestStream>();
    stream->file      = &file;
    CsvFileWatch watch(file.path(), {}, stream);
    ASSERT_EQ(values(watch.look()).size(), 250u);
    for (int read = 250; read < 900; read += 50)
    {
        file.append(rows(read, read + 50));
        const auto news = watch.look();
        ASSERT_EQ(kind(news), Kind::Rows) << "row " << read;
        EXPECT_EQ(news->data->rows_before, static_cast<size_t>(read));
        EXPECT_EQ(values(news).front(), 10.0 * read);
        EXPECT_EQ(values(news).size(), 50u);
        EXPECT_FALSE(watch.look());
    }
    std::ifstream in(file.path(), std::ios::binary);
    std::string   left(names.size(), ' ');
    in.read(left.data(), static_cast<std::streamsize>(left.size()));
    EXPECT_EQ(left, names);
}

// A session of a version that took the units for a row has a gap first.
TEST(CsvFollow, ACurveThatBeginsWithTheGapOfTheUnitsIsReadAgain)
{
    const double nan = std::nan("");
    LogFile      file;
    file.write("t,v\ns,V\n0,1\n1,2\n");
    Plots       app;
    LineSeries& now = app.plot(file);
    EXPECT_EQ(samples(now), (Samples{{0, 1}, {1, 2}}));
    LineSeries& old =
        app.axes().line(std::vector<double>{nan, 0, 1}, std::vector<double>{nan, 1, 2});
    old.set_data_binding(now.data_binding());
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for_points(old, 2));
    EXPECT_EQ(samples(old), samples(now));
    file.append("2,3\n");
    ASSERT_TRUE(app.wait_for_points(old, 3));
    EXPECT_EQ(samples(old), (Samples{{0, 1}, {1, 2}, {2, 3}}));
    EXPECT_EQ(samples(now), samples(old));
}

// ─── An x formula that compares a text column with a word ───────────────────

TEST(CsvFollow, AnXFormulaGetsTheStatesThatCome)
{
    const double nan = std::nan("");
    LogFile      file;
    file.write("t,state,v\n0,RAMP,1\n1,RAMP,2\n");
    DataBinding binding;
    binding.scheme    = BindingScheme::Csv;
    binding.source    = file.path();
    binding.field     = "v";
    binding.x_formula = "state == \"STABLE\" ? t : nan";
    Plots       app;
    LineSeries& line = app.plot(app.axes(), format_data_binding(binding), file.path());
    EXPECT_EQ(samples(line).size(), 2u) << "not stable yet";
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append("2,HOLD,3\n");
    ASSERT_TRUE(app.wait_for_points(line, 3));
    file.append("3,STABLE,4\n4,FAULT,5\n5,STABLE,6\n");
    ASSERT_TRUE(app.wait_for_points(line, 6));
    expect_same(samples(line),
                {{nan, 1}, {nan, 2}, {nan, 3}, {3, 4}, {nan, 5}, {5, 6}},
                "the first run");
    EXPECT_EQ(app.count(What::Reloaded), 0u);

    // The next run in the same file.
    file.write("t,state,v\n0,RAMP,7\n");
    ASSERT_TRUE(app.wait_for_points(line, 1));
    file.append("1,STABLE,8\n");
    ASSERT_TRUE(app.wait_for_points(line, 2));
    expect_same(samples(line), {{nan, 7}, {1, 8}}, "the second run");
}

// ─── The view ───────────────────────────────────────────────────────────────

namespace
{

// A followed file with rows at t = 0 ... 100, in a view that `look` chose.
struct Viewed
{
    explicit Viewed(const std::function<void(Axes&)>& look = {})
    {
        file.write("t,v\n" + rows(0, 101));
        line = &app.plot(file);
        if (look)
            look(app.axes());
        before_x = app.axes().x_limits();
        before_y = app.axes().y_limits();
        app.follow.follow(file.path());
        EXPECT_TRUE(app.wait_for(What::Rows));
    }
    void grow(int from, int to)
    {
        file.append(rows(from, to));
        ASSERT_TRUE(app.settle([&] { return samples(*line).back().first == to - 1; }));
    }

    LogFile     file;
    Plots       app;
    LineSeries* line = nullptr;
    AxisLimits  before_x;
    AxisLimits  before_y;
};

void expect_limits(const AxisLimits& have, double min, double max)
{
    const double near = 1e-5 * (max - min);
    EXPECT_NEAR(have.min, min, near);
    EXPECT_NEAR(have.max, max, near);
}

}   // namespace

TEST(CsvFollow, AViewOfAllDataGoesOnShowingAll)
{
    Viewed v;
    Axes&  ax = v.app.axes();
    EXPECT_TRUE(ax.is_presented_buffer_following());
    expect_limits(ax.x_limits(), v.before_x.min, 100);
    v.grow(101, 201);
    EXPECT_TRUE(ax.is_presented_buffer_following());
    AxisLimits x;
    AxisLimits y;
    ax.fitted_limits(x, y);
    expect_limits(ax.x_limits(), x.min, 200);
    EXPECT_GE(ax.y_limits().max, 2000);

    // Panned: it rests, and shows all again when following goes on.
    ax.xlim(10, 20);
    v.grow(201, 301);
    expect_limits(ax.x_limits(), 10, 20);
    ax.resume_follow();
    v.app.follow.update();
    ax.fitted_limits(x, y);
    expect_limits(ax.x_limits(), x.min, 300);

    // Zoomed while following: the new width stays.
    ax.presented_buffer(50);
    v.grow(301, 401);
    expect_limits(ax.x_limits(), 350, 400);

    // Without following it is a plot like any other, with the view it had.
    v.app.follow.unfollow(v.file.path());
    v.app.follow.update();
    EXPECT_FALSE(ax.has_presented_buffer());
    expect_limits(ax.x_limits(), 350, 400);
}

TEST(CsvFollow, AfterFollowingAllDataIsFitted)
{
    Viewed v;
    v.app.follow.unfollow(v.file.path());
    v.app.follow.update();
    EXPECT_FALSE(v.app.axes().has_presented_buffer());
    EXPECT_FALSE(view_differs_from_fit(v.app.axes()));
}

TEST(CsvFollow, AViewOfTheNewestSamplesMovesWithThem)
{
    Viewed v([](Axes& ax) { ax.xlim(80, 110); });
    Axes&  ax = v.app.axes();
    expect_limits(ax.x_limits(), 80, 100);
    v.grow(101, 201);
    expect_limits(ax.x_limits(), 180, 200);
}

// The file was read for the curve after the last look at it.
TEST(CsvFollow, AViewGoesOnWhileTheCurveIsAhead)
{
    Viewed v([](Axes& ax) { ax.xlim(80, 105); });
    ASSERT_TRUE(v.app.axes().is_presented_buffer_following());
    v.file.append(rows(101, 111));
    Plots::load(*v.line, v.app.axes(), v.line->data_binding(), v.file.path());
    v.app.follow.update();
    EXPECT_TRUE(v.app.axes().is_presented_buffer_following());
    v.grow(111, 121);
    EXPECT_TRUE(v.app.axes().is_presented_buffer_following());
    expect_limits(v.app.axes().x_limits(), 100, 120);
}

TEST(CsvFollow, AViewOfOldSamplesStays)
{
    Viewed v([](Axes& ax) { ax.xlim(20, 40); });
    Axes&  ax = v.app.axes();
    v.grow(101, 201);
    EXPECT_TRUE(ax.has_presented_buffer());
    EXPECT_FALSE(ax.is_presented_buffer_following());
    expect_limits(ax.x_limits(), 20, 40);
    expect_limits(ax.y_limits(), v.before_y.min, v.before_y.max);
    // End follows from here on, as wide as the view is.
    ax.resume_follow();
    v.app.follow.update();
    expect_limits(ax.x_limits(), 180, 200);
    EXPECT_FALSE(ax.explicit_ylim()) << "y is fitted again";
}

// "Keep Y Fitted" is not a range of its own: following leaves it on.
TEST(CsvFollow, AKeptFitOfYStays)
{
    for (const double end : {200.0, 40.0})   // with and without the newest sample
    {
        Viewed v(
            [&](Axes& ax)
            {
                ax.keep_y_fitted(true);
                ax.xlim(20, end);
            });
        Axes& ax = v.app.axes();
        EXPECT_TRUE(ax.keep_y_fitted());
        v.grow(101, 201);
        EXPECT_TRUE(ax.keep_y_fitted());
        v.app.follow.unfollow(v.file.path());
        v.app.follow.update();
        EXPECT_FALSE(ax.has_presented_buffer());
        EXPECT_TRUE(ax.keep_y_fitted());
        AxisLimits y;
        ASSERT_TRUE(ax.fitted_y_limits(ax.x_limits(), y));
        expect_limits(ax.y_limits(), y.min, y.max);
    }
}

TEST(CsvFollow, OnlyAnXThatGoesForwardIsLive)
{
    // A view of the user's own on an axis with a fixed view.
    Viewed fixed([](Axes& ax) { ax.autoscale_mode(AutoscaleMode::Manual); });
    fixed.grow(101, 201);
    EXPECT_FALSE(fixed.app.axes().has_presented_buffer());
    expect_limits(fixed.app.axes().x_limits(), fixed.before_x.min, fixed.before_x.max);

    Viewed logarithmic([](Axes& ax) { ax.xscale(ScaleType::Log10); });
    logarithmic.grow(101, 1001);
    EXPECT_FALSE(logarithmic.app.axes().has_presented_buffer());
    EXPECT_GE(logarithmic.app.axes().x_limits().max, 1000);

    // Nothing about its view is changed.
    LogFile unsorted;
    unsorted.write("t,v\n5,1\n0,2\n9,3\n");
    Plots       app;
    LineSeries& back = app.plot(unsorted);
    app.axes().xlim(0, 6);
    app.follow.follow(unsorted.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    unsorted.append("7,4\n");
    ASSERT_TRUE(app.wait_for_points(back, 4));
    EXPECT_FALSE(app.axes().has_presented_buffer());
    EXPECT_FALSE(app.axes().explicit_ylim()) << "y still goes with the samples in view";

    // x turns back while it is followed.
    Viewed      v;
    Axes&       ax   = v.app.axes();
    LineSeries& line = *v.line;
    ASSERT_TRUE(ax.has_presented_buffer());
    v.file.append("50,1\n-40,1\n");
    ASSERT_TRUE(v.app.wait_for_points(line, 103));
    EXPECT_FALSE(ax.has_presented_buffer());
    EXPECT_LE(ax.x_limits().min, -40) << "all of the data is still in view";
}

TEST(CsvFollow, PlotsThatShareTheirXMoveTogether)
{
    LogFile file;
    file.write("t,v,w\n0,1,2\n10,3,4\n");
    Plots   app;
    Figure& fig = *app.figures[0];
    Axes&   top = app.axes();
    Axes&   low = fig.subplot(2, 1, 2);
    low.sharex(top);
    app.plot(top, "csv://" + file.path() + "?x=t#v", file.path());
    LineSeries& w = app.plot(low, "csv://" + file.path() + "?x=t#w", file.path());
    app.follow.follow(file.path());
    ASSERT_TRUE(app.wait_for(What::Rows));
    file.append("20,5,6\n");
    ASSERT_TRUE(app.wait_for_points(w, 3));
    EXPECT_TRUE(top.is_presented_buffer_following());
    EXPECT_TRUE(low.is_presented_buffer_following());
    EXPECT_DOUBLE_EQ(top.x_limits().max, 20);
    EXPECT_DOUBLE_EQ(low.x_limits().max, 20);
    EXPECT_LE(low.x_limits().min, 0);
    app.follow.unfollow(file.path());
    app.follow.update();
    EXPECT_FALSE(top.has_presented_buffer());
    EXPECT_FALSE(low.has_presented_buffer());
}
