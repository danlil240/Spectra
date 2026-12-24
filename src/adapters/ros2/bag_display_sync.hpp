#pragma once

// BagDisplaySync — replay bag messages into TF + 3D displays at the playhead.
//
// Used in bag mode so LaserScan, Path, Pose, and TF views match plot scrub time.

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "bag_reader.hpp"
#include "display/display_plugin.hpp"
#include "tf/tf_buffer.hpp"

namespace spectra::adapters::ros2
{

class BagDisplaySync
{
   public:
    BagDisplaySync() = default;

    // Opens the bag and reads its metadata only; no message is read until the
    // first sync_to_playhead() that needs one.
    bool open(const std::string& bag_path);
    // The same with a reader that has `bag_path` open already.
    void        open(BagReader&& reader, const std::string& bag_path);
    void        close();
    bool        is_open() const noexcept { return open_; }
    std::string bag_path() const { return bag_path_; }

    // Feed messages with bag_time <= playhead_sec into tf_buffer and the
    // enabled displays.
    //   - Playhead moved forward: only (previous playhead, playhead] is read.
    //   - Playhead moved backward, or the set of enabled displays changed:
    //     the TF buffer and the displays are reset and the bag is read from
    //     the start up to the playhead.
    //   - Playhead unchanged: nothing happens.
    //   - No enabled display and tf_consumer == false: nothing happens and the
    //     sync state is left as it was.
    //   - With a frame budget a call ends when it is used up; the next calls go
    //     on from there, also with the same playhead, until behind() is false.
    // The reader only reads /tf and the topics of enabled displays. /tf_static
    // is read once per open() and re-applied after every reset.
    void sync_to_playhead(double                      playhead_sec,
                          int64_t                     bag_start_time_ns,
                          TfBuffer&                   tf_buffer,
                          std::vector<DisplayPlugin*> displays,
                          bool                        tf_consumer = true);

    // How long one sync_to_playhead() may read (at least one message); unlimited
    // by default.
    void set_frame_budget(std::chrono::nanoseconds budget) { frame_budget_ = budget; }
    // The displays do not show the playhead of the last sync yet.
    bool behind() const noexcept { return behind_; }

    // Clear the TF buffer and the displays and make the next sync start from
    // the beginning of the bag. Does not touch the reader.
    void reset_playback_state(TfBuffer& tf_buffer, std::vector<DisplayPlugin*>& displays);

    // Counters (tests and diagnostics).
    // Messages read from the bag by sync_to_playhead() (the /tf_static read is
    // counted separately).
    uint64_t sync_messages_read() const noexcept { return sync_messages_read_; }
    // Messages read by the one-time filtered /tf_static read.
    uint64_t static_messages_read() const noexcept { return static_messages_read_; }
    // Times the bag file was opened by this object since construction.
    uint64_t reader_open_count() const noexcept { return reader_.open_count(); }
    // Resets from the start of the bag (backward seek or changed display set).
    uint64_t resync_count() const noexcept { return resync_count_; }
    // Static transforms currently cached.
    size_t static_transform_count() const noexcept { return static_tf_cache_.size(); }

   private:
    struct SyncKey
    {
        std::vector<const DisplayPlugin*> displays;   // enabled displays, sorted
        std::vector<std::string>          topics;     // reader filter, sorted

        bool operator==(const SyncKey& other) const
        {
            return displays == other.displays && topics == other.topics;
        }
    };

    void load_static_transforms();
    void restart_from_beginning(TfBuffer& tf_buffer, std::vector<DisplayPlugin*>& displays);
    void process_message(const BagMessage&            msg,
                         TfBuffer&                    tf_buffer,
                         std::vector<DisplayPlugin*>& displays);

    BagReader                   reader_;
    bool                        open_{false};
    std::string                 bag_path_;
    std::vector<TransformStamp> static_tf_cache_;
    bool                        static_loaded_{false};

    // Where the feed stands. synced_ is false until the first read after open()
    // or reset; last_playhead_sec_ is the time the displays reflect, which is
    // before the playhead while behind_.
    bool                      synced_{false};
    bool                      behind_{false};
    std::chrono::nanoseconds  frame_budget_{std::chrono::nanoseconds::max()};
    SyncKey                   key_;
    double                    last_playhead_sec_{0.0};
    std::optional<BagMessage> lookahead_;

    uint64_t sync_messages_read_{0};
    uint64_t static_messages_read_{0};
    uint64_t resync_count_{0};
};

}   // namespace spectra::adapters::ros2
