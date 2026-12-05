// File types that plugins open (File > Open, drag and drop, command line).

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <vector>

#include "ui/app/file_open_handlers.hpp"

using spectra::FileOpenHandlers;

namespace
{
struct Calls
{
    std::vector<std::string> paths;
    FileOpenHandlers::Fn     fn(bool result = true)
    {
        return [this, result](uint32_t, const std::string& path)
        {
            paths.push_back(path);
            return result;
        };
    }
};
}   // namespace

TEST(FileOpenHandlers, MatchByExtensionCaseInsensitive)
{
    FileOpenHandlers handlers;
    Calls            calls;
    handlers.add({"db3"}, false, calls.fn());

    EXPECT_TRUE(handlers.handles("/bags/run.DB3"));
    EXPECT_TRUE(handlers.open(1, "/bags/run.DB3"));
    ASSERT_EQ(calls.paths.size(), 1u);
    EXPECT_EQ(calls.paths[0], "/bags/run.DB3");
}

TEST(FileOpenHandlers, UnknownFileFallsThrough)
{
    FileOpenHandlers handlers;
    Calls            calls;
    handlers.add({"db3"}, false, calls.fn());

    EXPECT_FALSE(handlers.handles("/data/run.csv"));
    EXPECT_FALSE(handlers.open(1, "/data/run.csv"));
    EXPECT_FALSE(handlers.handles("/data/noext"));
    EXPECT_TRUE(calls.paths.empty());
}

TEST(FileOpenHandlers, DirectoriesOnlyWhenAsked)
{
    const auto dir = std::filesystem::temp_directory_path() / "spectra_file_open_handlers_dir";
    std::filesystem::create_directories(dir);

    FileOpenHandlers handlers;
    Calls            files;
    handlers.add({"db3"}, false, files.fn());
    EXPECT_FALSE(handlers.handles(dir.string()));

    Calls      dirs;
    const auto id = handlers.add({}, true, dirs.fn());
    EXPECT_TRUE(handlers.handles(dir.string()));
    EXPECT_TRUE(handlers.open(2, dir.string()));
    EXPECT_EQ(dirs.paths.size(), 1u);
    EXPECT_TRUE(files.paths.empty());

    handlers.remove(id);
    EXPECT_FALSE(handlers.handles(dir.string()));
    std::filesystem::remove_all(dir);
}

TEST(FileOpenHandlers, RemovedHandlerIsNotCalled)
{
    FileOpenHandlers handlers;
    Calls            calls;
    const auto       id = handlers.add({"db3"}, false, calls.fn());
    EXPECT_TRUE(handlers.remove(id));
    EXPECT_FALSE(handlers.remove(id));
    EXPECT_FALSE(handlers.open(1, "a.db3"));
    EXPECT_TRUE(calls.paths.empty());
}

TEST(FileOpenHandlers, LaterHandlerWins)
{
    FileOpenHandlers handlers;
    Calls            first, second;
    handlers.add({"mcap"}, false, first.fn());
    handlers.add({"mcap", "db3"}, false, second.fn());

    EXPECT_TRUE(handlers.open(1, "x.mcap"));
    EXPECT_TRUE(first.paths.empty());
    EXPECT_EQ(second.paths.size(), 1u);
}

// A handler that declines (returns false) lets the app open the file itself.
TEST(FileOpenHandlers, DecliningHandlerFallsThrough)
{
    FileOpenHandlers handlers;
    Calls            calls;
    handlers.add({"mcap"}, false, calls.fn(false));
    EXPECT_FALSE(handlers.open(1, "x.mcap"));
    EXPECT_EQ(calls.paths.size(), 1u);
}
