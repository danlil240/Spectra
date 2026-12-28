#include "ui/app/update_check.hpp"

#include <spectra/version.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "core/utf8_path.hpp"
#include "platform/open_url.hpp"
#include "ui/overlay/toast_queue.hpp"
#include "ui/settings/settings_store.hpp"

#ifdef _WIN32
    #include <process.h>

    #include "platform/win32_process.hpp"
#endif

namespace spectra
{

namespace
{

constexpr const char* RELEASES  = "https://github.com/danlil240/Spectra/releases/";
constexpr const char* TOAST_KEY = "update check";

using Version = std::array<unsigned, 3>;

// Three numbers and nothing else.
std::optional<Version> parse_version(std::string_view text)
{
    Version     out{};
    const char* at  = text.data();
    const char* end = at + text.size();
    for (size_t i = 0; i < out.size(); ++i)
    {
        if (i > 0 && (at == end || *at++ != '.'))
            return std::nullopt;
        const auto [next, error] = std::from_chars(at, end, out[i]);
        if (error != std::errc{})
            return std::nullopt;
        at = next;
    }
    return at == end ? std::optional(out) : std::nullopt;
}

int64_t unix_now()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// The page of the latest release redirects to the page of its tag.  This has no
// limit of requests per hour, as the API has, and needs no body.  The program
// that asks knows the certificates and the proxy of the user.
std::string ask_github()
{
    const std::string url = std::string(RELEASES) + "latest";
#ifdef _WIN32
    // Part of Windows since 10.
    const auto curl = platform::find_on_path(L"curl.exe");
    if (curl.empty())
        return {};
    std::error_code ec;
    const auto      file = std::filesystem::temp_directory_path(ec)
                      / ("spectra-release-" + std::to_string(_getpid()) + ".txt");
    if (ec)
        return {};
    const std::string args[] =
        {"-sI", "--proto", "=https", "--max-time", "10", "-o", path_to_utf8(file), url};
    if (const auto child = platform::start_program(curl, args))
        platform::wait_for_exit(child);
    std::string out;
    {
        std::ifstream in(file, std::ios::binary);
        out.assign(std::istreambuf_iterator<char>(in), {});
    }
    std::filesystem::remove(file, ec);
    return out;
#else
    // Ubuntu comes with wget and without curl.  The libraries of an AppImage or
    // a ROS workspace are not for them.
    const std::string command = "unset LD_LIBRARY_PATH LD_PRELOAD; "
                                "if command -v curl >/dev/null 2>&1; then "
                                "curl -sI --proto =https --max-time 10 "
                                + url
                                + " 2>/dev/null; else "
                                  "wget -S --spider --max-redirect=0 --tries=1 --timeout=10 "
                                + url + " 2>&1; fi </dev/null";
    std::string out;
    if (FILE* pipe = popen(command.c_str(), "r"))
    {
        char buffer[512];
        while (std::fgets(buffer, sizeof(buffer), pipe))
            out += buffer;
        pclose(pipe);
    }
    return out;
#endif
}

std::string this_update_command()
{
#ifdef __linux__
    std::error_code ec;
    const auto      program = std::filesystem::read_symlink("/proc/self/exe", ec);
    // As the README sets it up.
    return update_command(program,
                          std::filesystem::exists("/etc/apt/sources.list.d/spectra.list", ec));
#else
    return {};
#endif
}

}   // namespace

std::string latest_release(std::string_view headers)
{
    constexpr std::string_view TAG = "/Spectra/releases/tag/v";
    const size_t               at  = headers.find(TAG);
    if (at == std::string_view::npos)
        return {};
    std::string_view version = headers.substr(at + TAG.size());
    version                  = version.substr(0, version.find_first_of(" \t\r\n"));
    return parse_version(version) ? std::string(version) : std::string();
}

bool is_newer_version(const std::string& version, const std::string& than)
{
    const auto a = parse_version(version);
    const auto b = parse_version(than);
    return a && b && *a > *b;
}

bool update_check_due(int64_t now, int64_t checked_at)
{
    constexpr int64_t DAY = 24 * 60 * 60;
    return checked_at > now || now - checked_at >= DAY;
}

std::string update_command(const std::filesystem::path& program, bool apt_repo)
{
    const auto folder = program.parent_path();
    if (folder.filename() == "_bin" && folder.parent_path().filename() == "spectra")
        return "pip install -U spectra-plot";
    if (apt_repo && folder == "/usr/bin")
        return "sudo apt update && sudo apt install spectra";
    return {};
}

// ─── UpdateCheck ─────────────────────────────────────────────────────────────

struct UpdateCheck::Answer
{
    std::string       headers;   // written before `done`
    std::atomic<bool> done{false};
};

UpdateCheck& UpdateCheck::instance()
{
    static UpdateCheck check(ask_github, SPECTRA_VERSION_STRING);
    return check;
}

UpdateCheck::UpdateCheck(Request request, std::string current)
    : request_(std::move(request)), current_(std::move(current))
{
}

void UpdateCheck::start_if_due(const ui::settings::SettingsStore& settings)
{
    if (settings.data().check_for_updates
        && update_check_due(unix_now(), settings.data().updates_checked_at))
        start();
}

void UpdateCheck::start_asked(ui::ToastQueue& toasts)
{
    if (std::ranges::find(asked_by_, &toasts) == asked_by_.end())
        asked_by_.push_back(&toasts);
    const auto id = toasts.info_replacing(TOAST_KEY, "Checking for updates...");
    toasts.set_lifetime(id, 0.0f);
    start();
}

void UpdateCheck::start()
{
    // An answer that is there already waits for a window that has closed.
    if (answer_ && !answer_->done)
        return;
    answer_ = std::make_shared<Answer>();
    try
    {
        // Not waited for: quitting must not take as long as a slow network.
        std::thread(
            [answer = answer_, request = request_]
            {
                answer->headers = request();
                answer->done    = true;
            })
            .detach();
    }
    catch (const std::system_error&)   // no more threads
    {
        answer_->done = true;
    }
}

bool UpdateCheck::has_result(const ui::ToastQueue& toasts) const
{
    return answer_ && answer_->done
           && (asked_by_.empty() || std::ranges::find(asked_by_, &toasts) != asked_by_.end());
}

void UpdateCheck::report(ui::ToastQueue& toasts, ui::settings::SettingsStore* settings)
{
    if (!has_result(toasts))
        return;
    const std::string latest = latest_release(answer_->headers);
    const bool        asked  = std::erase(asked_by_, &toasts) > 0;
    if (asked_by_.empty())
        answer_.reset();

    if (settings && !latest.empty())
    {
        settings->data_mut().updates_checked_at = unix_now();
        // Not a change by the user: that it cannot be saved is no news.
        if (!settings->save())
            settings->take_save_error();
    }

    if (is_newer_version(latest, current_))
    {
        const std::string command = this_update_command();
        std::string       detail  = "This is " + current_ + ".";
        if (!command.empty())
            detail += " To update: " + command;
        const auto id = toasts.info_replacing(TOAST_KEY,
                                              "Spectra " + latest + " is available",
                                              std::move(detail));
        toasts.set_lifetime(id, 0.0f);
        toasts.set_action(id,
                          "Release Page",
                          [url = std::string(RELEASES) + "tag/v" + latest]
                          { platform::open_url(url); });
        return;
    }
    if (!asked)
        return;
    toasts.dismiss_replacing(TOAST_KEY);
    if (latest.empty())
        toasts.warning("Could not check for updates", "There was no answer from github.com.");
    else
        toasts.success("Spectra is up to date", "Version " + current_);
}

}   // namespace spectra
