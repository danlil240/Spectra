#pragma once

// The storage files of a rosbag2 bag: whether one is cut off, and bags whose files or
// messages are compressed (ros2 bag record --compression-mode file|message).

#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

namespace rosbag2_storage
{
struct BagMetadata;
struct SerializedBagMessage;
}   // namespace rosbag2_storage

namespace spectra::adapters::ros2
{

// rosbag2 loads its plugins (sqlite3, mcap, zstd) through class_loader when a reader opens and
// unloads them when the reader goes away.  The UI, the series loader and the player's scan
// thread each open bags, and two of those at once failed with "Unable to load plugin
// 'sqlite3'".  Every create, open and destroy of a rosbag2 reader takes this lock.
std::mutex& rosbag2_plugin_mutex();

// The end of a .mcap or .db3 file is missing: the recording crashed or still runs, the disk
// was full, or a copy was broken off.
bool is_cut_off(const std::filesystem::path& storage_file);

// Names the first file of a bag (a folder or one storage file) that is cut off; empty when
// none is.
std::string cut_off_text(const std::string& bag_path);

// The compression format of a bag whose messages are compressed one by one; else empty.
std::string message_compression(const rosbag2_storage::BagMetadata& metadata,
                                const std::string&                  bag_path);

// Unpacks what `ros2 bag record --compression-format <format>` packed.  The constructor and
// both calls throw std::runtime_error, also when Spectra was built without
// rosbag2_compression.
class BagUnpacker
{
   public:
    explicit BagUnpacker(const std::string& format);
    ~BagUnpacker();

    BagUnpacker(const BagUnpacker&)            = delete;
    BagUnpacker& operator=(const BagUnpacker&) = delete;

    void unpack(rosbag2_storage::SerializedBagMessage& message);
    // Into `folder`, without the last extension of `file`.
    void unpack_file(const std::filesystem::path& file, const std::filesystem::path& folder);

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// A bag with compressed files, unpacked in a folder under the temp directory (TMPDIR).  All
// who read the same bag share it, and the last one deletes it.
class UnpackedBag
{
   public:
    // Null when the files of `bag_path` are not compressed.  Takes as long as unpacking does;
    // throws std::exception when that fails.
    static std::shared_ptr<UnpackedBag> of(const std::string& bag_path);

    ~UnpackedBag();

    UnpackedBag(const UnpackedBag&)            = delete;
    UnpackedBag& operator=(const UnpackedBag&) = delete;

    // What to open instead.
    const std::string& path() const { return path_; }

   private:
    UnpackedBag() = default;

    std::filesystem::path folder_;
    std::string           path_;
};

}   // namespace spectra::adapters::ros2
