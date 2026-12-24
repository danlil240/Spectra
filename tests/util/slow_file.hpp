#pragma once

// A file that nobody can open until release(), for tests of code that must not wait for
// a slow disk.  Linux and macOS: it is a named pipe.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

// Whether ROS 2 can read .mcap bags here: an extra package on Humble.  Without it a slow
// .mcap file is refused at once, unopened.
inline bool ros_reads_mcap()
{
    const char*        prefixes = std::getenv("AMENT_PREFIX_PATH");
    std::istringstream list(prefixes ? prefixes : "");
    for (std::string prefix; std::getline(list, prefix, ':');)
        if (std::filesystem::exists(
                prefix + "/share/ament_index/resource_index/packages/rosbag2_storage_mcap"))
            return true;
    return false;
}

class SlowFile
{
   public:
    explicit SlowFile(std::string path) : path_(std::move(path))
    {
        ok_ = mkfifo(path_.c_str(), 0600) == 0;
    }
    ~SlowFile()
    {
        release();
        // Until the last one that opened it has seen that it is empty.
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        stop_ = true;
        if (releaser_.joinable())
            releaser_.join();
        std::remove(path_.c_str());
    }
    SlowFile(const SlowFile&)            = delete;
    SlowFile& operator=(const SlowFile&) = delete;

    bool               ok() const { return ok_; }
    const std::string& path() const { return path_; }

    // From now on it opens at once, and is empty.
    void release()
    {
        if (releaser_.joinable())
            return;
        releaser_ = std::thread(
            [this]
            {
                while (!stop_)
                {
                    const int fd = ::open(path_.c_str(), O_WRONLY | O_NONBLOCK);
                    if (fd >= 0)
                        ::close(fd);
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            });
    }

   private:
    std::string       path_;
    bool              ok_ = false;
    std::atomic<bool> stop_{false};
    std::thread       releaser_;
};
