#include "workspace_document.hpp"

#include <cctype>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <system_error>
#include <utility>

#include "figure_copy.hpp"
#include "figure_serializer.hpp"

#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#else
    #include <cerrno>
    #include <fcntl.h>
    #include <unistd.h>
#endif

namespace spectra
{

namespace
{

constexpr char MAGIC[4] = {'S', 'P', 'W', 'S'};

void put_u32(std::string& out, uint32_t v)
{
    char b[4];
    std::memcpy(b, &v, 4);
    out.append(b, 4);
}

bool get_u32(std::string_view bytes, size_t& pos, uint32_t& v)
{
    if (bytes.size() < pos + 4)
        return false;
    std::memcpy(&v, bytes.data() + pos, 4);
    pos += 4;
    return true;
}

bool get_blob(std::string_view bytes, size_t& pos, std::string& out)
{
    uint32_t len = 0;
    if (!get_u32(bytes, pos, len) || bytes.size() - pos < len)
        return false;
    out.assign(bytes.data() + pos, len);
    pos += len;
    return true;
}

// Replacing a file needs only a folder that can be written, so the file itself
// has to be asked.
bool is_read_only(const std::filesystem::path& file, const std::filesystem::file_status& status)
{
#ifdef _WIN32
    (void)file;
    return (status.permissions() & std::filesystem::perms::owner_write)
           == std::filesystem::perms::none;
#else
    (void)status;
    return ::access(file.c_str(), W_OK) != 0;
#endif
}

// Waits until the closed file @p path is on the disk.  False on a write error;
// a file system that cannot flush is not one.
bool flush_to_disk(const std::filesystem::path& path)
{
#ifdef _WIN32
    const HANDLE file = CreateFileW(path.c_str(),
                                    GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr,
                                    OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL,
                                    nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return true;
    const bool  ok    = FlushFileBuffers(file) != 0;
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    return ok || (error != ERROR_DISK_FULL && error != ERROR_HANDLE_DISK_FULL);
#else
    const int file = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (file < 0)
        return true;
    const int error = ::fsync(file) == 0 ? 0 : errno;
    ::close(file);
    return error != EIO && error != ENOSPC && error != EDQUOT;
#endif
}

}   // namespace

std::string WorkspaceDocument::encode(const WorkspaceDocumentContents& contents)
{
    size_t total = 16 + contents.workspace_json.size();
    for (const auto& b : contents.figure_blobs)
        total += 4 + b.size();

    std::string out;
    out.reserve(total);
    out.append(MAGIC, 4);
    put_u32(out, VERSION);
    put_u32(out, static_cast<uint32_t>(contents.workspace_json.size()));
    out += contents.workspace_json;
    put_u32(out, static_cast<uint32_t>(contents.figure_blobs.size()));
    for (const auto& b : contents.figure_blobs)
    {
        put_u32(out, static_cast<uint32_t>(b.size()));
        out += b;
    }
    return out;
}

bool WorkspaceDocument::write(std::ostream&                  out,
                              const std::string&             workspace_json,
                              const std::vector<FigureCopy>& figures,
                              std::string*                   error)
{
    std::string head(MAGIC, 4);
    put_u32(head, VERSION);
    put_u32(head, static_cast<uint32_t>(workspace_json.size()));
    head += workspace_json;
    put_u32(head, static_cast<uint32_t>(figures.size()));
    out.write(head.data(), static_cast<std::streamsize>(head.size()));
    for (const FigureCopy& figure : figures)
    {
        const std::streampos length_at = out.tellp();
        std::string          length;
        put_u32(length, 0);
        out.write(length.data(), 4);
        // A figure that cannot be saved fails the whole save.
        if (!FigureSerializer::save(out, figure))
        {
            if (error && out.good())
                *error = "a figure could not be saved (see the log)";
            return false;
        }
        const std::streampos end   = out.tellp();
        const auto           bytes = static_cast<uint64_t>(end - length_at) - 4;
        if (!fits(bytes))
        {
            if (error)
                *error = "a figure of 4 GiB or more cannot be saved";
            return false;
        }
        length.clear();
        put_u32(length, static_cast<uint32_t>(bytes));
        out.seekp(length_at);
        out.write(length.data(), 4);
        out.seekp(end);
    }
    return out.good();
}

bool WorkspaceDocument::decode(std::string_view bytes, WorkspaceDocumentContents& out)
{
    if (!has_magic(bytes))
        return false;
    size_t   pos     = 4;
    uint32_t version = 0;
    if (!get_u32(bytes, pos, version) || version == 0 || version > VERSION)
        return false;

    WorkspaceDocumentContents c;
    if (!get_blob(bytes, pos, c.workspace_json))
        return false;
    uint32_t count = 0;
    if (!get_u32(bytes, pos, count))
        return false;
    // Each figure needs at least its length field.
    if (count > (bytes.size() - pos) / 4)
        return false;
    c.figure_blobs.resize(count);
    for (auto& blob : c.figure_blobs)
    {
        if (!get_blob(bytes, pos, blob))
            return false;
    }
    out = std::move(c);
    return true;
}

bool WorkspaceDocument::write_file(const std::string& path,
                                   std::string_view   bytes,
                                   std::string*       error,
                                   bool               durable)
{
    return write_file(
        path,
        [bytes](std::ostream& out, std::string&)
        {
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            return out.good();
        },
        error,
        durable);
}

namespace
{

// Windows save on threads of their own: two that write the same file take turns.
class FileTurn
{
   public:
    explicit FileTurn(std::string file) : file_(std::move(file))
    {
        std::unique_lock lock(mutex_);
        done_.wait(lock, [this] { return !busy_.contains(file_); });
        busy_.insert(file_);
    }
    ~FileTurn()
    {
        {
            const std::lock_guard lock(mutex_);
            busy_.erase(file_);
        }
        done_.notify_all();
    }
    FileTurn(const FileTurn&)            = delete;
    FileTurn& operator=(const FileTurn&) = delete;

   private:
    static inline std::mutex              mutex_;
    static inline std::condition_variable done_;
    static inline std::set<std::string>   busy_;
    std::string                           file_;
};

}   // namespace

bool WorkspaceDocument::write_file(const std::string& path,
                                   const Writer&      write,
                                   std::string*       error,
                                   bool               durable)
{
    namespace fs = std::filesystem;
    auto fail    = [error](std::string why)
    {
        if (error)
            *error = std::move(why);
        return false;
    };
    if (path.empty())
        return fail("no file name");

    std::error_code ec;
    fs::path        target(path);
    // A link stays a link: the file it points to is replaced.
    if (fs::is_symlink(target, ec))
    {
        const fs::path real = fs::weakly_canonical(target, ec);
        if (!ec && !real.empty())
            target = real;
    }
    if (target.has_parent_path() && !fs::exists(target.parent_path(), ec))
        return fail("folder " + target.parent_path().string() + " does not exist");
    const fs::file_status old      = fs::status(target, ec);
    const bool            replaces = old.type() == fs::file_type::regular;
    if (replaces && is_read_only(target, old))
        return fail("the file is read-only");

    const std::string tmp = target.string() + ".tmp";
    const FileTurn    turn(tmp);
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f.is_open())
            return fail("cannot write to " + path + " (permission denied?)");
        // A private file stays private, also while it is written.
        if (replaces)
            fs::permissions(tmp, old.permissions(), ec);
        std::string why;
        bool        written = false;
        try
        {
            written = write(f, why);
        }
        catch (const std::exception& e)
        {
            why = e.what();   // out of memory
        }
        f.flush();
        if (!written || !f.good())
        {
            f.close();
            fs::remove(tmp, ec);
            return fail(why.empty() ? "write error (disk full?)" : why);
        }
    }
    if (durable && !flush_to_disk(tmp))
    {
        fs::remove(tmp, ec);
        return fail("write error (disk full?)");
    }
    fs::rename(tmp, target, ec);
    if (ec)
    {
        std::error_code ec2;
        fs::remove(tmp, ec2);
        return fail(ec.message());
    }
    return true;
}

bool WorkspaceDocument::read_file(const std::string& path, std::string& bytes)
{
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open())
        return false;
    bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return !f.bad();
}

bool WorkspaceDocument::has_magic(std::string_view head)
{
    return head.size() >= 4 && std::memcmp(head.data(), MAGIC, 4) == 0;
}

SpectraFileKind WorkspaceDocument::sniff(std::string_view head)
{
    if (has_magic(head))
        return SpectraFileKind::WorkspaceDocument;
    if (FigureSerializer::has_figure_magic(head))
        return SpectraFileKind::Figure;
    for (char c : head)
    {
        if (std::isspace(static_cast<unsigned char>(c)))
            continue;
        return c == '{' ? SpectraFileKind::Json : SpectraFileKind::Unknown;
    }
    return SpectraFileKind::Unknown;
}

SpectraFileKind WorkspaceDocument::sniff_file(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open())
        return SpectraFileKind::Missing;
    char buf[64] = {};
    f.read(buf, sizeof(buf));
    const auto n = static_cast<size_t>(f.gcount());
    return sniff(std::string_view(buf, n));
}

}   // namespace spectra
