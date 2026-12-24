#include <chrono>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <thread>

#include "ui/workspace/workspace_autosave.hpp"

using namespace spectra;
using namespace std::chrono_literals;

namespace
{

// Build a unique temp path for autosave tests
std::string test_autosave_path(const std::string& suffix = "")
{
    return (std::filesystem::temp_directory_path()
            / ("spectra_autosave_test" + suffix + ".spectra"))
        .string();
}

}   // namespace

// ─── Constructor defaults ─────────────────────────────────────────────────────

TEST(WorkspaceAutosave, DefaultState)
{
    WorkspaceAutosave a;
    EXPECT_FALSE(a.has_unsaved_changes());
    EXPECT_FALSE(a.has_autosave());
    EXPECT_EQ(a.last_saved_path(), "");
    EXPECT_EQ(a.interval(), std::chrono::seconds(60));
    EXPECT_EQ(a.debounce(), std::chrono::seconds(5));
    EXPECT_EQ(a.time_since_last_save(), WorkspaceAutosave::Duration::max());
}

// ─── mark_dirty ───────────────────────────────────────────────────────────────

TEST(WorkspaceAutosave, MarkDirtySetsDirtyFlag)
{
    WorkspaceAutosave a;
    EXPECT_FALSE(a.has_unsaved_changes());
    a.mark_dirty();
    EXPECT_TRUE(a.has_unsaved_changes());
}

// ─── tick does not save before debounce ──────────────────────────────────────

TEST(WorkspaceAutosave, TickDoesNotSaveBeforeDebounce)
{
    std::string       path = test_autosave_path("_nodebounce");
    WorkspaceAutosave a;
    a.set_autosave_path(path);
    a.set_debounce(std::chrono::seconds(60));   // very long debounce
    a.set_serialize_fn([] { return R"({"test":true})"; });

    a.mark_dirty();
    a.tick();   // debounce not expired

    EXPECT_FALSE(std::filesystem::exists(path));
    EXPECT_TRUE(a.has_unsaved_changes());
}

// ─── save_now writes file ─────────────────────────────────────────────────────

class AutosaveSaveTest : public ::testing::Test
{
   protected:
    std::string path_;

    void SetUp() override { path_ = test_autosave_path("_savenow"); }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }
};

TEST_F(AutosaveSaveTest, SaveNowWritesFile)
{
    WorkspaceAutosave a;
    a.set_autosave_path(path_);
    a.set_serialize_fn([] { return R"({"saved":true})"; });

    a.mark_dirty();
    bool ok = a.save_now();

    EXPECT_TRUE(ok);
    EXPECT_TRUE(std::filesystem::exists(path_));
    EXPECT_FALSE(a.has_unsaved_changes());
}

TEST_F(AutosaveSaveTest, SaveNowMarksNotDirty)
{
    WorkspaceAutosave a;
    a.set_autosave_path(path_);
    a.set_serialize_fn([] { return "{}"; });

    a.mark_dirty();
    EXPECT_TRUE(a.has_unsaved_changes());
    a.save_now();
    EXPECT_FALSE(a.has_unsaved_changes());
}

TEST_F(AutosaveSaveTest, LastSavedPathAfterSave)
{
    WorkspaceAutosave a;
    a.set_autosave_path(path_);
    a.set_serialize_fn([] { return "{}"; });
    a.save_now();

    EXPECT_EQ(a.last_saved_path(), path_);
}

TEST_F(AutosaveSaveTest, TimeSinceLastSaveAfterSave)
{
    WorkspaceAutosave a;
    a.set_autosave_path(path_);
    a.set_serialize_fn([] { return "{}"; });
    a.save_now();

    // Should be a very small duration right after saving
    EXPECT_LT(a.time_since_last_save(), std::chrono::seconds(5));
}

// What an autosave holds is what there was when it began, not when the file was written.
TEST_F(AutosaveSaveTest, SavedSinceMeansFromTheBeginning)
{
    WorkspaceAutosave a;
    a.set_autosave_path(path_);
    const auto before = WorkspaceAutosave::Clock::now();
    EXPECT_FALSE(a.saved_since(WorkspaceAutosave::TimePoint{}));   // nothing saved yet

    a.begin();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    const auto between = WorkspaceAutosave::Clock::now();
    EXPECT_FALSE(a.saved_since(before));
    a.finish(true);
    EXPECT_TRUE(a.saved_since(before));
    EXPECT_FALSE(a.saved_since(between));
}

TEST_F(AutosaveSaveTest, SaveNowWithoutSerializeFn)
{
    WorkspaceAutosave a;
    a.set_autosave_path(path_);
    // No serialize_fn set
    bool ok = a.save_now();
    EXPECT_FALSE(ok);
}

// ─── has_autosave ─────────────────────────────────────────────────────────────

TEST_F(AutosaveSaveTest, HasAutosaveAfterSave)
{
    WorkspaceAutosave a;
    a.set_autosave_path(path_);
    a.set_serialize_fn([] { return "{}"; });

    EXPECT_FALSE(a.has_autosave());
    a.save_now();
    EXPECT_TRUE(a.has_autosave());
}

// ─── autosave_is_newer_than ───────────────────────────────────────────────────

class AutosaveNewerTest : public ::testing::Test
{
   protected:
    std::string autosave_path_;
    std::string reference_path_;

    void SetUp() override
    {
        autosave_path_  = test_autosave_path("_newer_auto");
        reference_path_ = test_autosave_path("_newer_ref");
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove(autosave_path_, ec);
        std::filesystem::remove(reference_path_, ec);
    }
};

TEST_F(AutosaveNewerTest, ReturnsFalseWhenNoAutosave)
{
    WorkspaceAutosave a;
    a.set_autosave_path(autosave_path_);
    EXPECT_FALSE(a.autosave_is_newer_than(reference_path_));
}

TEST_F(AutosaveNewerTest, ReturnsTrueWhenReferenceDoesNotExist)
{
    WorkspaceAutosave a;
    a.set_autosave_path(autosave_path_);
    a.set_serialize_fn([] { return "{}"; });
    a.save_now();

    // Reference file does not exist → autosave is "newer"
    EXPECT_TRUE(a.autosave_is_newer_than(reference_path_));
}

TEST_F(AutosaveNewerTest, ComparesTimestampsCorrectly)
{
    // Create reference file first
    {
        std::ofstream f(reference_path_);
        f << "old";
    }

    // Small sleep so filesystem timestamps differ
    std::this_thread::sleep_for(10ms);

    WorkspaceAutosave a;
    a.set_autosave_path(autosave_path_);
    a.set_serialize_fn([] { return "{}"; });
    a.save_now();

    EXPECT_TRUE(a.autosave_is_newer_than(reference_path_));
}

// ─── tick with short debounce/interval saves ─────────────────────────────────

class AutosaveTickTest : public ::testing::Test
{
   protected:
    std::string path_;

    void SetUp() override { path_ = test_autosave_path("_tick"); }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }
};

TEST_F(AutosaveTickTest, TickSavesAfterDebounce)
{
    WorkspaceAutosave a;
    a.set_autosave_path(path_);
    a.set_debounce(std::chrono::milliseconds(0));
    a.set_interval(std::chrono::milliseconds(0));
    a.set_serialize_fn([] { return R"({"tick":true})"; });

    a.mark_dirty();
    a.tick();

    EXPECT_TRUE(std::filesystem::exists(path_));
    EXPECT_FALSE(a.has_unsaved_changes());
}

// A folder that cannot be written must not cost an encode on every frame.
TEST_F(AutosaveTickTest, AFailedTryWaitsForTheNextInterval)
{
    WorkspaceAutosave a;
    const auto        blocker = std::filesystem::path(path_ + ".file");
    std::ofstream(blocker) << "not a folder";
    a.set_autosave_path((blocker / "autosave.spectra").string());
    a.set_debounce(std::chrono::milliseconds(0));
    a.set_interval(std::chrono::seconds(60));
    int encoded = 0;
    a.set_serialize_fn(
        [&]
        {
            ++encoded;
            return std::string("{}");
        });
    // The folder check comes before the encode, so count the tries that fail
    // later as well: a serializer that throws.
    WorkspaceAutosave b;
    b.set_autosave_path(path_);
    b.set_debounce(std::chrono::milliseconds(0));
    b.set_interval(std::chrono::seconds(60));
    b.set_serialize_fn(
        [&]() -> std::string
        {
            ++encoded;
            throw std::runtime_error("cannot be encoded");
        });

    a.mark_dirty();
    b.mark_dirty();
    for (int i = 0; i < 20; ++i)
    {
        a.tick();
        b.tick();
    }
    EXPECT_EQ(encoded, 1);
    EXPECT_TRUE(b.has_unsaved_changes());
    EXPECT_EQ(b.time_since_last_save(), WorkspaceAutosave::Duration::max());
    std::filesystem::remove(blocker);
}

#ifdef __linux__
// /dev/full takes the open and refuses the bytes, like a full disk.
TEST_F(AutosaveTickTest, AFullDiskKeepsTheLastGoodCopy)
{
    WorkspaceAutosave a;
    a.set_autosave_path(path_);
    a.set_serialize_fn([] { return std::string("good"); });
    ASSERT_TRUE(a.save_now());

    std::filesystem::create_symlink("/dev/full", path_ + ".tmp");
    a.set_serialize_fn([] { return std::string("newer"); });
    EXPECT_FALSE(a.save_now());

    ASSERT_FALSE(std::filesystem::is_symlink(path_));
    std::string   text;
    std::ifstream in(path_);
    in >> text;
    EXPECT_EQ(text, "good");
    std::error_code ec;
    std::filesystem::remove(path_ + ".tmp", ec);
}
#endif

// Changes that never pause (a slider held down, a script) must not hold the
// autosave back for ever.
TEST_F(AutosaveTickTest, ChangesWithoutAPauseAreSavedToo)
{
    WorkspaceAutosave a;
    a.set_autosave_path(path_);
    a.set_debounce(std::chrono::milliseconds(200));
    a.set_interval(std::chrono::milliseconds(300));
    a.set_serialize_fn([] { return "{}"; });

    const auto start = std::chrono::steady_clock::now();
    while (!std::filesystem::exists(path_)
           && std::chrono::steady_clock::now() - start < std::chrono::seconds(2))
    {
        a.mark_dirty();
        a.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(std::filesystem::exists(path_));
    EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(200));
}

// ─── default_autosave_path ────────────────────────────────────────────────────

TEST(WorkspaceAutosave, DefaultAutosavePath)
{
    std::string path = WorkspaceAutosave::default_autosave_path();
    EXPECT_FALSE(path.empty());
    EXPECT_NE(path.find("autosave.spectra"), std::string::npos);
}
