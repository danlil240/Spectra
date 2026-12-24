// BagPlayer — implementation.
//
// See bag_player.hpp for design notes.

#include "bag_player.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include <spectra/logger.hpp>

#include "cdr_field_decoder.hpp"
#include "message_introspector.hpp"

#ifdef SPECTRA_USE_IMGUI
    #include <imgui.h>
#endif

namespace spectra::adapters::ros2
{

// ---------------------------------------------------------------------------
// Construction / Destruction
// ---------------------------------------------------------------------------

BagPlayer::BagPlayer(MessageIntrospector& intr, BagPlayerConfig config)
    : intr_(intr), config_(config), rate_(std::clamp(config.rate, MIN_RATE, MAX_RATE)),
      loop_(config.loop)
{
    // The clock never skips messages; move_playhead() says when it may.
    feed_.set_jump_ns(std::numeric_limits<int64_t>::max());
    feed_.set_queue_bytes(16u * 1024 * 1024);
}

BagPlayer::~BagPlayer()
{
    close();
}

// ---------------------------------------------------------------------------
// Bag lifecycle
// ---------------------------------------------------------------------------

bool BagPlayer::open(const std::string& bag_path, const std::vector<std::string>& topics)
{
    // Close any existing bag first.
    close();
    BagReader reader;
    if (!reader.open(bag_path))
    {
        std::lock_guard<std::mutex> lk(mutex_);
        last_error_ = reader.last_error();
        return false;
    }
    open(std::move(reader), bag_path);
    if (!topics.empty())
    {
        set_topics(topics);
        std::lock_guard<std::mutex> lk(mutex_);
        wanted_.reset();   // for this bag only
        behind_ = false;
    }
    return true;
}

void BagPlayer::open(BagReader&& reader, const std::string& bag_path)
{
    close();
    std::lock_guard<std::mutex> lk(mutex_);
    metadata_ = reader.metadata();
    feed_.open(std::move(reader));
    bag_path_    = bag_path;
    bag_time_ns_ = metadata_.start_time_ns;
    open_        = true;
    last_error_.clear();

    std::vector<BagFeedTopic> topics;
    if (wanted_)
    {
        for (const std::string& name : *wanted_)
            topics.push_back({name});
    }
    else
    {
        for (const BagTopicInfo& info : metadata_.topics)
            topics.push_back({info.name});
    }
    feed_.set_topics(std::move(topics));
}

void BagPlayer::close()
{
    std::lock_guard<std::mutex> lk(mutex_);

    if (!open_)
        return;

    feed_.close();
    behind_                = false;
    given_until_ns_        = std::numeric_limits<int64_t>::min();
    open_                  = false;
    state_                 = PlayerState::Stopped;
    playhead_sec_          = 0.0;
    bag_time_ns_           = 0;
    total_injected_        = 0;
    total_decode_failures_ = 0;
    topic_fields_.clear();
}

bool BagPlayer::is_open() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return open_;
}

std::string BagPlayer::bag_path() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return bag_path_;
}

std::string BagPlayer::last_error() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return last_error_;
}

const BagMetadata& BagPlayer::metadata() const noexcept
{
    // metadata_ is set once on open and never mutated — safe to read without lock.
    return metadata_;
}

double BagPlayer::duration_sec() const noexcept
{
    return metadata_.duration_sec();
}

double BagPlayer::start_time_sec() const noexcept
{
    return metadata_.start_time_sec();
}

// ---------------------------------------------------------------------------
// Transport controls
// ---------------------------------------------------------------------------

void BagPlayer::play()
{
    std::unique_lock<std::mutex> lk(mutex_);
    if (!open_)
        return;

    if (state_ == PlayerState::Stopped)
    {
        // Seek to beginning if at the end.
        if (playhead_sec_ >= duration_sec())
        {
            move_playhead(0.0);
            total_injected_ = 0;
        }
    }

    if (state_ != PlayerState::Playing)
    {
        set_state(PlayerState::Playing);
    }
    dispatch_events(lk);
}

void BagPlayer::pause()
{
    std::unique_lock<std::mutex> lk(mutex_);
    if (state_ == PlayerState::Playing)
        set_state(PlayerState::Paused);
    dispatch_events(lk);
}

void BagPlayer::stop()
{
    std::unique_lock<std::mutex> lk(mutex_);
    if (state_ != PlayerState::Stopped)
    {
        set_state(PlayerState::Stopped);
        // Reset to beginning.
        if (open_)
        {
            move_playhead(0.0);
            total_injected_ = 0;
        }
    }
    dispatch_events(lk);
}

void BagPlayer::toggle_play()
{
    std::unique_lock<std::mutex> lk(mutex_);
    if (!open_)
        return;

    if (state_ == PlayerState::Playing)
    {
        set_state(PlayerState::Paused);
        dispatch_events(lk);
        return;
    }
    // Play the way play() does, so Play at the end of the bag starts over.
    lk.unlock();
    play();
}

PlayerState BagPlayer::state() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return state_;
}

bool BagPlayer::is_playing() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return state_ == PlayerState::Playing;
}

bool BagPlayer::is_paused() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return state_ == PlayerState::Paused;
}

bool BagPlayer::is_stopped() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return state_ == PlayerState::Stopped;
}

// ---------------------------------------------------------------------------
// Seek
// ---------------------------------------------------------------------------

bool BagPlayer::seek(double offset_sec)
{
    std::unique_lock<std::mutex> lk(mutex_);
    if (!open_)
        return false;

    move_playhead(clamp_offset(offset_sec));
    total_injected_ = 0;   // a seek starts a new playback pass
    behind_         = !feed_.topics().empty();

    if (on_playhead_)
        pending_events_.push_back([cb = on_playhead_, ph = playhead_sec_] { cb(ph); });
    dispatch_events(lk);
    return true;
}

void BagPlayer::move_playhead(double offset_sec)
{
    // Further ahead than this the bag is not read through.
    constexpr int64_t READ_THROUGH_NS = 10'000'000'000;

    playhead_sec_ = offset_sec;
    bag_time_ns_  = offset_to_ns(offset_sec);
    if (bag_time_ns_ - feed_.position_ns() > READ_THROUGH_NS)
        feed_.reset();
}

void BagPlayer::set_topics(const std::vector<std::string>& topics)
{
    std::lock_guard<std::mutex> lk(mutex_);
    wanted_ = topics;
    if (!open_)
        return;
    std::vector<BagFeedTopic> wanted;
    for (const std::string& name : topics)
        wanted.push_back({name});
    const std::vector<BagFeedTopic> before = feed_.topics();
    feed_.set_topics(std::move(wanted));
    if (feed_.topics() == before)
        return;
    behind_         = !feed_.topics().empty();
    given_until_ns_ = std::numeric_limits<int64_t>::min();
}

bool BagPlayer::behind() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return behind_;
}

bool BagPlayer::seek_begin()
{
    return seek(0.0);
}

bool BagPlayer::seek_fraction(double fraction)
{
    const double frac = std::clamp(fraction, 0.0, 1.0);
    return seek(frac * duration_sec());
}

void BagPlayer::step_forward()
{
    seek(playhead_sec_ + step_size_sec_);
}

void BagPlayer::step_backward()
{
    seek(playhead_sec_ - step_size_sec_);
}

void BagPlayer::set_step_size(double sec)
{
    step_size_sec_ = std::max(0.001, sec);
}

// ---------------------------------------------------------------------------
// Rate control
// ---------------------------------------------------------------------------

double BagPlayer::rate() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return rate_;
}

void BagPlayer::set_rate(double r)
{
    std::lock_guard<std::mutex> lk(mutex_);
    rate_ = std::clamp(r, MIN_RATE, MAX_RATE);
}

// ---------------------------------------------------------------------------
// Loop mode
// ---------------------------------------------------------------------------

bool BagPlayer::loop() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return loop_;
}

void BagPlayer::set_loop(bool enabled)
{
    std::lock_guard<std::mutex> lk(mutex_);
    loop_ = enabled;
}

// ---------------------------------------------------------------------------
// Playhead
// ---------------------------------------------------------------------------

double BagPlayer::playhead_sec() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return playhead_sec_;
}

double BagPlayer::progress() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    const double                dur = duration_sec();
    if (dur <= 0.0)
        return 0.0;
    return std::clamp(playhead_sec_ / dur, 0.0, 1.0);
}

// ---------------------------------------------------------------------------
// advance() — render thread hot path
// ---------------------------------------------------------------------------

bool BagPlayer::advance(double dt)
{
    std::unique_lock<std::mutex> lk(mutex_);

    if (!open_)
        return false;
    injected_ = 0;
    if (state_ != PlayerState::Playing)
    {
        // At rest only what a moved playhead shows.
        const bool active = state_ != PlayerState::Stopped;
        if (behind_)
            behind_ = !inject_until(bag_time_ns_);
        dispatch_events(lk);
        return active;
    }

    const double bag_dt = dt * rate_;
    const double new_ph = playhead_sec_ + bag_dt;
    const double dur    = duration_sec();

    // Check if we've reached (or passed) the end.
    if (new_ph >= dur)
    {
        behind_ = !inject_until(bag_time_ns_) || !inject_until(metadata_.end_time_ns);
        if (behind_)
        {
            // More than one frame takes: wait at the end until the rest is out.
            playhead_sec_ = dur;
            bag_time_ns_  = metadata_.end_time_ns;
        }
        else if (loop_)
        {
            // Loop: reset to beginning.
            move_playhead(0.0);
            total_injected_ = 0;
        }
        else
        {
            playhead_sec_ = dur;
            bag_time_ns_  = metadata_.end_time_ns;
            set_state(PlayerState::Stopped);
        }
    }
    else
    {
        // Normal advance: inject messages in [current, new_ph].
        const int64_t end_ns = offset_to_ns(new_ph);
        behind_              = !inject_until(bag_time_ns_) || !inject_until(end_ns);
        playhead_sec_        = new_ph;
        bag_time_ns_         = end_ns;
    }

    if (on_playhead_)
        pending_events_.push_back([cb = on_playhead_, ph = playhead_sec_] { cb(ph); });

    const bool still_active = state_ != PlayerState::Stopped;
    dispatch_events(lk);
    return still_active;
}

// ---------------------------------------------------------------------------
// Callbacks
// ---------------------------------------------------------------------------

void BagPlayer::set_on_state_change(StateCallback cb)
{
    std::lock_guard<std::mutex> lk(mutex_);
    on_state_change_ = std::move(cb);
}

void BagPlayer::set_on_playhead(PlayheadCallback cb)
{
    std::lock_guard<std::mutex> lk(mutex_);
    on_playhead_ = std::move(cb);
}

void BagPlayer::set_on_message(MessageCallback cb)
{
    std::lock_guard<std::mutex> lk(mutex_);
    on_message_ = std::move(cb);
}

void BagPlayer::set_on_raw_message(RawMessageCallback cb)
{
    std::lock_guard<std::mutex> lk(mutex_);
    on_raw_message_ = std::move(cb);
}

void BagPlayer::set_max_inject_per_frame(uint32_t n)
{
    std::lock_guard<std::mutex> lk(mutex_);
    config_.max_inject_per_frame = n;
}

uint64_t BagPlayer::total_injected() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return total_injected_;
}

uint64_t BagPlayer::total_decode_failures() const noexcept
{
    std::lock_guard<std::mutex> lk(mutex_);
    return total_decode_failures_;
}

// ---------------------------------------------------------------------------
// Private: inject_until
// ---------------------------------------------------------------------------

bool BagPlayer::inject_until(int64_t end_ns)
{
    // Called with mutex_ already held.
    constexpr int64_t NEVER = std::numeric_limits<int64_t>::min();
    const bool        done  = feed_.move_to(
        end_ns,
        config_.frame_budget,
        [this]
        {
            if (feed_.position_ns() < given_until_ns_)
                given_until_ns_ = NEVER;   // rewound: everything counts again
        },
        [this](BagMessage&& message)
        {
            if (!feed_.arrived() && message.timestamp_ns <= given_until_ns_)
                return true;
            inject_message(std::move(message));
            ++total_injected_;
            return ++injected_ < config_.max_inject_per_frame;
        });
    if (feed_.arrived())
        given_until_ns_ = feed_.position_ns();
    return done;
}

// ---------------------------------------------------------------------------
// Private: inject_message
// ---------------------------------------------------------------------------

void BagPlayer::inject_message(BagMessage&& msg)
{
    // Called with mutex_ already held. Callbacks are queued, not invoked.

    if (!msg.valid())
        return;

    // Nothing consumes decoded values: skip the deserialization, and the copy.
    if (!on_message_)
    {
        if (on_raw_message_)
            pending_events_.push_back([cb = on_raw_message_, m = std::move(msg)] { cb(m); });
        return;
    }
    if (on_raw_message_)
        pending_events_.push_back([cb = on_raw_message_, m = msg] { cb(m); });

    // Lazy-build the decoder and the accessors for this topic's numeric fields.
    auto& tf = topic_fields_[msg.topic];
    if (!tf.scanned)
    {
        tf.scanned = true;

        auto schema = intr_.introspect(msg.type);
        if (schema)
        {
            tf.decoder = CdrMessageDecoder::create(msg.type);
            if (tf.decoder)
            {
                for (const auto& field_path : cdr_decodable_paths(*schema))
                {
                    FieldAccessor acc = intr_.make_accessor(*schema, field_path);
                    if (!acc.valid())
                        continue;
                    tf.paths.push_back(field_path);
                    tf.accessors.push_back(std::move(acc));
                }
                tf.values.assign(tf.accessors.size(), 0.0);
            }
        }
    }

#ifdef SPECTRA_ROS2_BAG
    if (!tf.decoder)
    {
        note_decode_failure(tf, msg.topic, "no type support for '" + msg.type + "'");
        return;
    }
    if (tf.accessors.empty())
        return;

    // The serialized bytes (CDR header included) go through the type support
    // into a real message object; values are read from that object.
    if (!decode_cdr_fields(*tf.decoder, msg.serialized_data, tf.accessors, tf.values))
    {
        note_decode_failure(tf, msg.topic, "truncated or malformed message");
        return;
    }

    const double bag_time_sec = static_cast<double>(msg.timestamp_ns) * 1e-9
                                - static_cast<double>(metadata_.start_time_ns) * 1e-9;

    for (size_t fi = 0; fi < tf.paths.size(); ++fi)
    {
        const double value = tf.values[fi];
        if (std::isnan(value))
            continue;

        pending_events_.push_back([cb = on_message_, topic = msg.topic, bag_time_sec, value]
                                  { cb(topic, bag_time_sec, value); });
    }
#endif   // SPECTRA_ROS2_BAG
}

void BagPlayer::note_decode_failure(TopicFields&       tf,
                                    const std::string& topic,
                                    const std::string& reason)
{
    // Called with mutex_ already held.
    ++tf.decode_failures;
    ++total_decode_failures_;
    if (!tf.failure_reported)
    {
        tf.failure_reported = true;
        SPECTRA_LOG_WARN("ros",
                         "bag topic '{}': skipping messages that cannot be decoded ({})",
                         topic,
                         reason);
    }
}

uint64_t BagPlayer::bag_open_count() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return feed_.open_count();
}

uint64_t BagPlayer::reader_messages_read() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    return feed_.messages_read();
}

// ---------------------------------------------------------------------------
// Private: set_state
// ---------------------------------------------------------------------------

void BagPlayer::set_state(PlayerState s)
{
    // Called with mutex_ held. The callback is queued, not invoked.
    if (state_ == s)
        return;
    state_ = s;
    if (on_state_change_)
        pending_events_.push_back([cb = on_state_change_, s] { cb(s); });
}

void BagPlayer::dispatch_events(std::unique_lock<std::mutex>& lk)
{
    std::vector<std::function<void()>> events;
    events.swap(pending_events_);
    lk.unlock();
    for (auto& ev : events)
        ev();
}

// ---------------------------------------------------------------------------
// Private: helpers
// ---------------------------------------------------------------------------

double BagPlayer::clamp_offset(double sec) const noexcept
{
    return std::clamp(sec, 0.0, duration_sec());
}

int64_t BagPlayer::offset_to_ns(double offset_sec) const noexcept
{
    return metadata_.start_time_ns + static_cast<int64_t>(offset_sec * 1e9);
}

double BagPlayer::ns_to_offset(int64_t ns) const noexcept
{
    return static_cast<double>(ns - metadata_.start_time_ns) * 1e-9;
}

}   // namespace spectra::adapters::ros2
