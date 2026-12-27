#include "ui/app/stdin_spool.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
#else
    #include <cerrno>
    #include <unistd.h>
#endif

namespace spectra
{

namespace fs = std::filesystem;

namespace
{

constexpr std::string_view FOLDER = "spectra-stdin-";
constexpr std::string_view NAME   = "stdin.csv";

#ifdef _WIN32

bool input_is_typed()
{
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    return !in || in == INVALID_HANDLE_VALUE || GetFileType(in) == FILE_TYPE_CHAR;
}

std::size_t read_input(char* buffer, std::size_t size)
{
    DWORD got = 0;
    // A pipe whose other end was closed is an error here: the end.
    if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), buffer, static_cast<DWORD>(size), &got, nullptr))
        return 0;
    return got;
}

#else

bool input_is_typed()
{
    return isatty(STDIN_FILENO) != 0;
}

std::size_t read_input(char* buffer, std::size_t size)
{
    for (;;)
    {
        const auto got = ::read(STDIN_FILENO, buffer, size);
        if (got >= 0)
            return static_cast<std::size_t>(got);
        if (errno != EINTR)
            return 0;
    }
}

#endif

// A folder that no other program has.
fs::path make_folder()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int i = 0; i < 100; ++i)
    {
        const fs::path dir =
            fs::temp_directory_path() / (std::string(FOLDER) + std::to_string(now + i));
        if (!fs::create_directory(dir))
            continue;
        // It is the user's data.
        std::error_code ec;
        fs::permissions(dir, fs::perms::owner_all, ec);
        return dir;
    }
    throw fs::filesystem_error("no folder for the input",
                               std::make_error_code(std::errc::file_exists));
}

}   // namespace

// Shared with the thread, which may never come back from its last read.
struct StdinSpool::State
{
    std::mutex              mutex;
    std::condition_variable changed;
    fs::path                file;
    std::ofstream           out;
    std::uintmax_t          bytes     = 0;
    std::uintmax_t          max_bytes = MAX_BYTES;
    bool                    ended     = false;
    bool                    followed  = true;
    bool                    stop      = false;
    std::string             cut_short{};

    void write(std::string_view data)
    {
        std::unique_lock lock(mutex);
        changed.wait(lock, [&] { return stop || ended || !followed || bytes < 2 * max_bytes; });
        if (stop || ended)
            return;
        if (bytes >= 2 * max_bytes)
            cut_short = "It is long, and it was not followed";
        else if (!out.write(data.data(), static_cast<std::streamsize>(data.size())).flush())
            cut_short = "There is no room for more of it in " + file.parent_path().string();
        if (cut_short.empty())
            bytes += data.size();
        else
            end();
    }
    void end()
    {
        ended = true;
        out.close();
    }
};

bool StdinSpool::is_piped()
{
    return !input_is_typed();
}

std::shared_ptr<StdinSpool> StdinSpool::start(std::string& error)
{
    if (input_is_typed())
    {
        error = "nothing is piped into it";
        return nullptr;
    }
    return start(read_input, error);
}

std::shared_ptr<StdinSpool> StdinSpool::start(Read           read,
                                              std::string&   error,
                                              std::uintmax_t max_bytes)
{
    std::shared_ptr<StdinSpool> spool(new StdinSpool());
    auto                        state = std::make_shared<State>();
    state->max_bytes                  = max_bytes;
    spool->state_                     = state;
    try
    {
        state->file  = make_folder() / NAME;
        spool->path_ = state->file.string();
        state->out.open(state->file, std::ios::binary);
        if (!state->out)
        {
            error = "cannot write " + spool->path_;
            return nullptr;
        }
        std::thread(
            [state, read = std::move(read)]
            {
                std::vector<char> buffer(256u * 1024u);
                // To the end also when nobody wants it: the program that writes it
                // would stand still.
                while (const std::size_t got = read(buffer.data(), buffer.size()))
                {
                    state->write({buffer.data(), got});
                    const std::scoped_lock lock(state->mutex);
                    if (state->stop)
                        return;
                }
                const std::scoped_lock lock(state->mutex);
                if (!state->ended && !state->stop)
                    state->end();
            })
            .detach();
    }
    catch (const std::system_error& e)   // of the folder, or of the thread
    {
        error = e.what();
        return nullptr;
    }
    return spool;
}

StdinSpool::~StdinSpool()
{
    const std::scoped_lock lock(state_->mutex);
    state_->stop = true;
    state_->changed.notify_all();
    if (state_->file.empty())
        return;
    state_->out.close();
    std::error_code ec;
    fs::remove_all(state_->file.parent_path(), ec);
}

bool StdinSpool::ended() const
{
    const std::scoped_lock lock(state_->mutex);
    return state_->ended;
}

std::string StdinSpool::cut_short() const
{
    const std::scoped_lock lock(state_->mutex);
    return state_->cut_short;
}

void StdinSpool::set_followed(bool followed)
{
    const std::scoped_lock lock(state_->mutex);
    state_->followed = followed;
    state_->changed.notify_all();
}

std::uintmax_t StdinSpool::make_room(std::uintmax_t data_start, std::uintmax_t read)
{
    State&                 s = *state_;
    const std::scoped_lock lock(s.mutex);
    if (s.stop || read <= s.max_bytes || read > s.bytes)
        return 0;
    // The newest rows that were read, from the start of one on, and what was not.
    std::ifstream in(s.file, std::ios::binary);
    std::string   text(static_cast<std::size_t>(data_start), '\0');
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    in.seekg(static_cast<std::streamoff>(std::max(data_start, read - s.max_bytes / 2)));
    std::string rest;
    std::getline(in, rest);
    const auto from = static_cast<std::uintmax_t>(in.tellg());
    if (!in || from >= read)
        return 0;
    text.resize(static_cast<std::size_t>(data_start + (s.bytes - from)));
    in.read(text.data() + data_start, static_cast<std::streamsize>(s.bytes - from));
    if (!in)
        return 0;
    in.close();

    // Somebody else may be reading the file.
    fs::path next = s.file;
    next += ".new";
    {
        std::ofstream out(next, std::ios::binary);
        if (!out.write(text.data(), static_cast<std::streamsize>(text.size())).flush())
            return 0;
    }
    if (!s.ended)
        s.out.close();
    std::error_code ec;
    fs::rename(next, s.file, ec);
    if (!s.ended)
    {
        s.out.open(s.file, std::ios::binary | std::ios::app);
        if (!s.out)
        {
            s.cut_short = "Its file cannot be written any more";
            s.end();
        }
    }
    if (ec)
        return 0;
    s.bytes = text.size();
    s.changed.notify_all();
    return from - data_start;
}

bool is_stdin_file(const std::string& path)
{
    const fs::path file(path);
    return file.filename() == NAME && file.parent_path().filename().string().starts_with(FOLDER);
}

}   // namespace spectra
