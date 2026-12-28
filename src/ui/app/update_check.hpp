#pragma once

// Is there a newer Spectra?  Asked by Help > Check for Updates, and once a day
// by the Spectra app (AppConfig::check_for_updates) unless Settings > UI
// Defaults says no.  It tells the user; it installs nothing.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace spectra
{

namespace ui
{
class ToastQueue;
namespace settings
{
class SettingsStore;
}
}   // namespace ui

// The version ("0.9.1") of the release that GitHub redirects to, from the
// headers of its answer as curl or wget prints them.  Empty when there is none.
std::string latest_release(std::string_view headers);

// Both "MAJOR.MINOR.PATCH".
bool is_newer_version(const std::string& version, const std::string& than);

// Whether the last check, at @p checked_at (Unix seconds, 0 = never), was a day
// before @p now.
bool update_check_due(int64_t now, int64_t checked_at);

// The command that updates the installation @p program belongs to; empty when it
// was downloaded or built.  @p apt_repo: apt knows the repository of Spectra.
std::string update_command(const std::filesystem::path& program, bool apt_repo);

class UpdateCheck
{
   public:
    // Asks GitHub: the headers of its answer, empty when there is none.  Called
    // on a thread that may outlive the UpdateCheck.
    using Request = std::function<std::string()>;

    // The one of this process.
    static UpdateCheck& instance();

    // @p current: the version that runs.
    UpdateCheck(Request request, std::string current);

    // The daily check: silent unless there is a newer version.
    void start_if_due(const ui::settings::SettingsStore& settings);
    // The user asked: @p toasts says that it runs, and report() how it ended.
    void start_asked(ui::ToastQueue& toasts);

    // An answer waits for report() with @p toasts, on the UI thread: each window
    // has its own.  It is for the windows that asked, or for any when none did.
    bool has_result(const ui::ToastQueue& toasts) const;
    // Shows the answer, if there is one for @p toasts, and notes the time in
    // @p settings (may be null).
    void report(ui::ToastQueue& toasts, ui::settings::SettingsStore* settings);

   private:
    struct Answer;
    void start();

    Request                 request_;
    std::string             current_;
    std::shared_ptr<Answer> answer_;   // null: nothing runs
    // Who asked and was not told yet.  Only compared: a window may have closed.
    std::vector<const ui::ToastQueue*> asked_by_;
};

}   // namespace spectra
