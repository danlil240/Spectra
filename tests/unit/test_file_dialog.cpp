// File dialog helper (ui/dialogs/file_dialog.hpp): command lines of the native
// helpers, the in-app path prompt (validation, Tab completion, overwrite
// confirmation) and the fallback to it when native dialogs are off.

#include "ui/dialogs/file_dialog.hpp"

#include <gtest/gtest.h>
#include <spectra/logger.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include "ui/native_dialog_policy.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>

    #include "ui/theme/theme.hpp"
#endif

using namespace spectra;
namespace fs = std::filesystem;

namespace
{

class FileDialogTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        dir_ = fs::temp_directory_path()
               / ("spectra_file_dialog_"
                  + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "_"
                  + ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir_);
        fs::create_directories(dir_ / "data");
        std::ofstream(dir_ / "data" / "sensors.csv") << "t,v\n0,1\n";
        std::ofstream(dir_ / "data" / "sensors_old.csv") << "t,v\n";
        std::ofstream(dir_ / "plot.png") << "x";
    }
    void TearDown() override
    {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }
    FileDialogRequest save_request() const
    {
        FileDialogRequest req;
        req.kind         = FileDialogRequest::Kind::Save;
        req.title        = "Export Figure";
        req.start_dir    = dir_.string();
        req.default_name = "figure.png";
        req.patterns     = {"*.png"};
        req.description  = "PNG Image";
        return req;
    }
    fs::path dir_;
};

bool has_arg(const std::vector<std::string>& args, const std::string& value)
{
    return std::find(args.begin(), args.end(), value) != args.end();
}

}   // namespace

TEST_F(FileDialogTest, ZenityCommandLineSavesWithoutAttach)
{
    const auto args = file_dialog_zenity_args(save_request());
    ASSERT_FALSE(args.empty());
    EXPECT_EQ(args[0], "zenity");
    EXPECT_TRUE(has_arg(args, "--file-selection"));
    EXPECT_TRUE(has_arg(args, "--save"));
    EXPECT_TRUE(has_arg(args, "--confirm-overwrite"));
    // The folder gets a '/' appended on every platform, so compare as paths.
    const std::string default_path = file_dialog_default_path(save_request());
    EXPECT_EQ(fs::path(default_path), dir_ / "figure.png");
    EXPECT_TRUE(has_arg(args, "--filename=" + default_path));
    for (const auto& a : args)
        EXPECT_EQ(a.find("--attach"), std::string::npos) << a;

    FileDialogRequest open = save_request();
    open.kind              = FileDialogRequest::Kind::Open;
    const auto open_args   = file_dialog_zenity_args(open);
    EXPECT_FALSE(has_arg(open_args, "--save"));
    EXPECT_TRUE(has_arg(open_args, "--filename=" + dir_.string() + "/"));
}

TEST_F(FileDialogTest, KdialogCommandLine)
{
    const auto args = file_dialog_kdialog_args(save_request());
    ASSERT_FALSE(args.empty());
    EXPECT_EQ(args[0], "kdialog");
    EXPECT_TRUE(has_arg(args, "--getsavefilename"));
}

TEST_F(FileDialogTest, MissingStartFolderFallsBackToHome)
{
    FileDialogRequest req = save_request();
    req.start_dir         = (dir_ / "nope").string();
    const std::string p   = file_dialog_default_path(req);
    EXPECT_EQ(p.find((dir_ / "nope").string()), std::string::npos);
    EXPECT_EQ(fs::path(p).filename().string(), "figure.png");
}

TEST_F(FileDialogTest, TabCompletion)
{
    std::vector<std::string> candidates;
    // One match that is a folder gets a trailing slash.
    EXPECT_EQ(complete_path((dir_ / "da").string(), &candidates), (dir_ / "data").string() + "/");
    EXPECT_TRUE(candidates.empty());
    // Two matches: the common prefix, both listed.
    EXPECT_EQ(complete_path((dir_ / "data" / "s").string(), &candidates),
              (dir_ / "data" / "sensors").string());
    ASSERT_EQ(candidates.size(), 2u);
    EXPECT_EQ(candidates[0], "sensors.csv");
    // No match: unchanged.
    EXPECT_EQ(complete_path((dir_ / "zzz").string(), &candidates), (dir_ / "zzz").string());
}

TEST_F(FileDialogTest, PromptValidationForSave)
{
    const FileDialogRequest req = save_request();
    // Relative names land in the start folder and get the extension.
    auto v = validate_prompt_path(req, "new_plot", false);
    EXPECT_TRUE(v.ok);
    EXPECT_EQ(v.path, (dir_ / "new_plot.png").string());
    // A missing folder is refused with a reason.
    v = validate_prompt_path(req, (dir_ / "missing" / "a.png").string(), false);
    EXPECT_FALSE(v.ok);
    EXPECT_NE(v.message.find("does not exist"), std::string::npos);
    // An existing file asks before it is replaced.
    v = validate_prompt_path(req, "plot.png", false);
    EXPECT_FALSE(v.ok);
    EXPECT_TRUE(v.needs_overwrite_confirm);
    v = validate_prompt_path(req, "plot.png", true);
    EXPECT_TRUE(v.ok);
    // A folder is not a file name.
    EXPECT_FALSE(validate_prompt_path(req, (dir_ / "data").string(), false).ok);
    EXPECT_FALSE(validate_prompt_path(req, "  ", false).ok);
}

TEST_F(FileDialogTest, PromptValidationForOpen)
{
    FileDialogRequest req = save_request();
    req.kind              = FileDialogRequest::Kind::Open;
    EXPECT_TRUE(validate_prompt_path(req, "data/sensors.csv", false).ok);
    const auto missing = validate_prompt_path(req, "data/none.csv", false);
    EXPECT_FALSE(missing.ok);
    EXPECT_NE(missing.message.find("not found"), std::string::npos);
    EXPECT_FALSE(validate_prompt_path(req, "data", false).ok);
}

TEST_F(FileDialogTest, FolderDialog)
{
    FileDialogRequest req = save_request();
    req.kind              = FileDialogRequest::Kind::Folder;
    req.patterns.clear();
    EXPECT_TRUE(has_arg(file_dialog_zenity_args(req), "--directory"));
    EXPECT_FALSE(has_arg(file_dialog_zenity_args(req), "--save"));
    EXPECT_TRUE(has_arg(file_dialog_kdialog_args(req), "--getexistingdirectory"));

    for (const char* typed : {"data", "data/"})
    {
        const auto v = validate_prompt_path(req, typed, false);
        EXPECT_TRUE(v.ok) << typed;
        EXPECT_EQ(v.path, (dir_ / "data").string());
    }
    EXPECT_FALSE(validate_prompt_path(req, "data/sensors.csv", false).ok);
    EXPECT_FALSE(validate_prompt_path(req, "none", false).ok);
}

// With native dialogs off (automation) a request opens the in-app prompt, so
// saving still works; Enter on an existing file needs a second Enter.
TEST_F(FileDialogTest, AutomationUsesTheInAppPrompt)
{
    const bool was_enabled = native_dialogs_enabled();
    set_native_dialogs_enabled(false);
    FileDialogService service;
    std::string       chosen;
    service.request(save_request(), [&](const std::string& p) { chosen = p; });
    ASSERT_TRUE(service.prompt_open());
    EXPECT_FALSE(service.waiting_for_native());
    EXPECT_EQ(fs::path(service.prompt_text()), dir_ / "figure.png");

    // A second request while one is open is refused and reported.
    bool second = false;
    service.request(save_request(), [&](const std::string&) { second = true; });
    EXPECT_EQ(service.take_reports().size(), 1u);

    service.set_prompt_text((dir_ / "da").string());
    service.complete_prompt();
    EXPECT_EQ(service.prompt_text(), (dir_ / "data").string() + "/");

    service.set_prompt_text((dir_ / "plot.png").string());
    EXPECT_FALSE(service.submit_prompt());   // exists: asks first
    EXPECT_TRUE(service.prompt_open());
    EXPECT_FALSE(service.prompt_message().empty());
    EXPECT_TRUE(service.submit_prompt());
    EXPECT_FALSE(service.active());
    EXPECT_EQ(chosen, (dir_ / "plot.png").string());
    EXPECT_FALSE(second);

    // Cancel runs no callback.
    chosen.clear();
    service.request(save_request(), [&](const std::string& p) { chosen = p; });
    service.cancel();
    EXPECT_FALSE(service.active());
    EXPECT_TRUE(chosen.empty());
    set_native_dialogs_enabled(was_enabled);
}

#ifdef SPECTRA_USE_IMGUI
// The prompt opens with its path selected: what is typed replaces it.
TEST_F(FileDialogTest, TypingReplacesThePath)
{
    const bool was_enabled = native_dialogs_enabled();
    set_native_dialogs_enabled(false);
    ImGui::CreateContext();
    ImGuiIO& io    = ImGui::GetIO();
    io.DisplaySize = ImVec2(1200.0f, 800.0f);
    io.IniFilename = nullptr;
    ui::ThemeManager theme;
    ui::ThemeManager::set_current(&theme);
    io.Fonts->AddFontDefault();
    unsigned char* pixels = nullptr;
    int            w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    FileDialogService service;
    const auto        frames = [&](int n)
    {
        for (; n > 0; --n)
        {
            ImGui::NewFrame();
            ImGui::Begin("Data Bindings");
            ImGui::Button("Replace file...");
            ImGui::End();
            service.draw();
            ImGui::EndFrame();
        }
    };
    // Typed into and cancelled: the field kept its caret, and the selection of
    // the next time was gone.
    service.request(save_request(), [](const std::string&) {});
    frames(3);
    io.AddInputCharactersUTF8("x");
    frames(2);
    EXPECT_EQ(service.prompt_text(), "x");
    io.AddKeyEvent(ImGuiKey_Escape, true);
    frames(2);
    io.AddKeyEvent(ImGuiKey_Escape, false);
    frames(2);
    ASSERT_FALSE(service.active());

    service.request(save_request(), [](const std::string&) {});
    frames(3);
    io.AddInputCharactersUTF8("new.png");
    frames(3);
    EXPECT_EQ(service.prompt_text(), "new.png");
    service.cancel();
    ImGui::DestroyContext();
    ui::ThemeManager::set_current(nullptr);
    set_native_dialogs_enabled(was_enabled);
}
#endif

// The native dialog asks about the name as typed.  Without an extension that
// is not the file that gets written: "plot" replaced plot.png unasked.
TEST_F(FileDialogTest, ANameWithoutExtensionAsksBeforeReplacing)
{
    const bool was_enabled = native_dialogs_enabled();
    set_native_dialogs_enabled(false);
    FileDialogService service;
    std::string       chosen;
    const auto        accept = [&](const std::string& p) { chosen = p; };

    service.request(save_request(), accept);
    service.accept_native((dir_ / "plot").string());
    EXPECT_EQ(chosen, "");
    ASSERT_TRUE(service.prompt_open());
    EXPECT_EQ(service.prompt_text(), (dir_ / "plot.png").string());
    EXPECT_NE(service.prompt_message().find("already exists"), std::string::npos);
    EXPECT_TRUE(service.submit_prompt());
    EXPECT_EQ(chosen, (dir_ / "plot.png").string());

    // A new name is completed without a question.
    service.request(save_request(), accept);
    service.accept_native((dir_ / "fresh").string());
    EXPECT_FALSE(service.active());
    EXPECT_EQ(chosen, (dir_ / "fresh.png").string());

    // With its extension the dialog has asked already.
    service.request(save_request(), accept);
    service.accept_native((dir_ / "plot.png").string());
    EXPECT_FALSE(service.active());
    EXPECT_EQ(chosen, (dir_ / "plot.png").string());

    // Opening takes the file as it is.
    FileDialogRequest open = save_request();
    open.kind              = FileDialogRequest::Kind::Open;
    service.request(open, accept);
    service.accept_native((dir_ / "plot").string());
    EXPECT_FALSE(service.active());
    EXPECT_EQ(chosen, (dir_ / "plot").string());
    set_native_dialogs_enabled(was_enabled);
}

// "run_v1.2" was saved as such: without ".png" the Open dialog hides it.
TEST_F(FileDialogTest, ADotInTheNameIsNotAnExtension)
{
    EXPECT_EQ(with_extension("run_v1.2", ".png"), "run_v1.2.png");
    EXPECT_EQ(with_extension("run.PNG", ".png"), "run.PNG");
    EXPECT_EQ(with_extension("a", ".png"), "a.png");

    const auto v = validate_prompt_path(save_request(), "run_v1.2", false);
    EXPECT_TRUE(v.ok) << v.message;
    EXPECT_EQ(fs::path(v.path).filename().string(), "run_v1.2.png");

    // The file that would be replaced is the one with the extension.
    std::ofstream(dir_ / "run_v1.2.png") << "old";
    const bool was_enabled = native_dialogs_enabled();
    set_native_dialogs_enabled(false);
    FileDialogService service;
    std::string       chosen;
    service.request(save_request(), [&](const std::string& p) { chosen = p; });
    service.accept_native((dir_ / "run_v1.2").string());
    EXPECT_EQ(chosen, "");
    EXPECT_TRUE(service.prompt_open());
    service.cancel();
    set_native_dialogs_enabled(was_enabled);
}

TEST_F(FileDialogTest, AFolderCanBeChosen)
{
    FileDialogRequest req;
    req.kind      = FileDialogRequest::Kind::Folder;
    req.start_dir = dir_.string();
    EXPECT_TRUE(has_arg(file_dialog_zenity_args(req), "--directory"));
    EXPECT_TRUE(has_arg(file_dialog_kdialog_args(req), "--getexistingdirectory"));
    const auto v = validate_prompt_path(req, "data", false);
    EXPECT_TRUE(v.ok) << v.message;
    EXPECT_EQ(fs::path(v.path), dir_ / "data");
    EXPECT_FALSE(validate_prompt_path(req, "nope", false).ok);
}

// Windows and macOS: the dialog of the system returns only when it closes,
// and every window stood still until then.
TEST_F(FileDialogTest, ABlockingDialogDoesNotBlockTheCaller)
{
    const bool was_enabled = native_dialogs_enabled();
    set_native_dialogs_enabled(true);
    FileDialogService               service;
    std::promise<std::string>       answer;
    std::shared_future<std::string> answered = answer.get_future().share();
    service.set_blocking_dialog([answered](const FileDialogRequest&) { return answered.get(); });
    service.set_error_sink([](const std::string&, const std::string&) {});

    std::string chosen;
    service.request(save_request(), [&](const std::string& p) { chosen = p; });
    EXPECT_TRUE(service.waiting_for_native());
    service.poll();
    EXPECT_TRUE(service.waiting_for_native());

    // Its window closes: the dialog stays on the screen, and no second one opens.
    service.cancel();
    EXPECT_FALSE(service.active());
    service.request(save_request(), [&](const std::string& p) { chosen = p; });
    EXPECT_FALSE(service.active());

    answer.set_value((dir_ / "late.png").string());
    const auto until = [&](auto done)
    {
        for (int i = 0; i < 500 && !done(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return done();
    };
    // The late answer belongs to the cancelled request; asking works again.
    EXPECT_TRUE(until(
        [&]()
        {
            if (!service.active())
                service.request(save_request(), [&](const std::string& p) { chosen = p; });
            return service.active();
        }));
    EXPECT_EQ(chosen, "");
    EXPECT_TRUE(until(
        [&]()
        {
            service.poll();
            return !service.active();
        }));
    EXPECT_EQ(chosen, (dir_ / "late.png").string());
    set_native_dialogs_enabled(was_enabled);
}

#ifdef __linux__
// QA S1-R4: what a helper that cannot start writes (GTK warnings, library
// paths) is for the log; the toast says it failed and what to do.
TEST_F(FileDialogTest, TheOutputOfAFailedHelperGoesToTheLogOnly)
{
    const fs::path bin = dir_ / "bin";
    fs::create_directories(bin);
    std::ofstream(bin / "zenity")
        << "#!/bin/sh\necho 'Gtk-WARNING **: cannot open display' >&2\nexit 3\n";
    fs::permissions(bin / "zenity", fs::perms::owner_all);
    const std::string path = std::getenv("PATH") ? std::getenv("PATH") : "";
    ::setenv("PATH", bin.c_str(), 1);
    ::setenv("SPECTRA_FILE_DIALOG", "zenity", 1);
    const bool was_enabled = native_dialogs_enabled();
    set_native_dialogs_enabled(true);
    std::string logged;
    const auto  sink =
        Logger::instance().add_sink([&](const Logger::LogEntry& e) { logged += e.message + "\n"; });

    FileDialogService service;
    service.request(save_request(), [](const std::string&) {});
    for (int i = 0; i < 400 && !service.prompt_open(); ++i)
    {
        service.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const auto reports = service.take_reports();

    Logger::instance().remove_sink(sink);
    set_native_dialogs_enabled(was_enabled);
    ::unsetenv("SPECTRA_FILE_DIALOG");
    ::setenv("PATH", path.c_str(), 1);

    ASSERT_EQ(reports.size(), 1u);
    EXPECT_EQ(reports[0].first, "The native file dialog failed");
    EXPECT_EQ(reports[0].second, "zenity exited with code 3. Type the path instead.");
    EXPECT_NE(logged.find("cannot open display"), std::string::npos) << logged;
}
#endif

#ifdef SPECTRA_USE_IMGUI
// The callback of a request belongs to the window that made it: it must not
// run after the window closed, nor keep other windows from asking.
TEST_F(FileDialogTest, AClosingWindowTakesItsRequestAlong)
{
    const bool was_enabled = native_dialogs_enabled();
    set_native_dialogs_enabled(false);
    ImGuiContext* before = ImGui::GetCurrentContext();
    ImGuiContext* a      = ImGui::CreateContext();
    ImGuiContext* b      = ImGui::CreateContext();

    FileDialogService service;
    std::string       chosen;
    ImGui::SetCurrentContext(a);
    service.request(save_request(), [&](const std::string& p) { chosen = "a:" + p; });

    service.cancel_for_context(b);   // another window closes
    EXPECT_TRUE(service.active());
    service.cancel_for_context(a);
    EXPECT_FALSE(service.active());
    EXPECT_EQ(chosen, "");

    ImGui::SetCurrentContext(b);
    service.request(save_request(), [&](const std::string& p) { chosen = "b:" + p; });
    EXPECT_TRUE(service.take_reports().empty());
    service.set_prompt_text((dir_ / "new.png").string());
    EXPECT_TRUE(service.submit_prompt());
    EXPECT_EQ(chosen, "b:" + (dir_ / "new.png").string());

    ImGui::DestroyContext(a);
    ImGui::DestroyContext(b);
    ImGui::SetCurrentContext(before);
    set_native_dialogs_enabled(was_enabled);
}
#endif
