#pragma once

// Px4Bridge — real-time telemetry connection for Spectra PX4 adapter.
//
// Receives MAVLink over UDP, TCP or a serial port (see mavlink_transport.hpp).
// A background thread owns the link: it opens it, reopens it when it breaks,
// decodes the frames into ring buffers and sends the little Spectra sends.  The
// render thread reads via thread-safe accessors.
//
// Typical usage:
//   Px4Bridge bridge;
//   bridge.init("127.0.0.1", 14540);   // SITL default
//   bridge.start();                      // launches bg receive thread
//   // ... per frame: auto data = bridge.channel_latest("ATTITUDE");
//   bridge.shutdown();
//
// Channels:
//   One per (system, component, message), so two vehicles never mix.  While one
//   source sends a message its channel is simply "ATTITUDE".  When several do,
//   each is listed as "ATTITUDE@<system>:<component>"; the plain name then keeps
//   meaning the source it meant before (see channel_names()).
//
// Thread-safety:
//   The receive thread writes ring buffers; the render thread reads snapshots.
//   Protected by a shared mutex for each topic channel.

#include "mavlink_codec.hpp"
#include "mavlink_transport.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace spectra::px4
{

// ---------------------------------------------------------------------------
// BridgeState
// ---------------------------------------------------------------------------

enum class BridgeState
{
    Disconnected,
    Connecting,   // opening the link; tried again until it works or shutdown()
    Connected,
    Listening,   // link open, no valid frame yet
    Receiving,   // at least one valid frame in the last 3 s
    LinkLost,    // frames were flowing, then none for 3 s (resumes on the next frame)
    ShuttingDown,
    Stopped,
};

const char* bridge_state_name(BridgeState s);

// How long ago the last packet came, for the "link lost" text: whole seconds
// up to two minutes ("45 s"), then minutes ("12 min"), then hours and minutes
// ("4 h 41 min").
std::string format_silence(double seconds);

// ---------------------------------------------------------------------------
// TelemetryChannel — ring buffer for one message of one source, or for one
// instance of it (a battery, a sensor, a named value).
// ---------------------------------------------------------------------------

struct TelemetryChannel
{
    std::string                   name;     // message name
    std::vector<TelemetryMessage> buffer;   // circular buffer
    size_t                        write_pos{0};
    size_t                        capacity{1000};
    size_t                        count{0};
    mutable std::mutex            mutex;

    void                          push(TelemetryMessage msg);
    std::vector<TelemetryMessage> snapshot() const;
    TelemetryMessage              latest() const;

    // Appends the messages pushed since `cursor` to `out` (oldest first) and
    // advances `cursor` to the current sequence; a cursor of 0 returns the
    // whole ring.  Messages the ring already overwrote are skipped.  Returns
    // the number appended.
    size_t read_since(uint64_t& cursor, std::vector<TelemetryMessage>& out) const;

    // Total messages ever pushed (the sequence a cursor refers to).
    uint64_t sequence() const;

    // Resizes the ring, keeping the newest messages.
    void set_capacity(size_t new_capacity);

    // Set once by Px4Bridge when the channel is created.
    uint32_t msg_id{0};
    uint8_t  sysid{0};
    uint8_t  compid{0};
    uint32_t uid{0};   // tells the channels of one bridge apart in read cursors
    // Which battery, sensor, named value etc. it is: "1", "alpha"; empty for a message
    // that comes only once (see MavMessageDef::instance_field).
    std::string instance;
    bool        named{false};   // `instance` is a name, not a number

    // Set by a reader, cleared by the next message (see Px4Bridge::set_on_new_data).
    mutable std::atomic<bool> awaited{false};

    // Connection (see Px4Bridge::begin_session) of the newest message.
    // Guarded by the bridge's channel lock.
    uint32_t session{0};

    // Messages per second over the last few seconds.
    std::atomic<double> rate_hz{0.0};

    // Rate bookkeeping owned by Px4Bridge::tick(): message counts of the last
    // seconds, oldest first.
    struct RateSample
    {
        double   time_s{0.0};
        uint64_t count{0};
    };
    static constexpr size_t              kRateSamples = 6;
    std::array<RateSample, kRateSamples> rate_samples{};
    size_t                               rate_sample_count{0};
};

// What the live panel lists for one channel.
struct TelemetryChannelInfo
{
    std::string      name;   // as in channel_names()
    std::string_view message;
    std::string      instance;   // see TelemetryChannel::instance
    uint32_t         msg_id{0};
    uint8_t          sysid{0};
    uint8_t          compid{0};
    double           rate_hz{0.0};
    uint64_t         count{0};
};

// "ATTITUDE@2:1", the name of a channel that works whatever else is connected.
std::string qualified_channel_name(std::string_view message, uint8_t sysid, uint8_t compid);

// ---------------------------------------------------------------------------
// RateRequest — the last request for a message rate and its answer.
// ---------------------------------------------------------------------------

struct RateRequest
{
    enum class State
    {
        None,
        Queued,   // waiting for the worker thread to send it
        Sent,     // no answer yet
        Accepted,
        Rejected,   // the vehicle answered with another result than "accepted"
        NotSent,    // the link could not send it
    };
    State    state{State::None};
    uint8_t  sysid{0};
    uint8_t  compid{0};
    uint32_t msg_id{0};
    double   rate_hz{0.0};   // > 0: that rate; 0: the sender's default; < 0: stop
    int      result{0};      // MAV_RESULT of the answer
};

// ---------------------------------------------------------------------------
// Px4Bridge
// ---------------------------------------------------------------------------

class Px4Bridge
{
   public:
    Px4Bridge();
    ~Px4Bridge();

    // Non-copyable, non-movable.
    Px4Bridge(const Px4Bridge&)            = delete;
    Px4Bridge& operator=(const Px4Bridge&) = delete;
    Px4Bridge(Px4Bridge&&)                 = delete;
    Px4Bridge& operator=(Px4Bridge&&)      = delete;

    // ------------------------------------------------------------------
    // Lifecycle
    // ------------------------------------------------------------------

    // Choose the link.  False while a connection is active.
    bool init(const MavlinkEndpoint& endpoint);

    // Listen for UDP on `port`, on every local address (`host` is only shown).
    // Default port 14540 = PX4 SITL; 14550 = QGroundControl.
    bool init(const std::string& host = "127.0.0.1", uint16_t port = 14540);

    // Start the background thread.  A UDP port that cannot be opened is reported
    // at once (false, last_error()); any other link is opened by the thread, which
    // keeps trying, so this never waits.  The session time origin is taken by the
    // first start() and kept by later ones.
    bool start();

    // Stop the thread and close the link.  Returns within a few tens of
    // milliseconds, also while a connection is being set up.
    void shutdown();

    // ------------------------------------------------------------------
    // State
    // ------------------------------------------------------------------

    BridgeState state() const { return state_.load(std::memory_order_acquire); }
    bool        is_receiving() const { return state() == BridgeState::Receiving; }
    bool        is_connected() const
    {
        auto s = state();
        return s == BridgeState::Connected || s == BridgeState::Listening
               || s == BridgeState::Receiving || s == BridgeState::LinkLost;
    }
    // Between start() and shutdown(), whether the link is up or not.
    bool is_active() const
    {
        auto s = state();
        return s != BridgeState::Disconnected && s != BridgeState::Stopped;
    }

    const MavlinkEndpoint& endpoint() const { return endpoint_; }
    const std::string&     host() const { return host_; }
    uint16_t               port() const { return endpoint_.port; }
    // Port a UDP listener got when it asked for port 0.
    uint16_t local_port() const { return local_port_; }

    // ------------------------------------------------------------------
    // Data access (render thread)
    // ------------------------------------------------------------------

    // Names of the telemetry channels, sorted.  A message that one source sends
    // is listed by its plain name; one that several send, once per source with
    // the qualified name.  Sources that were only there in an earlier connection
    // are left out when another one sends the message now.
    //
    // A message about one of several things has a channel for each:
    // "NAMED_VALUE_FLOAT/alpha", and "BATTERY_STATUS/0", "BATTERY_STATUS/1" as soon as
    // there is more than one battery ("BATTERY_STATUS/1@2:1" with several sources).
    //
    // Every accessor below takes any form.  Without a source the name means: the source
    // seen first (an autopilot, component 1, goes before other components), and
    // after a reconnect without that source, the one that sends now.  Without an
    // instance it means the one with the lowest number, or the name seen first.
    std::vector<std::string> channel_names() const;

    // The same list with rates, sorted by source, then name.
    std::vector<TelemetryChannelInfo> channel_infos() const;

    // Get a snapshot of all messages for a channel.
    std::vector<TelemetryMessage> channel_snapshot(const std::string& name) const;

    // Get the most recent message for a channel.
    std::optional<TelemetryMessage> channel_latest(const std::string& name) const;

    // Total messages received since start.
    uint64_t total_messages() const { return total_msg_count_.load(std::memory_order_relaxed); }

    // Messages per second (computed from last 1-second window); 0 once no
    // frame has arrived for a full window.
    double message_rate() const { return msg_rate_.load(std::memory_order_relaxed); }
    // Seconds since the last valid frame (since the link opened, if there was none).
    double silent_s() const { return now_s() - last_frame_s_.load(std::memory_order_relaxed); }

    // Appends the messages of a channel that arrived after `cursor` and
    // advances it (see TelemetryChannel::read_since).  0 for an unknown channel.
    // When a plain name moved to another source, reading goes on with its new
    // messages.
    size_t channel_read_since(const std::string&             name,
                              uint64_t&                      cursor,
                              std::vector<TelemetryMessage>& out) const;

    // Called on the worker thread for the first message of a channel after each
    // channel_read_since() of it: a plot has read the channel and waits for more.
    // Set before start().
    void set_on_new_data(std::function<void()> wake) { on_new_data_ = std::move(wake); }

    // Packet loss from the MAVLink sequence numbers, summed over all
    // (sysid, compid) sources.  Sequences wrap at 255.
    uint64_t packets_lost() const { return packets_lost_.load(std::memory_order_relaxed); }
    uint64_t frames_received() const { return frames_received_.load(std::memory_order_relaxed); }
    double   loss_percent() const;

    // How much history each channel keeps, in seconds (default 60).  A channel
    // holds max(1000, rate x window) messages, at most kMaxChannelCapacity.
    void   set_history_window(double seconds);
    double history_window() const { return history_window_s_.load(std::memory_order_relaxed); }
    static constexpr size_t kMinChannelCapacity = 1000;
    static constexpr size_t kMaxChannelCapacity = 100000;

    // Frames dropped because the checksum did not match.
    uint64_t crc_failures() const { return crc_failures_.load(std::memory_order_relaxed); }

    // Complete frames with an unknown id (no channel is created).
    uint64_t unknown_messages() const { return unknown_messages_.load(std::memory_order_relaxed); }

    // Scan one received datagram for MAVLink frames and store decoded messages.
    // Returns the number of valid frames found (decoded or unknown id).
    // Public so tests can feed constructed frames without a socket.
    size_t process_datagram(const uint8_t* data, size_t n);

    // The same for a piece of a byte stream: a frame may go on in the next one.
    size_t process_stream(const uint8_t* data, size_t n);

    // ------------------------------------------------------------------
    // Sending.  The bridge sends nothing but these two, and either can be off.
    // ------------------------------------------------------------------

    // A ground station HEARTBEAT once per second.  Off by default: a vehicle takes
    // it as a sign that its data link is up, so its data-link-loss failsafe would not
    // trigger while Spectra is only watching.  Some links send telemetry only once
    // they see one.
    void set_send_heartbeat(bool on) { send_heartbeat_.store(on, std::memory_order_relaxed); }
    bool send_heartbeat() const { return send_heartbeat_.load(std::memory_order_relaxed); }

    // Whether request_message_rate() may send (default on).
    void set_rate_requests_allowed(bool on)
    {
        rate_requests_allowed_.store(on, std::memory_order_relaxed);
    }
    bool rate_requests_allowed() const
    {
        return rate_requests_allowed_.load(std::memory_order_relaxed);
    }

    // Asks a component to send one message at `rate_hz` (0: its default rate,
    // < 0: not at all) with MAV_CMD_SET_MESSAGE_INTERVAL.  Sent by the worker
    // thread; last_rate_request() tells what came of it.  False when requests are
    // off, there is no link, or the message is unknown.
    bool request_message_rate(uint8_t sysid, uint8_t compid, uint32_t msg_id, double rate_hz);
    RateRequest last_rate_request() const;

    uint64_t frames_sent() const { return frames_sent_.load(std::memory_order_relaxed); }

    // ------------------------------------------------------------------
    // Time (injectable so tests need no sleeping)
    // ------------------------------------------------------------------

    // Seconds on a monotonic clock.  Default: std::chrono::steady_clock.  Set
    // before start(); resets the session origin to the new clock's "now".
    using ClockFn = std::function<double()>;
    void set_clock(ClockFn clock);

    // Per-iteration housekeeping of the receive thread: message rate, channel
    // capacity and the 3 s link-lost check.  Public so tests can drive it.
    void tick();

    // Marks the socket as open and waiting for frames.  Called by the receive
    // thread; public so tests can exercise the link logic without a socket.
    void begin_listening();

    // A new connection (called by start(); public for tests).  The first one
    // takes the time origin; later ones keep it, so time never goes backwards
    // across a reconnect and the retained histories stay valid.
    void begin_session();

    static constexpr double kLinkTimeoutS = 3.0;

    // ------------------------------------------------------------------
    // Callbacks
    // ------------------------------------------------------------------

    using StateCallback = std::function<void(BridgeState)>;
    void set_state_callback(StateCallback cb) { state_cb_ = std::move(cb); }

    // ------------------------------------------------------------------
    // Error handling
    // ------------------------------------------------------------------

    // Why the link is not up; empty once it is.
    std::string last_error() const;

   private:
    // Channel key: number of the instance, system id, component id, message id.  `instance`:
    // 1 for the first one seen of that source and message, 0 for a message without any.
    using ChannelKey = uint64_t;
    static ChannelKey channel_key(uint8_t  sysid,
                                  uint8_t  compid,
                                  uint32_t msg_id,
                                  size_t   instance = 0);

    // What the plain name of a message means.
    struct PlainName
    {
        ChannelKey home{0};      // the source it belongs to
        ChannelKey current{0};   // the one it stands for in `session`
        uint32_t   session{0};
    };

    void   receive_thread_func();
    void   send_pending(double now);
    void   set_state(BridgeState s);
    void   set_error(std::string text);
    double now_s() const;
    void   reset_session(bool keep_origin);
    void   track_sequence(uint8_t sysid, uint8_t compid, uint8_t seq);
    double map_time(const TelemetryMessage& msg, ChannelKey key, double now_rel);

    // Decodes the frames in `data`.  `last`: nothing follows, so a frame that is
    // cut off at the end is not waited for.  Returns the number of bytes done.
    size_t scan_frames(const uint8_t* data, size_t n, bool last, size_t& frames);
    void   handle_message(TelemetryMessage msg, double now);
    void   handle_command_ack(const TelemetryMessage& msg);

    // All rates are 0 and count only what comes after `now`.
    void restart_rates(double now);

    // Get or create the channel of a message about `instance` (may be empty), and its key.
    TelemetryChannel& get_channel(const TelemetryMessage& msg,
                                  std::string             instance,
                                  ChannelKey&             key);
    // The key of the channel of a message whose instance is `instance` (may be empty).
    // Gives a new instance the next number, or changes `instance` to the one that takes all
    // others when there are too many.  channels_mutex_ must be held.
    ChannelKey key_of(const TelemetryMessage& msg, std::string& instance);

    // Channel of a plain or qualified name; nullptr when there is none.
    // channels_mutex_ must be held.
    const TelemetryChannel* find_channel(std::string_view name) const;
    // Channels that channel_names() lists, with their names.  Same lock.
    std::vector<std::pair<std::string, const TelemetryChannel*>> listed_channels() const;

    MavlinkEndpoint                   endpoint_;
    std::string                       host_{"127.0.0.1"};
    uint16_t                          local_port_{0};
    std::unique_ptr<MavlinkTransport> transport_;   // the thread's, once it runs

    std::thread              recv_thread_;
    std::atomic<BridgeState> state_{BridgeState::Disconnected};
    std::atomic<bool>        stop_requested_{false};

    mutable std::mutex                                                channels_mutex_;
    std::unordered_map<ChannelKey, std::unique_ptr<TelemetryChannel>> channels_;
    // By message id and instance; "" for the name without an instance.
    std::map<std::pair<uint32_t, std::string>, PlainName> plain_names_;
    // The instances of each message of a source, in the order they were seen: by the key
    // without the number of the instance.
    std::unordered_map<ChannelKey, std::vector<std::string>> instances_;
    uint32_t                                                 session_{0};

    std::vector<uint8_t> stream_;   // unfinished frame of a byte stream

    std::atomic<bool>        send_heartbeat_{false};
    std::atomic<bool>        rate_requests_allowed_{true};
    std::atomic<uint64_t>    frames_sent_{0};
    uint8_t                  send_seq_{0};
    double                   last_heartbeat_s_{-1e9};
    mutable std::mutex       request_mutex_;
    std::vector<RateRequest> request_queue_;
    RateRequest              last_request_;

    std::atomic<uint64_t> total_msg_count_{0};
    std::atomic<double>   msg_rate_{0.0};
    std::atomic<uint64_t> crc_failures_{0};
    std::atomic<uint64_t> unknown_messages_{0};
    std::atomic<uint64_t> packets_lost_{0};
    std::atomic<uint64_t> frames_received_{0};
    std::atomic<double>   history_window_s_{60.0};

    // Time base.  clock_ is set before start(); origin_s_ is written by
    // start()/set_clock() before the receive thread exists.
    ClockFn               clock_;
    std::function<void()> on_new_data_;
    double                origin_s_{0.0};
    bool                  session_started_{false};

    // Written by the receive thread (process_datagram / tick) only.
    std::atomic<double> last_frame_s_{0.0};
    double              last_rate_s_{0.0};
    uint64_t            rate_prev_total_{0};

    struct SourceSeq
    {
        bool    seen{false};
        uint8_t last{0};
        double  last_s{0.0};   // when it came
    };
    std::unordered_map<uint16_t, SourceSeq> sources_;

    // Offset from a vehicle's clock to the session's.  Shared by the messages of
    // one source, except those stamped from another epoch than the first.
    struct TimeAnchor
    {
        double   offset{0.0};
        double   last_src{0.0};
        uint32_t restarts{0};   // how often the vehicle's clock started again
    };
    // How the stamps of one channel went so far (see map_time()).
    struct ChannelClock
    {
        uint64_t anchor{0};
        double   wrap_s{0.0};     // a 32-bit stamp starts again at 0 after this; 0: never
        double   last_src{0.0};   // without the wraps
        double   last_rx{0.0};
        uint32_t restarts{0};   // of the anchor, when the last message came
        bool     went_back{false};
        double   back_src{0.0};   // the stamp that was older than the one before
    };
    std::unordered_map<uint64_t, TimeAnchor>   anchors_;
    std::unordered_map<uint64_t, ChannelClock> clocks_;

    StateCallback      state_cb_;
    mutable std::mutex error_mutex_;
    std::string        last_error_;
};

}   // namespace spectra::px4
