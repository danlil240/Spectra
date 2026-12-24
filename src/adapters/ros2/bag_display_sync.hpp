#pragma once

// BagDisplaySync — replay bag messages into TF + 3D displays at the playhead.
//
// Used in bag mode so LaserScan, Path, Pose, and TF views match plot scrub time.

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "bag_feed.hpp"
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
    bool        is_open() const noexcept { return feed_.is_open(); }
    std::string bag_path() const { return bag_path_; }

    // Feed messages with bag_time <= playhead_sec into tf_buffer and the
    // enabled displays.
    //   - Playhead moved forward: only (previous playhead, playhead] is read.
    //   - Playhead moved backward or far ahead, or the set of enabled displays
    //     changed: the TF buffer and the displays are cleared and get what they
    //     need to know at the playhead: the transforms that the TF buffer would
    //     hold, the last message of each display's topics, and more of it where
    //     playback_history_ns() asks for it.
    //   - Playhead unchanged: nothing happens.
    //   - No enabled display and tf_consumer == false: nothing happens and the
    //     sync state is left as it was.
    //   - The bag is read ahead on a thread of its own.  With a frame budget a call
    //     ends when it is used up, or when the reader is not that far; the next calls
    //     go on from there, also with the same playhead, until behind() is false.
    // The reader only reads /tf and the topics of enabled displays. /tf_static
    // is read once per open() and re-applied after every jump.
    void sync_to_playhead(double                      playhead_sec,
                          int64_t                     bag_start_time_ns,
                          TfBuffer&                   tf_buffer,
                          std::vector<DisplayPlugin*> displays,
                          bool                        tf_consumer = true);

    // How long one sync_to_playhead() may take (at least one message); unlimited, with
    // waiting for the reader, by default.
    void set_frame_budget(std::chrono::nanoseconds budget) { frame_budget_ = budget; }
    // The displays do not show the playhead of the last sync yet.
    bool behind() const noexcept { return behind_; }
    // The bag time that the displays show.
    int64_t shown_time_ns() const noexcept { return feed_.position_ns(); }

    // Clear the TF buffer and the displays and make the next sync start over.
    // Does not touch the reader.
    void reset_playback_state(TfBuffer& tf_buffer, std::vector<DisplayPlugin*>& displays);

    // Counters (tests and diagnostics).
    // Messages given to the TF buffer and the displays (without /tf_static).
    uint64_t sync_messages_read() const noexcept { return sync_messages_read_; }
    uint64_t static_messages_read() const noexcept { return static_messages_read_; }
    // All that was read from the file, also ahead of the playhead.
    uint64_t reader_messages_read() const noexcept { return feed_.messages_read(); }
    // Times a bag was opened by this object since construction.
    uint64_t reader_open_count() const noexcept { return feed_.open_count(); }
    // Jumps: the first sync, a playhead moved back or far ahead, a changed display set.
    uint64_t resync_count() const noexcept { return feed_.jumps(); }
    // Static transforms currently cached.
    size_t static_transform_count() const noexcept { return static_tf_cache_.size(); }

   private:
    void clear(TfBuffer& tf_buffer, std::vector<DisplayPlugin*>& displays);
    void process_message(const BagMessage&            msg,
                         TfBuffer&                    tf_buffer,
                         std::vector<DisplayPlugin*>& displays);

    BagFeed                           feed_;
    std::string                       bag_path_;
    std::vector<const DisplayPlugin*> fed_;   // the enabled displays of the last sync, sorted
    std::vector<TransformStamp>       static_tf_cache_;
    bool                              static_loaded_{false};
    bool                              behind_{false};
    std::chrono::nanoseconds          frame_budget_{BagFeed::NO_LIMIT};

    uint64_t sync_messages_read_{0};
    uint64_t static_messages_read_{0};
};

}   // namespace spectra::adapters::ros2
