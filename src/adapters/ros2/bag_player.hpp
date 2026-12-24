#pragma once

// BagPlayer — rosbag2 playback engine for Spectra ROS2 adapter.
//
// Plays back a bag with full transport control.
//
// Architecture overview:
//   - BagFeed reads the bag ahead on a thread of its own
//   - BagPlayer adds a clock, rate control, and a state machine
//   - Plots do not grow during playback: their whole series is loaded from the
//     bag up front (BagSeriesLoader) and the playhead only moves over them.
//     Playback reads only the topics of set_topics() (Topic Echo) and hands
//     their messages to the raw-message and message callbacks.
//
// State machine:
//   Stopped ──play()──► Playing ──pause()──► Paused ──play()──► Playing
//      ▲                   │                    │
//      └─────stop()────────┴────────stop()──────┘
//
// Rate control:
//   set_rate(r): playback speed multiplier, clamped [0.1, 10.0].
//   r=1.0  → real-time
//   r=0.5  → half speed
//   r=2.0  → double speed
//
// Message callbacks:
//   set_on_raw_message() receives every bag message as it is read;
//   set_on_message() receives (topic, bag_time_sec, value) for each numeric
//   field, with the time in seconds from the bag start.
//
// Thread-safety:
//   All public API is thread-safe (internal mutex).
//   advance() must be called from the render thread.
//
// Gated behind SPECTRA_ROS2_BAG for the full implementation; stubs are
// provided for the no-bag build so callers can include unconditionally.

#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "bag_feed.hpp"
#include "cdr_field_decoder.hpp"
#include "message_introspector.hpp"

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// PlayerState — bag player state machine.
// ---------------------------------------------------------------------------
enum class PlayerState
{
    Stopped,
    Playing,
    Paused,
};

// ---------------------------------------------------------------------------
// BagPlayerConfig — construction-time options.
// ---------------------------------------------------------------------------
struct BagPlayerConfig
{
    // Playback rate multiplier.  Clamped [0.1, 10.0].
    double rate{1.0};

    // Loop mode: restart at bag start when end is reached.
    bool loop{false};

    // Max messages to inject per advance() call.
    // Prevents single-frame bursts from blocking the render thread.
    uint32_t max_inject_per_frame{2000};

    // How long one advance() may take for messages.  The bag is read on a thread of its own;
    // without a limit advance() waits for it, with one the messages come when they are read.
    std::chrono::nanoseconds frame_budget{BagFeed::NO_LIMIT};
};

// ---------------------------------------------------------------------------
// BagPlayer — main playback engine.
// ---------------------------------------------------------------------------
class BagPlayer
{
   public:
    // Minimum / maximum playback rate.
    static constexpr double MIN_RATE = 0.1;
    static constexpr double MAX_RATE = 10.0;

    // ------------------------------------------------------------------
    // Construction
    // ------------------------------------------------------------------

    // Construct without opening a bag.
    // intr   — must outlive BagPlayer; used to decode message fields.
    // config — optional player configuration.
    explicit BagPlayer(MessageIntrospector& intr, BagPlayerConfig config = {});

    ~BagPlayer();

    BagPlayer(const BagPlayer&)            = delete;
    BagPlayer& operator=(const BagPlayer&) = delete;
    BagPlayer(BagPlayer&&)                 = delete;
    BagPlayer& operator=(BagPlayer&&)      = delete;

    // ------------------------------------------------------------------
    // Bag lifecycle
    // ------------------------------------------------------------------

    // Open a bag file (.db3 or .mcap).
    // Closes any previously open bag first.
    // Optionally restrict playback to the given topics (empty = all).
    // Returns true on success; false sets last_error().
    bool open(const std::string& bag_path, const std::vector<std::string>& topics = {});
    // The same with a reader that has `bag_path` open already (another thread may have
    // opened it).
    void open(BagReader&& reader, const std::string& bag_path);

    // Close the bag and reset to Stopped state.
    void close();

    bool        is_open() const noexcept;
    std::string bag_path() const;
    std::string last_error() const;

    // Bag metadata accessors (valid after open()).
    const BagMetadata& metadata() const noexcept;
    double             duration_sec() const noexcept;
    double             start_time_sec() const noexcept;

    // ------------------------------------------------------------------
    // Transport controls
    // ------------------------------------------------------------------

    void play();
    void pause();
    void stop();
    void toggle_play();

    PlayerState state() const noexcept;
    bool        is_playing() const noexcept;
    bool        is_paused() const noexcept;
    bool        is_stopped() const noexcept;

    // ------------------------------------------------------------------
    // Seek
    // ------------------------------------------------------------------

    // Seek to an absolute bag time offset (seconds from bag start).
    // Clamps to [0, duration_sec()].  The next advance() gives the last message of each
    // topic before that time, also while paused, so a drag of the playhead reads only
    // where it is when a frame is drawn.
    // Does NOT change state (if Playing, continues from new position).
    bool seek(double offset_sec);

    // Seek to the beginning.
    bool seek_begin();

    // Seek to fraction [0.0, 1.0] of bag duration.
    bool seek_fraction(double fraction);

    // Step forward by one step_size_sec() without starting playback.
    void step_forward();

    // Step backward by one step_size_sec() without starting playback.
    void step_backward();

    // Step size used by step_forward/step_backward.
    double step_size_sec() const { return step_size_sec_; }
    void   set_step_size(double sec);

    // ------------------------------------------------------------------
    // Rate control
    // ------------------------------------------------------------------

    double rate() const noexcept;
    void   set_rate(double r);

    // ------------------------------------------------------------------
    // Loop mode
    // ------------------------------------------------------------------

    bool loop() const noexcept;
    void set_loop(bool enabled);

    // ------------------------------------------------------------------
    // Playhead position (seconds from bag start)
    // ------------------------------------------------------------------

    double playhead_sec() const noexcept;
    double progress() const noexcept;   // [0.0, 1.0]

    // Counters (tests and diagnostics).
    // Times the bag file was opened since construction.
    uint64_t bag_open_count() const;
    // Messages read from the bag, also ahead of the playhead.
    uint64_t reader_messages_read() const;

    // The topics whose messages the raw message callback wants; none: nothing is read.
    // All of the bag until this is called.
    void set_topics(const std::vector<std::string>& topics);

    // advance() has messages left for the playhead where it stands (it was moved, or the
    // topics changed): call it again, also while paused.
    bool behind() const;

    // ------------------------------------------------------------------
    // Frame update (render thread)
    // ------------------------------------------------------------------

    // Advance playback by dt seconds (wall-clock elapsed time).
    // Reads and injects bag messages for the time window [current, current + dt*rate].
    // Called once per frame from the render thread.
    // Returns true if playback is still active (Playing or Paused).
    bool advance(double dt);

    // ------------------------------------------------------------------
    // Callbacks
    // ------------------------------------------------------------------

    // Called when player state changes.
    using StateCallback = std::function<void(PlayerState)>;
    // Called when the playhead moves (seconds from bag start).
    using PlayheadCallback = std::function<void(double)>;
    // Called each time a message is injected (topic, bag_time_sec, value).
    using MessageCallback =
        std::function<void(const std::string& topic, double bag_time_sec, double value)>;
    // Called once per bag message before field extraction (echo / log panels).
    using RawMessageCallback = std::function<void(const BagMessage&)>;

    void set_on_state_change(StateCallback cb);
    void set_on_playhead(PlayheadCallback cb);
    void set_on_message(MessageCallback cb);
    void set_on_raw_message(RawMessageCallback cb);

    // ------------------------------------------------------------------
    // Configuration accessors
    // ------------------------------------------------------------------

    uint32_t max_inject_per_frame() const { return config_.max_inject_per_frame; }
    void     set_max_inject_per_frame(uint32_t n);

    // Messages played in this pass: since the last open(), seek(), stop(),
    // loop restart or play() from the end.
    uint64_t total_injected() const noexcept;

    // Messages skipped because their bytes could not be decoded (truncated,
    // malformed, or a type without type support) since the last open().
    // Each topic logs the first failure once.
    uint64_t total_decode_failures() const noexcept;

   private:
    // ------------------------------------------------------------------
    // Internal helpers
    // ------------------------------------------------------------------

    // Inject messages up to end_ns.
    // Returns false when more are left than one frame takes.
    bool inject_until(int64_t end_ns);

    // Move the playhead with mutex_ held.
    void move_playhead(double offset_sec);

    // Hand a single BagMessage to the raw-message and decoded-field callbacks.
    void inject_message(BagMessage&& msg);

    struct TopicFields;
    // Count a skipped message; the first one per topic is logged.
    void note_decode_failure(TopicFields& tf, const std::string& topic, const std::string& reason);

    // State transition helper: sets state_ and queues the state callback.
    // Called with mutex_ held; the callback fires later via dispatch_events().
    void set_state(PlayerState s);

    // Release `lk` and run every queued callback, in order, without mutex_
    // held. User callbacks may therefore call back into the player.
    void dispatch_events(std::unique_lock<std::mutex>& lk);

    // Clamp offset_sec to bag range; return clamped value.
    double clamp_offset(double sec) const noexcept;

    // Convert bag start-relative seconds → absolute bag ns.
    int64_t offset_to_ns(double offset_sec) const noexcept;

    // Convert absolute bag ns → start-relative seconds.
    double ns_to_offset(int64_t ns) const noexcept;

    // ------------------------------------------------------------------
    // Members
    // ------------------------------------------------------------------

    mutable std::mutex mutex_;

    // Callbacks recorded while mutex_ is held (with copies of the callback
    // functions and their arguments); run by dispatch_events() after unlock.
    std::vector<std::function<void()>> pending_events_;

    MessageIntrospector& intr_;
    BagPlayerConfig      config_;

    BagFeed     feed_;
    BagMetadata metadata_;
    bool        open_{false};
    std::string bag_path_;
    std::string last_error_;

    // Playback state
    PlayerState state_{PlayerState::Stopped};
    double      playhead_sec_{0.0};   // seconds from bag start
    double      rate_{1.0};
    bool        loop_{false};
    double      step_size_sec_{0.1};

    // Bag clock: absolute ns of current read position.
    int64_t bag_time_ns_{0};   // == metadata_.start_time_ns + playhead in ns

    // Statistics.
    uint64_t total_injected_{0};
    uint64_t total_decode_failures_{0};

    // The playhead was moved, or other topics are wanted: they are not out yet.
    bool behind_{false};
    // Up to where messages were given out: a jump ahead starts with some of them again.
    int64_t given_until_ns_{std::numeric_limits<int64_t>::min()};

    // Callbacks.
    StateCallback      on_state_change_;
    PlayheadCallback   on_playhead_;
    MessageCallback    on_message_;
    RawMessageCallback on_raw_message_;

    std::optional<std::vector<std::string>> wanted_;        // set_topics()
    uint32_t                                injected_{0};   // in this advance()

    // Per-topic decode state, built on the first message of each topic.  The
    // decoder owns one message object that is reused for every message.
    struct TopicFields
    {
        bool scanned{false};

        std::unique_ptr<CdrMessageDecoder> decoder;
        std::vector<std::string>           paths;       // numeric field paths
        std::vector<FieldAccessor>         accessors;   // same order as paths
        std::vector<double>                values;      // scratch, same order

        uint64_t decode_failures{0};   // messages skipped (truncated, bad type)
        bool     failure_reported{false};
    };
    std::unordered_map<std::string, TopicFields> topic_fields_;
};

}   // namespace spectra::adapters::ros2
