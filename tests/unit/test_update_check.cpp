// Help > Check for Updates, and the check the Spectra app makes once a day.

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <spectra/app.hpp>
#include <string>
#include <thread>
#include <utility>

#include "ui/app/update_check.hpp"
#include "ui/overlay/toast_queue.hpp"
#include "ui/settings/settings_store.hpp"

using namespace spectra;
using ui::ToastKind;
using ui::settings::SettingsStore;

namespace
{

std::string answer(const std::string& tag)
{
    return "HTTP/1.1 302 Found\r\n"
           "Server: github.com\r\n"
           "Location: https://github.com/danlil240/Spectra/releases/tag/"
           + tag + "\r\n\r\n";
}

int64_t now_s()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// The request runs on a thread of its own.
void wait_for_result(const UpdateCheck& check, const ui::ToastQueue& toasts)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!check.has_result(toasts) && std::chrono::steady_clock::now() < end)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    ASSERT_TRUE(check.has_result(toasts));
}

// Settings in a file of the test.
class UpdateCheckTest : public ::testing::Test
{
   protected:
    void SetUp() override
    {
        path_ = std::filesystem::temp_directory_path()
                / (std::string("spectra_update_check_")
                   + ::testing::UnitTest::GetInstance()->current_test_info()->name() + ".json");
        std::filesystem::remove(path_);
        ASSERT_TRUE(std::as_const(store_).save(path_.string()));
        ASSERT_TRUE(store_.load(path_.string()));
    }
    void TearDown() override { std::filesystem::remove(path_); }

    int64_t saved_time() const
    {
        SettingsStore file;
        file.load(path_.string());
        return file.data().updates_checked_at;
    }

    std::filesystem::path path_;
    SettingsStore         store_;
    ui::ToastQueue        toasts_;
};

}   // namespace

// ─── The answer of GitHub ────────────────────────────────────────────────────

TEST(LatestRelease, IsTheTagThatGitHubRedirectsTo)
{
    EXPECT_EQ(latest_release(answer("v0.10.2")), "0.10.2");
}

TEST(LatestRelease, IsReadFromTheOutputOfWgetToo)
{
    EXPECT_EQ(
        latest_release("Spider mode enabled.\n  HTTP/1.1 302 Found\n"
                       "  Location: https://github.com/danlil240/Spectra/releases/tag/v0.9.1\n"
                       "Location: https://github.com/danlil240/Spectra/releases/tag/v0.9.1 "
                       "[following]\n"),
        "0.9.1");
    EXPECT_EQ(latest_release("location: https://github.com/danlil240/Spectra/releases/tag/v1.0.0"),
              "1.0.0");
}

TEST(LatestRelease, IsEmptyWithoutAVersion)
{
    EXPECT_EQ(latest_release(""), "");
    EXPECT_EQ(latest_release("HTTP/1.1 200 OK\r\n\r\n"), "");
    // The sign-in page of a public network.
    EXPECT_EQ(latest_release("HTTP/1.1 302 Found\r\nLocation: http://hotel.example/login\r\n"), "");
    // It is shown to the user and becomes part of a link.
    for (const char* tag : {"nightly", "v1.2", "v1.2.3.4", "v1.2.3-rc1", "v1..3", "v1.2.3;ls", "v"})
        EXPECT_EQ(latest_release(answer(tag)), "") << tag;
    EXPECT_EQ(latest_release(answer("v99999999999999999999.0.0")), "");
}

TEST(NewerVersion, ComparesNumbersNotText)
{
    EXPECT_TRUE(is_newer_version("0.10.0", "0.9.1"));
    EXPECT_TRUE(is_newer_version("1.0.0", "0.99.99"));
    EXPECT_TRUE(is_newer_version("0.9.2", "0.9.1"));
    EXPECT_FALSE(is_newer_version("0.9.1", "0.9.1"));
    EXPECT_FALSE(is_newer_version("0.9.1", "0.10.0"));   // built from the source
}

// ─── When ────────────────────────────────────────────────────────────────────

TEST(UpdateCheckDue, OnceADay)
{
    constexpr int64_t day = 24 * 60 * 60;
    constexpr int64_t now = 1'800'000'000;
    EXPECT_TRUE(update_check_due(now, 0));   // never checked
    EXPECT_FALSE(update_check_due(now, now));
    EXPECT_FALSE(update_check_due(now, now - day + 1));
    EXPECT_TRUE(update_check_due(now, now - day));
    // The clock was wrong then: not "never again".
    EXPECT_TRUE(update_check_due(now, now + 10 * day));
}

TEST(UpdateCheckDue, ProgramsThatUseTheLibraryDoNotCheck)
{
    EXPECT_FALSE(AppConfig{}.check_for_updates);
}

// ─── How to update ───────────────────────────────────────────────────────────

TEST(UpdateCommand, FitsTheInstallation)
{
    EXPECT_EQ(update_command("/usr/bin/spectra", true),
              "sudo apt update && sudo apt install spectra");
    EXPECT_EQ(
        update_command("/home/me/venv/lib/python3.12/site-packages/spectra/_bin/spectra", true),
        "pip install -U spectra-plot");
    // Downloaded, or built from the source: the release page has the files.
    EXPECT_EQ(update_command("/usr/bin/spectra", false), "");
    EXPECT_EQ(update_command("/tmp/.mount_spectra/usr/bin/spectra", true), "");
    EXPECT_EQ(update_command("/usr/local/bin/spectra", true), "");
    EXPECT_EQ(update_command("/home/me/Spectra/build/spectra", true), "");
}

// ─── What the user sees ──────────────────────────────────────────────────────

TEST_F(UpdateCheckTest, ANewReleaseIsShownUntilDismissed)
{
    UpdateCheck check([] { return answer("v0.10.0"); }, "0.9.1");
    check.start_if_due(store_);
    wait_for_result(check, toasts_);
    check.report(toasts_, &store_);

    ASSERT_EQ(toasts_.size(), 1u);
    const ui::Toast& toast = toasts_.toasts().front();
    EXPECT_EQ(toast.title, "Spectra 0.10.0 is available");
    EXPECT_NE(toast.detail.find("0.9.1"), std::string::npos) << toast.detail;
    EXPECT_EQ(toast.action_label, "Release Page");
    EXPECT_TRUE(toast.action);
    EXPECT_EQ(toast.lifetime, 0.0f);
    EXPECT_FALSE(check.has_result(toasts_));   // told once
}

TEST_F(UpdateCheckTest, TheDailyCheckIsSilentWithoutNews)
{
    for (const std::string& headers : {answer("v0.9.1"), answer("v0.9.0"), std::string()})
    {
        store_.data_mut().updates_checked_at = 0;
        UpdateCheck check([&] { return headers; }, "0.9.1");
        check.start_if_due(store_);
        wait_for_result(check, toasts_);
        check.report(toasts_, &store_);
        EXPECT_TRUE(toasts_.empty()) << headers;
    }
}

TEST_F(UpdateCheckTest, TheUserWhoAsksGetsAnAnswer)
{
    UpdateCheck current([] { return answer("v0.9.1"); }, "0.9.1");
    current.start_asked(toasts_);
    ASSERT_EQ(toasts_.size(), 1u);
    EXPECT_EQ(toasts_.toasts().back().title, "Checking for updates...");
    wait_for_result(current, toasts_);
    current.report(toasts_, &store_);
    ASSERT_EQ(toasts_.size(), 1u);
    EXPECT_EQ(toasts_.toasts().back().title, "Spectra is up to date");
    EXPECT_GT(toasts_.toasts().back().lifetime, 0.0f);

    toasts_.clear();
    UpdateCheck offline([] { return std::string(); }, "0.9.1");
    offline.start_asked(toasts_);
    wait_for_result(offline, toasts_);
    offline.report(toasts_, &store_);
    ASSERT_EQ(toasts_.size(), 1u);
    EXPECT_EQ(toasts_.toasts().back().title, "Could not check for updates");
    EXPECT_EQ(toasts_.toasts().back().kind, ToastKind::Warning);
}

TEST_F(UpdateCheckTest, AskingDuringTheDailyCheckSendsOneRequest)
{
    std::atomic<int>  requests{0};
    std::atomic<bool> go{false};
    UpdateCheck       check(
        [&]
        {
            ++requests;
            while (!go)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return answer("v0.9.1");
        },
        "0.9.1");
    check.start_if_due(store_);
    check.start_asked(toasts_);
    EXPECT_FALSE(check.has_result(toasts_));
    check.report(toasts_, &store_);   // nothing yet
    EXPECT_EQ(toasts_.toasts().back().title, "Checking for updates...");
    go = true;
    wait_for_result(check, toasts_);
    check.report(toasts_, &store_);
    EXPECT_EQ(toasts_.toasts().back().title, "Spectra is up to date");
    EXPECT_EQ(requests, 1);
}

// Each window has its own messages, and all of them call report().
TEST_F(UpdateCheckTest, TheWindowsThatAskedGetTheAnswer)
{
    ui::ToastQueue    other, second;
    std::atomic<bool> go{false};
    UpdateCheck       check(
        [&]
        {
            while (!go)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return answer("v0.9.1");
        },
        "0.9.1");
    check.start_asked(toasts_);
    check.start_asked(second);
    go = true;
    wait_for_result(check, toasts_);
    check.report(other, &store_);
    check.report(toasts_, &store_);
    check.report(second, &store_);
    EXPECT_TRUE(other.empty());
    for (const ui::ToastQueue* asked : {&toasts_, &second})
    {
        ASSERT_EQ(asked->size(), 1u);
        EXPECT_EQ(asked->toasts().back().title, "Spectra is up to date");
    }
}

TEST_F(UpdateCheckTest, AWindowThatClosedBeforeTheAnswerIsNoObstacle)
{
    std::atomic<int> requests{0};
    UpdateCheck      check(
        [&]
        {
            ++requests;
            return answer("v0.9.1");
        },
        "0.9.1");
    auto closed = std::make_unique<ui::ToastQueue>();
    check.start_asked(*closed);
    wait_for_result(check, *closed);
    EXPECT_FALSE(check.has_result(toasts_));   // nothing to draw a frame for
    closed.reset();

    check.start_asked(toasts_);
    wait_for_result(check, toasts_);
    check.report(toasts_, &store_);
    EXPECT_EQ(toasts_.toasts().back().title, "Spectra is up to date");
    EXPECT_EQ(requests, 2);
}

// ─── The settings ────────────────────────────────────────────────────────────

TEST_F(UpdateCheckTest, SwitchedOffNothingIsSentButTheUserCanAsk)
{
    std::atomic<int> requests{0};
    UpdateCheck      check(
        [&]
        {
            ++requests;
            return answer("v0.9.1");
        },
        "0.9.1");
    store_.data_mut().check_for_updates = false;
    check.start_if_due(store_);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(requests, 0);
    EXPECT_FALSE(check.has_result(toasts_));

    check.start_asked(toasts_);
    wait_for_result(check, toasts_);
    EXPECT_EQ(requests, 1);
}

TEST_F(UpdateCheckTest, AnAnswerCountsForTheDay)
{
    std::atomic<int> requests{0};
    UpdateCheck      check(
        [&]
        {
            ++requests;
            return answer("v0.9.1");
        },
        "0.9.1");
    const int64_t before = now_s();
    check.start_if_due(store_);
    wait_for_result(check, toasts_);
    check.report(toasts_, &store_);
    EXPECT_GE(saved_time(), before);

    check.start_if_due(store_);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(requests, 1);
}

// Started without a network, Spectra checks the next time.
TEST_F(UpdateCheckTest, NoAnswerDoesNotCount)
{
    UpdateCheck check([] { return std::string(); }, "0.9.1");
    check.start_if_due(store_);
    wait_for_result(check, toasts_);
    check.report(toasts_, &store_);
    EXPECT_EQ(saved_time(), 0);
}

// The user did not change a setting: a folder that cannot be written is not news.
TEST_F(UpdateCheckTest, ATimeThatCannotBeSavedIsNoError)
{
    const auto folder = std::filesystem::path(path_).replace_extension("d");
    std::filesystem::remove_all(folder);
    std::filesystem::create_directory(folder);
    std::filesystem::copy_file(path_, folder / "settings.json");
    SettingsStore store;
    ASSERT_TRUE(store.load((folder / "settings.json").string()));
    std::filesystem::remove_all(folder);
    std::ofstream(folder) << "a file where the folder was";

    UpdateCheck check([] { return answer("v0.9.1"); }, "0.9.1");
    check.start_if_due(store);
    wait_for_result(check, toasts_);
    check.report(toasts_, &store);
    EXPECT_EQ(store.take_save_error(), "");
    EXPECT_FALSE(store.save());   // it really could not be saved
    std::filesystem::remove(folder);
}

// Quitting does not wait for a slow network.
TEST(UpdateCheckLifetime, EndsBeforeItsRequest)
{
    auto       go    = std::make_shared<std::atomic<bool>>(false);
    auto       ended = std::make_shared<std::atomic<bool>>(false);
    const auto start = std::chrono::steady_clock::now();
    {
        ui::ToastQueue toasts;
        UpdateCheck    check(
            [go, ended]
            {
                while (!*go)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                *ended = true;
                return answer("v0.9.1");
            },
            "0.9.1");
        check.start_asked(toasts);
    }
    EXPECT_FALSE(*ended);
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(5));
    *go = true;
    while (!*ended)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
