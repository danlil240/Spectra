#include "px4_bridge.hpp"

#include "mavlink_dialect.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <set>
#include <tuple>

namespace spectra::px4
{

namespace
{

constexpr uint8_t STX_V1 = 0xFE;
constexpr uint8_t STX_V2 = 0xFD;

constexpr uint32_t MSG_COMMAND_ACK = 77;

// Longest wait for data.  shutdown() is called on the UI thread and waits for
// the worker, so this is also how long disconnecting can take.
constexpr int READ_TIMEOUT_MS = 20;

// Pause before a link that failed is opened again.
constexpr double RETRY_S = 1.0;

constexpr double HEARTBEAT_PERIOD_S = 1.0;

// A frame of a byte stream that has not gone on for this long never will: the
// start byte was a coincidence.
constexpr double STREAM_GAP_S = 0.2;

// A read cursor holds the channel it belongs to above the message count.
constexpr int      CURSOR_COUNT_BITS = 40;
constexpr uint64_t CURSOR_COUNT_MASK = (uint64_t{1} << CURSOR_COUNT_BITS) - 1;

constexpr int KEY_INSTANCE_SHIFT = 48;
// More instances than this of one message share the channel "(more)": a sender that makes
// up new names all the time must not fill the memory.
constexpr size_t MAX_INSTANCES = 256;

double value_of(const TelemetryMessage& msg, std::string_view name, double fallback)
{
    for (const auto& f : msg.fields)
        if (f.name == name)
            return f.value;
    return fallback;
}

// The messages about it come once per name, not per number.
bool has_named_instances(const MavMessageDef& def)
{
    return def.instance_field != MAV_NO_INSTANCE
           && mav_fields(def)[def.instance_field].type == MavFieldType::Char;
}

// Which battery, sensor or named value `msg` is about, as it is shown; empty for a message
// that comes only once.  A name keeps only what cannot be taken for a part of the channel's
// name.
std::string instance_of(const TelemetryMessage& msg)
{
    const MavMessageDef* def = find_mav_message(msg.msg_id);
    if (!def || def->instance_field == MAV_NO_INSTANCE)
        return {};
    const std::string_view field = mav_fields(*def)[def->instance_field].name;
    if (!has_named_instances(*def))
    {
        const double number = value_of(msg, field, 0.0);
        return std::isfinite(number) ? std::to_string(static_cast<int64_t>(number)) : "0";
    }
    std::string name;
    for (const auto& t : msg.texts)
        if (t.name == field)
            name = t.value;
    for (char& c : name)
        if (c < ' ' || c > '~' || c == '/' || c == '@' || c == '#' || c == '%')
            c = '_';
    return name.empty() ? "(no name)" : name;
}

// Numbers in their order: "2" before "10".
bool number_before(const std::string& a, const std::string& b)
{
    return a.size() != b.size() ? a.size() < b.size() : a < b;
}

}   // namespace

// ---------------------------------------------------------------------------
// BridgeState name
// ---------------------------------------------------------------------------

const char* bridge_state_name(BridgeState s)
{
    switch (s)
    {
        case BridgeState::Disconnected:
            return "Disconnected";
        case BridgeState::Connecting:
            return "Connecting";
        case BridgeState::Connected:
            return "Connected";
        case BridgeState::Listening:
            return "Listening";
        case BridgeState::Receiving:
            return "Receiving";
        case BridgeState::LinkLost:
            return "LinkLost";
        case BridgeState::ShuttingDown:
            return "ShuttingDown";
        case BridgeState::Stopped:
            return "Stopped";
    }
    return "Unknown";
}

std::string format_silence(double seconds)
{
    if (!(seconds > 0.0))
        seconds = 0.0;
    const auto total = static_cast<long long>(seconds + 0.5);
    if (total < 120)
        return std::to_string(total) + " s";
    const long long minutes = total / 60;
    if (minutes < 60)
        return std::to_string(minutes) + " min";
    return std::to_string(minutes / 60) + " h " + std::to_string(minutes % 60) + " min";
}

// ---------------------------------------------------------------------------
// TelemetryChannel
// ---------------------------------------------------------------------------

void TelemetryChannel::push(TelemetryMessage msg)
{
    std::lock_guard lock(mutex);
    if (buffer.size() < capacity)
    {
        buffer.push_back(std::move(msg));
        write_pos = buffer.size();
    }
    else
    {
        size_t idx  = write_pos % capacity;
        buffer[idx] = std::move(msg);
        write_pos++;
    }
    count++;
}

std::vector<TelemetryMessage> TelemetryChannel::snapshot() const
{
    std::lock_guard lock(mutex);
    if (buffer.size() < capacity)
        return buffer;

    // Reconstruct in order.
    std::vector<TelemetryMessage> result;
    result.reserve(capacity);
    size_t start = write_pos % capacity;
    for (size_t i = 0; i < capacity; ++i)
        result.push_back(buffer[(start + i) % capacity]);
    return result;
}

TelemetryMessage TelemetryChannel::latest() const
{
    std::lock_guard lock(mutex);
    if (buffer.empty())
        return {};
    if (buffer.size() < capacity)
        return buffer.back();
    return buffer[(write_pos - 1) % capacity];
}

uint64_t TelemetryChannel::sequence() const
{
    std::lock_guard lock(mutex);
    return count;
}

size_t TelemetryChannel::read_since(uint64_t& cursor, std::vector<TelemetryMessage>& out) const
{
    std::lock_guard lock(mutex);
    const size_t    held = buffer.size();
    if (held == 0 || cursor >= count)
    {
        cursor = (std::max<uint64_t>)(cursor, count);
        return 0;
    }

    // Sequence number of the oldest message still in the ring; anything older
    // was overwritten.
    const uint64_t oldest_seq = count - held;
    const uint64_t first      = (std::max)(cursor, oldest_seq);
    const size_t   skip       = static_cast<size_t>(first - oldest_seq);
    const size_t   start      = held < capacity ? 0 : write_pos % capacity;
    const size_t   n          = held - skip;

    out.reserve(out.size() + n);
    for (size_t i = 0; i < n; ++i)
        out.push_back(buffer[(start + skip + i) % held]);
    cursor = count;
    return n;
}

void TelemetryChannel::set_capacity(size_t new_capacity)
{
    std::lock_guard lock(mutex);
    new_capacity = (std::max<size_t>)(new_capacity, 1);
    if (new_capacity == capacity)
        return;

    // Linearise (oldest first), then keep the newest `new_capacity`.
    std::vector<TelemetryMessage> ordered;
    const size_t                  held  = buffer.size();
    const size_t                  start = held < capacity ? 0 : write_pos % capacity;
    const size_t                  keep  = (std::min)(held, new_capacity);
    ordered.reserve(keep);
    for (size_t i = held - keep; i < held; ++i)
        ordered.push_back(std::move(buffer[(start + i) % held]));

    buffer    = std::move(ordered);
    write_pos = buffer.size();
    capacity  = new_capacity;
}

// ---------------------------------------------------------------------------
// Px4Bridge — construction / destruction
// ---------------------------------------------------------------------------

Px4Bridge::Px4Bridge() = default;

Px4Bridge::~Px4Bridge()
{
    shutdown();
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

bool Px4Bridge::init(const MavlinkEndpoint& endpoint)
{
    if (is_active())
    {
        set_error("Px4Bridge: already initialised");
        return false;
    }

    endpoint_ = endpoint;
    host_     = endpoint.type == MavlinkLinkType::Serial ? endpoint.device : endpoint.host;
    set_state(BridgeState::Disconnected);
    return true;
}

bool Px4Bridge::init(const std::string& host, uint16_t port)
{
    MavlinkEndpoint endpoint;
    endpoint.port = port;
    if (!init(endpoint))
        return false;
    host_ = host;
    return true;
}

bool Px4Bridge::start()
{
    if (is_active())
    {
        set_error("Px4Bridge: cannot start from state " + std::string(bridge_state_name(state())));
        return false;
    }

    set_error({});
    set_state(BridgeState::Connecting);
    stop_requested_.store(false, std::memory_order_relaxed);
    transport_ = make_mavlink_transport(endpoint_);

    // Binding a port takes no time, and a port in use is worth an immediate
    // answer.  The thread opens every other kind of link.
    const bool open_here = endpoint_.type == MavlinkLinkType::UdpListen;
    if (open_here)
    {
        std::string error;
        if (!transport_->open(stop_requested_, error))
        {
            set_error("Px4Bridge: " + error);
            transport_.reset();
            set_state(BridgeState::Disconnected);
            return false;
        }
        local_port_ = transport_->local_port();
    }

    begin_session();
    stream_.clear();
    last_heartbeat_s_ = -1e9;
    {
        const std::lock_guard lock(request_mutex_);
        request_queue_.clear();
    }
    if (open_here)
        set_state(BridgeState::Connected);
    recv_thread_ = std::thread(&Px4Bridge::receive_thread_func, this);

    return true;
}

void Px4Bridge::shutdown()
{
    if (!is_active())
        return;

    stop_requested_.store(true, std::memory_order_relaxed);
    if (recv_thread_.joinable())
        recv_thread_.join();
    transport_.reset();

    set_state(BridgeState::ShuttingDown);
    set_state(BridgeState::Stopped);
}

// ---------------------------------------------------------------------------
// Data access
// ---------------------------------------------------------------------------

std::string qualified_channel_name(std::string_view message, uint8_t sysid, uint8_t compid)
{
    return std::string(message) + "@" + std::to_string(sysid) + ":" + std::to_string(compid);
}

Px4Bridge::ChannelKey Px4Bridge::channel_key(uint8_t  sysid,
                                             uint8_t  compid,
                                             uint32_t msg_id,
                                             size_t   instance)
{
    return (static_cast<uint64_t>(instance) << KEY_INSTANCE_SHIFT)
           | (static_cast<uint64_t>(sysid) << 40) | (static_cast<uint64_t>(compid) << 32) | msg_id;
}

Px4Bridge::ChannelKey Px4Bridge::key_of(const TelemetryMessage& msg, std::string& instance)
{
    const ChannelKey source = channel_key(msg.sysid, msg.compid, msg.msg_id);
    if (instance.empty())
        return source;
    std::vector<std::string>& known = instances_[source];
    auto                      it    = std::find(known.begin(), known.end(), instance);
    if (it == known.end() && known.size() >= MAX_INSTANCES)
    {
        instance = "(more)";
        it       = std::find(known.begin(), known.end(), instance);
    }
    if (it == known.end())
        it = known.insert(known.end(), instance);
    return channel_key(msg.sysid,
                       msg.compid,
                       msg.msg_id,
                       static_cast<size_t>(it - known.begin()) + 1);
}

const TelemetryChannel* Px4Bridge::find_channel(std::string_view name) const
{
    // MESSAGE, MESSAGE/instance, and either of them with @system:component.
    const size_t           at    = name.rfind('@');
    const std::string_view plain = name.substr(0, at);
    const size_t           slash = plain.find('/');
    const MavMessageDef*   def   = find_mav_message(plain.substr(0, slash));
    const std::string      instance =
        slash == std::string_view::npos ? std::string() : std::string(plain.substr(slash + 1));
    if (!def)
        return nullptr;

    const auto channel = [&](ChannelKey key) -> const TelemetryChannel*
    {
        const auto it = channels_.find(key);
        return it == channels_.end() ? nullptr : it->second.get();
    };
    if (at == std::string_view::npos)
    {
        const auto it = plain_names_.find({def->id, instance});
        return it == plain_names_.end() ? nullptr : channel(it->second.current);
    }

    const char* const end    = name.data() + name.size();
    uint8_t           sysid  = 0;
    uint8_t           compid = 0;
    const auto        s      = std::from_chars(name.data() + at + 1, end, sysid);
    if (s.ec != std::errc() || s.ptr == end || *s.ptr != ':')
        return nullptr;
    const auto comp = std::from_chars(s.ptr + 1, end, compid);
    if (comp.ec != std::errc() || comp.ptr != end)
        return nullptr;
    const ChannelKey source = channel_key(sysid, compid, def->id);
    const auto       found  = instances_.find(source);
    if (found == instances_.end())
        return instance.empty() ? channel(source) : nullptr;
    const std::vector<std::string>& known = found->second;
    auto                            it    = known.begin();
    if (!instance.empty())
        it = std::find(known.begin(), known.end(), instance);
    else if (!has_named_instances(*def))
        it = std::min_element(known.begin(), known.end(), number_before);
    if (it == known.end())
        return nullptr;
    return channel(
        channel_key(sysid, compid, def->id, static_cast<size_t>(it - known.begin()) + 1));
}

std::vector<std::pair<std::string, const TelemetryChannel*>> Px4Bridge::listed_channels() const
{
    // Per message: the newest connection that had it, and what it had there.
    struct Seen
    {
        uint32_t              session{0};
        std::set<uint16_t>    sources;
        std::set<std::string> instances;
    };
    std::unordered_map<uint32_t, Seen> by_message;
    for (const auto& entry : channels_)
    {
        const TelemetryChannel& ch = *entry.second;
        Seen&                   s  = by_message[ch.msg_id];
        if (ch.session > s.session)
            s = {ch.session, {}, {}};
        if (ch.session < s.session)
            continue;
        s.sources.insert(static_cast<uint16_t>((ch.sysid << 8) | ch.compid));
        s.instances.insert(ch.instance);
    }

    std::vector<std::pair<std::string, const TelemetryChannel*>> result;
    result.reserve(channels_.size());
    for (const auto& entry : channels_)
    {
        const TelemetryChannel& ch = *entry.second;
        const Seen&             s  = by_message[ch.msg_id];
        if (ch.session != s.session)
            continue;
        std::string name = ch.name;
        if (!ch.instance.empty() && (ch.named || s.instances.size() > 1))
            name += "/" + ch.instance;
        if (s.sources.size() > 1)
            name = qualified_channel_name(name, ch.sysid, ch.compid);
        result.emplace_back(std::move(name), &ch);
    }
    return result;
}

std::vector<std::string> Px4Bridge::channel_names() const
{
    std::vector<std::string> names;
    {
        const std::lock_guard lock(channels_mutex_);
        for (auto& entry : listed_channels())
            names.push_back(std::move(entry.first));
    }
    std::sort(names.begin(), names.end());
    return names;
}

std::vector<TelemetryChannelInfo> Px4Bridge::channel_infos() const
{
    std::vector<TelemetryChannelInfo> infos;
    {
        const std::lock_guard lock(channels_mutex_);
        for (auto& [name, ch] : listed_channels())
        {
            TelemetryChannelInfo info;
            info.name     = std::move(name);
            info.message  = ch->name;
            info.instance = ch->instance;
            info.msg_id   = ch->msg_id;
            info.sysid    = ch->sysid;
            info.compid   = ch->compid;
            info.rate_hz  = ch->rate_hz.load(std::memory_order_relaxed);
            info.count    = ch->sequence();
            infos.push_back(std::move(info));
        }
    }
    std::sort(infos.begin(),
              infos.end(),
              [](const TelemetryChannelInfo& a, const TelemetryChannelInfo& b)
              {
                  const auto message_a = std::tie(a.sysid, a.compid, a.message);
                  const auto message_b = std::tie(b.sysid, b.compid, b.message);
                  if (message_a != message_b)
                      return message_a < message_b;
                  const MavMessageDef* def = find_mav_message(a.msg_id);
                  return def && has_named_instances(*def) ? a.instance < b.instance
                                                          : number_before(a.instance, b.instance);
              });
    return infos;
}

std::vector<TelemetryMessage> Px4Bridge::channel_snapshot(const std::string& name) const
{
    const std::lock_guard   lock(channels_mutex_);
    const TelemetryChannel* ch = find_channel(name);
    return ch ? ch->snapshot() : std::vector<TelemetryMessage>{};
}

size_t Px4Bridge::channel_read_since(const std::string&             name,
                                     uint64_t&                      cursor,
                                     std::vector<TelemetryMessage>& out) const
{
    const TelemetryChannel* ch = nullptr;
    {
        const std::lock_guard lock(channels_mutex_);
        ch = find_channel(name);
    }
    // Channels are never erased, so the pointer outlives the lock.
    if (!ch)
        return 0;

    // Before the read: a message that comes during it is read or wakes the reader.
    ch->awaited.store(true, std::memory_order_release);

    const uint64_t owner = static_cast<uint64_t>(ch->uid) << CURSOR_COUNT_BITS;
    uint64_t       count = cursor & CURSOR_COUNT_MASK;
    if (cursor != 0 && (cursor & ~CURSOR_COUNT_MASK) != owner)
    {
        // The name means another source now.  Its history lies in the past of
        // what the reader already has, so only its new messages are delivered.
        count = ch->sequence();
    }
    const size_t added = ch->read_since(count, out);
    cursor             = owner | count;
    return added;
}

std::optional<TelemetryMessage> Px4Bridge::channel_latest(const std::string& name) const
{
    const std::lock_guard   lock(channels_mutex_);
    const TelemetryChannel* ch = find_channel(name);
    if (!ch)
        return std::nullopt;
    auto msg = ch->latest();
    if (msg.name.empty())
        return std::nullopt;
    return msg;
}

// ---------------------------------------------------------------------------
// receive_thread_func
// ---------------------------------------------------------------------------

void Px4Bridge::receive_thread_func()
{
    using Clock        = std::chrono::steady_clock;
    auto seconds_since = [](Clock::time_point t)
    { return std::chrono::duration<double>(Clock::now() - t).count(); };

    bool              is_open = endpoint_.type == MavlinkLinkType::UdpListen;   // by start()
    Clock::time_point last_data;
    uint8_t           buf[4096];

    if (is_open)
        begin_listening();

    while (!stop_requested_.load(std::memory_order_relaxed))
    {
        std::string error;
        if (!is_open)
        {
            is_open = transport_->open(stop_requested_, error);
            if (!is_open)
            {
                if (stop_requested_.load(std::memory_order_relaxed))
                    break;
                set_error(std::move(error));
                const auto failed = Clock::now();
                while (seconds_since(failed) < RETRY_S
                       && !stop_requested_.load(std::memory_order_relaxed))
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(READ_TIMEOUT_MS));
                    tick();
                }
                continue;
            }
            set_error({});
            stream_.clear();
            last_heartbeat_s_ = -1e9;
            begin_listening();
        }

        const int n = transport_->read(buf, sizeof(buf), READ_TIMEOUT_MS, error);
        if (n < 0)
        {
            transport_->close();
            is_open = false;
            set_error(std::move(error));
            set_state(BridgeState::Connecting);
            continue;
        }
        if (n > 0)
        {
            last_data           = Clock::now();
            const size_t frames = transport_->is_stream()
                                      ? process_stream(buf, static_cast<size_t>(n))
                                      : process_datagram(buf, static_cast<size_t>(n));
            if (frames > 0)
                transport_->accept_sender();
        }
        else if (!stream_.empty() && seconds_since(last_data) > STREAM_GAP_S)
        {
            const std::vector<uint8_t> rest = std::move(stream_);
            stream_.clear();
            process_datagram(rest.data(), rest.size());
        }

        send_pending(now_s());

        // Also runs when nothing arrived, so the rate decays to 0 and the
        // link-lost timeout fires.
        tick();
    }

    transport_->close();
}

// ---------------------------------------------------------------------------
// Sending
// ---------------------------------------------------------------------------

void Px4Bridge::send_pending(double now)
{
    if (send_heartbeat() && now - last_heartbeat_s_ >= HEARTBEAT_PERIOD_S)
    {
        const auto frame = encode_gcs_heartbeat(send_seq_);
        if (transport_->write(frame.data(), frame.size()))
        {
            ++send_seq_;
            frames_sent_.fetch_add(1, std::memory_order_relaxed);
            last_heartbeat_s_ = now;
        }
    }

    std::vector<RateRequest> requests;
    {
        const std::lock_guard lock(request_mutex_);
        requests.swap(request_queue_);
    }
    for (RateRequest& r : requests)
    {
        bool sent = false;
        if (rate_requests_allowed())
        {
            int32_t interval_us = 0;
            if (r.rate_hz < 0.0)
                interval_us = -1;
            else if (r.rate_hz > 0.0)
                interval_us =
                    static_cast<int32_t>(std::clamp(std::round(1e6 / r.rate_hz), 1.0, 2e9));
            const auto frame =
                encode_set_message_interval(send_seq_, r.sysid, r.compid, r.msg_id, interval_us);
            sent = transport_->write(frame.data(), frame.size());
        }
        if (sent)
        {
            ++send_seq_;
            frames_sent_.fetch_add(1, std::memory_order_relaxed);
        }
        r.state = sent ? RateRequest::State::Sent : RateRequest::State::NotSent;
        const std::lock_guard lock(request_mutex_);
        last_request_ = r;
    }
}

bool Px4Bridge::request_message_rate(uint8_t sysid, uint8_t compid, uint32_t msg_id, double rate_hz)
{
    if (!rate_requests_allowed() || !is_connected() || !find_mav_message(msg_id)
        || !std::isfinite(rate_hz))
        return false;

    RateRequest r;
    r.state   = RateRequest::State::Queued;
    r.sysid   = sysid;
    r.compid  = compid;
    r.msg_id  = msg_id;
    r.rate_hz = rate_hz;
    const std::lock_guard lock(request_mutex_);
    request_queue_.push_back(r);
    last_request_ = r;
    return true;
}

RateRequest Px4Bridge::last_rate_request() const
{
    const std::lock_guard lock(request_mutex_);
    return last_request_;
}

void Px4Bridge::handle_command_ack(const TelemetryMessage& msg)
{
    if (static_cast<int>(value_of(msg, "command", 0.0)) != MAV_CMD_SET_MESSAGE_INTERVAL)
        return;
    const double target = value_of(msg, "target_system", 0.0);
    if (target != 0.0 && target != static_cast<double>(SPECTRA_MAV_SYSID))
        return;   // the answer to another ground station

    const int             result = static_cast<int>(value_of(msg, "result", 0.0));
    const std::lock_guard lock(request_mutex_);
    if (last_request_.state != RateRequest::State::Sent || last_request_.sysid != msg.sysid)
        return;
    last_request_.result = result;
    last_request_.state = result == 0 ? RateRequest::State::Accepted : RateRequest::State::Rejected;
}

// ---------------------------------------------------------------------------
// Time base, link state, rate
// ---------------------------------------------------------------------------

double Px4Bridge::now_s() const
{
    if (clock_)
        return clock_();
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void Px4Bridge::set_clock(ClockFn clock)
{
    clock_           = std::move(clock);
    session_started_ = false;
    reset_session(false);
}

// A new connection.  The time origin is kept after the first one, so X keeps
// growing across a disconnect / reconnect and the channel histories, plot
// manager cursors and rendered series stay sorted; only loss counting and the
// per-source time anchors start afresh (a restarted vehicle re-anchors on the
// receive clock, which is continuous).
void Px4Bridge::begin_session()
{
    reset_session(session_started_);
    session_started_ = true;
    const std::lock_guard lock(channels_mutex_);
    ++session_;
}

// X starts near 0 (unless `keep_origin`) and loss counting starts afresh.
void Px4Bridge::reset_session(bool keep_origin)
{
    if (!keep_origin)
        origin_s_ = now_s();
    last_frame_s_.store(now_s(), std::memory_order_relaxed);
    last_rate_s_     = now_s();
    rate_prev_total_ = total_msg_count_.load(std::memory_order_relaxed);
    sources_.clear();
    anchors_.clear();
    clocks_.clear();
    packets_lost_.store(0, std::memory_order_relaxed);
    frames_received_.store(0, std::memory_order_relaxed);
    msg_rate_.store(0.0, std::memory_order_relaxed);
}

void Px4Bridge::begin_listening()
{
    const double now = now_s();
    last_frame_s_.store(now, std::memory_order_relaxed);
    last_rate_s_     = now;
    rate_prev_total_ = total_msg_count_.load(std::memory_order_relaxed);
    set_state(BridgeState::Listening);
}

void Px4Bridge::set_history_window(double seconds)
{
    history_window_s_.store((std::max)(seconds, 1.0), std::memory_order_relaxed);
}

double Px4Bridge::loss_percent() const
{
    const double lost  = static_cast<double>(packets_lost());
    const double total = lost + static_cast<double>(frames_received());
    return total > 0.0 ? 100.0 * lost / total : 0.0;
}

void Px4Bridge::tick()
{
    const double now = now_s();

    // Message rate and channel capacity, once per second of (injected) time.
    const double dt = now - last_rate_s_;
    if (dt >= 1.0 && state() == BridgeState::LinkLost)
        restart_rates(now);   // the silence is no part of the rate afterwards
    else if (dt >= 1.0)
    {
        const uint64_t total = total_msg_count_.load(std::memory_order_relaxed);
        msg_rate_.store(static_cast<double>(total - rate_prev_total_) / dt,
                        std::memory_order_relaxed);
        rate_prev_total_ = total;
        last_rate_s_     = now;

        // History by time: each channel keeps rate x window messages.
        const double    window = history_window();
        std::lock_guard lock(channels_mutex_);
        for (auto& entry : channels_)
        {
            TelemetryChannel& ch  = *entry.second;
            const uint64_t    seq = ch.sequence();

            // The ring must hold the last second's rate for the whole window.
            // A channel's first second counts from 0.
            auto&        samples = ch.rate_samples;
            const size_t held    = ch.rate_sample_count;
            const double rate =
                static_cast<double>(seq - (held > 0 ? samples[held - 1].count : 0)) / dt;
            const double want = std::ceil(rate * window);
            const size_t cap =
                static_cast<size_t>(std::clamp(want,
                                               static_cast<double>(kMinChannelCapacity),
                                               static_cast<double>(kMaxChannelCapacity)));
            if (cap > ch.capacity)   // grow only: a rate dip must not drop history
                ch.set_capacity(cap);

            // The shown rate is averaged over the samples kept, so that a message
            // sent once per second does not flicker between 0, 1 and 2 Hz.
            const auto [t0, n0] = held > 0 ? samples[0] : TelemetryChannel::RateSample{now - dt, 0};
            ch.rate_hz.store(static_cast<double>(seq - n0) / (now - t0), std::memory_order_relaxed);
            if (held == samples.size())
                std::move(samples.begin() + 1, samples.end(), samples.begin());
            else
                ++ch.rate_sample_count;
            samples[ch.rate_sample_count - 1] = {now, seq};
        }
    }

    // No valid frame for a while: the link is lost.
    if (state() == BridgeState::Receiving
        && now - last_frame_s_.load(std::memory_order_relaxed) >= kLinkTimeoutS)
    {
        restart_rates(now);
        set_state(BridgeState::LinkLost);
    }
}

void Px4Bridge::restart_rates(double now)
{
    msg_rate_.store(0.0, std::memory_order_relaxed);
    rate_prev_total_ = total_msg_count_.load(std::memory_order_relaxed);
    last_rate_s_     = now;

    const std::lock_guard lock(channels_mutex_);
    for (auto& entry : channels_)
    {
        TelemetryChannel& ch = *entry.second;
        ch.rate_hz.store(0.0, std::memory_order_relaxed);
        ch.rate_samples[0]   = {now, ch.sequence()};
        ch.rate_sample_count = 1;
    }
}

namespace
{

// Messages whose time stamp says when something happened, not when they were
// sent: PX4 repeats HOME_POSITION with the time at which home was set.
bool has_event_time(uint32_t msg_id)
{
    constexpr uint32_t kGpsGlobalOrigin = 49;
    constexpr uint32_t kHomePosition    = 242;
    return msg_id == kGpsGlobalOrigin || msg_id == kHomePosition;
}

// Seconds after which the time stamp `field` of a message starts again at 0
// (71.6 minutes for 32 bits of microseconds); 0 for a 64-bit one.
double stamp_wrap_s(uint32_t msg_id, std::string_view field, double unit_s)
{
    if (const MavMessageDef* def = find_mav_message(msg_id))
        for (const MavFieldDef& f : mav_fields(*def))
            if (field == f.name)
                return f.type == MavFieldType::U32 ? 4294967296.0 * unit_s : 0.0;
    return 0.0;
}

// The stamp `raw` with as many wraps added as bring it nearest to `reference`.
double unwrap_near(double raw, double wrap_s, double reference)
{
    if (wrap_s <= 0.0)
        return raw;
    return raw + wrap_s * std::max(0.0, std::round((reference - raw) / wrap_s));
}

}   // namespace

// X of a message: its own time stamp (time_boot_ms / time_usec) mapped by an
// offset fixed at the first message of its (sysid, compid) source, so X starts
// near 0 and does not shift when the ring wraps.  Messages without a time
// field, and those that carry the time of an event, use receive time since the
// session origin.
//
// The offset changes only when the vehicle's clock started again (a reboot),
// and a channel is only compared with itself: another message may carry an
// older stamp all the time.  One stamp older than the one before is a late
// datagram; when the next one goes on from there, it was a reboot.
double Px4Bridge::map_time(const TelemetryMessage& msg, ChannelKey key, double now_rel)
{
    // A step back smaller than this is reordering.
    constexpr double kBackS = 1.0;

    if (has_event_time(msg.msg_id))
        return now_rel;

    int              kind = 0;   // 1 = milliseconds, 2 = microseconds
    double           raw  = 0.0;
    std::string_view name;
    for (const auto& f : msg.fields)
    {
        if (f.name == "time_boot_ms" || f.name == "time_usec")
        {
            kind = f.name == "time_boot_ms" ? 1 : 2;
            name = f.name;
            raw  = f.value * (kind == 1 ? 1e-3 : 1e-6);
            break;
        }
    }
    if (kind == 0 || !(raw > 0.0))   // 0 or no value: the sender left the field empty
        return now_rel;

    // The two stamps can have different epochs, so each gets its own offset.
    const uint64_t shared = (static_cast<uint64_t>(msg.sysid) << 16)
                            | (static_cast<uint64_t>(msg.compid) << 8)
                            | static_cast<uint64_t>(kind);
    const uint64_t own        = (uint64_t{1} << 63) | key;
    auto [clock, first_of_id] = clocks_.try_emplace(own);
    ChannelClock& c           = clock->second;
    double        src         = raw;
    if (first_of_id)
    {
        c.anchor = shared;
        c.wrap_s = stamp_wrap_s(msg.msg_id, name, kind == 1 ? 1e-3 : 1e-6);
        // Some messages carry UTC in the field where the others have time since
        // boot.  A message that would land far from now gets an offset of its own.
        if (const auto it = anchors_.find(shared); it != anchors_.end())
        {
            src = unwrap_near(raw, c.wrap_s, it->second.last_src);
            if (std::abs(src + it->second.offset - now_rel) > 60.0)
            {
                c.anchor = own;
                src      = raw;
            }
        }
    }

    auto [it, fresh] = anchors_.try_emplace(c.anchor);
    TimeAnchor& a    = it->second;
    if (fresh)
        a.offset = now_rel - src;
    else if (!first_of_id && c.restarts != a.restarts)
        // Another message of this source showed that the clock started again.
        src = unwrap_near(raw, c.wrap_s, a.last_src);
    else if (!first_of_id)
    {
        src = unwrap_near(raw, c.wrap_s, c.last_src);
        // A wrap goes on where the stamps were.  Without that a small stamp after
        // a large one is a reboot shortly before the wrap was due.
        const bool wrapped =
            c.wrap_s > 0.0 && std::floor(src / c.wrap_s) > std::floor(c.last_src / c.wrap_s);
        const bool too_far =
            wrapped && src - c.last_src > 10.0 + 1.5 * std::max(0.0, now_rel - c.last_rx);
        if (too_far || src + kBackS < c.last_src)
        {
            if (!c.went_back || raw <= c.back_src)
            {
                c.went_back = true;
                c.back_src  = raw;
                return std::min(src, c.last_src) + a.offset;
            }
            src      = raw;
            a.offset = now_rel - src;
            ++a.restarts;
        }
    }
    c.went_back = false;
    c.restarts  = a.restarts;
    c.last_src  = src;
    c.last_rx   = now_rel;
    a.last_src  = src;
    return src + a.offset;
}

void Px4Bridge::track_sequence(uint8_t sysid, uint8_t compid, uint8_t seq)
{
    frames_received_.fetch_add(1, std::memory_order_relaxed);
    SourceSeq&   s   = sources_[static_cast<uint16_t>((sysid << 8) | compid)];
    const double now = now_s();
    if (s.seen)
    {
        const uint8_t gap = static_cast<uint8_t>(seq - static_cast<uint8_t>(s.last + 1));
        // A gap of 128 or more is a duplicate, a reordered frame or a restarted
        // sender, not that many lost packets.  A counter near 0 after a silence is a
        // vehicle that has rebooted.
        const bool rebooted = now - s.last_s > 1.0 && seq < 64;
        if (gap != 0 && gap < 128 && !rebooted)
            packets_lost_.fetch_add(gap, std::memory_order_relaxed);
    }
    s.seen   = true;
    s.last   = seq;
    s.last_s = now;
}

// ---------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------

size_t Px4Bridge::process_datagram(const uint8_t* data, size_t n)
{
    size_t frames = 0;
    scan_frames(data, n, true, frames);
    return frames;
}

size_t Px4Bridge::process_stream(const uint8_t* data, size_t n)
{
    size_t frames = 0;
    stream_.insert(stream_.end(), data, data + n);
    const size_t done = scan_frames(stream_.data(), stream_.size(), false, frames);
    stream_.erase(stream_.begin(), stream_.begin() + static_cast<std::ptrdiff_t>(done));
    return frames;
}

size_t Px4Bridge::scan_frames(const uint8_t* data, size_t n, bool last, size_t& frames)
{
    const double now    = now_s();
    size_t       offset = 0;
    while (offset < n)
    {
        if (data[offset] != STX_V1 && data[offset] != STX_V2)
        {
            offset++;
            continue;
        }

        TelemetryMessage   msg;
        MavlinkFrameStatus status   = MavlinkFrameStatus::Invalid;
        const size_t       consumed = decode_mavlink_frame(data + offset, n - offset, msg, &status);

        if (status == MavlinkFrameStatus::Incomplete && !last)
            break;   // goes on in the next piece of the stream
        if (status == MavlinkFrameStatus::UnknownId && offset + consumed < n)
        {
            // Nothing proves such a frame, so something must confirm it: another
            // one right behind it.
            const uint8_t next = data[offset + consumed];
            if (next != STX_V1 && next != STX_V2)
            {
                offset++;
                continue;
            }
        }
        if (consumed == 0)
        {
            if (status == MavlinkFrameStatus::BadCrc)
                crc_failures_.fetch_add(1, std::memory_order_relaxed);
            offset++;   // not a frame here: resync on the next byte
            continue;
        }

        offset += consumed;
        frames++;

        track_sequence(msg.sysid, msg.compid, msg.seq);
        if (status == MavlinkFrameStatus::UnknownId)
            unknown_messages_.fetch_add(1, std::memory_order_relaxed);
        else
            handle_message(std::move(msg), now);
    }

    if (frames > 0)
    {
        last_frame_s_.store(now, std::memory_order_relaxed);
        const BridgeState st = state();
        if (st == BridgeState::Listening || st == BridgeState::LinkLost)
            set_state(BridgeState::Receiving);
    }
    return offset;
}

void Px4Bridge::handle_message(TelemetryMessage msg, double now)
{
    msg.timestamp_us = static_cast<uint64_t>(now * 1e6);
    if (msg.msg_id == MSG_COMMAND_ACK)
        handle_command_ack(msg);

    ChannelKey        key = 0;
    TelemetryChannel& ch  = get_channel(msg, instance_of(msg), key);
    msg.time_s            = map_time(msg, key, now - origin_s_);
    ch.push(std::move(msg));
    total_msg_count_.fetch_add(1, std::memory_order_relaxed);
    if (on_new_data_ && ch.awaited.exchange(false, std::memory_order_acq_rel))
        on_new_data_();
}

TelemetryChannel& Px4Bridge::get_channel(const TelemetryMessage& msg,
                                         std::string             instance,
                                         ChannelKey&             key)
{
    const std::lock_guard lock(channels_mutex_);
    key = key_of(msg, instance);

    auto& slot = channels_[key];
    if (!slot)
    {
        const MavMessageDef* def = find_mav_message(msg.msg_id);
        slot                     = std::make_unique<TelemetryChannel>();
        slot->name               = std::string(msg.name);
        slot->msg_id             = msg.msg_id;
        slot->sysid              = msg.sysid;
        slot->compid             = msg.compid;
        slot->uid                = static_cast<uint32_t>(channels_.size() - 1);
        slot->instance           = instance;
        slot->named              = def && has_named_instances(*def);
    }
    slot->session = session_;

    // The plain name: whoever sends the message first.  Autopilots go before
    // other components, so that a ground station's or a companion computer's
    // heartbeat does not take the vehicle's place, and after a reconnect the
    // source the name had before gets it back when it is there.  Of its batteries or
    // sensors it means the one with the lowest number, whichever came first.
    const auto take_name = [&](const std::string& of)
    {
        auto [it, first] = plain_names_.try_emplace({msg.msg_id, of});
        PlainName& plain = it->second;
        if (first)
            plain.home = key;
        const auto compid_of = [](ChannelKey k) { return static_cast<uint8_t>(k >> 32); };
        const auto source_of = [](ChannelKey k)
        { return k & ((ChannelKey{1} << KEY_INSTANCE_SHIFT) - 1); };
        if ((msg.compid == 1 && compid_of(plain.home) != 1)
            || (source_of(key) == source_of(plain.home) && !slot->named
                && number_before(slot->instance, channels_[plain.home]->instance)))
            plain.home = key;
        if (first || plain.session != session_ || key == plain.home)
            plain.current = key;
        plain.session = session_;
    };
    take_name({});
    if (!slot->instance.empty())
        take_name(slot->instance);
    return *slot;
}

// ---------------------------------------------------------------------------
// set_state
// ---------------------------------------------------------------------------

void Px4Bridge::set_state(BridgeState s)
{
    state_.store(s, std::memory_order_release);
    if (state_cb_)
        state_cb_(s);
}

void Px4Bridge::set_error(std::string text)
{
    const std::lock_guard lock(error_mutex_);
    last_error_ = std::move(text);
}

std::string Px4Bridge::last_error() const
{
    const std::lock_guard lock(error_mutex_);
    return last_error_;
}

}   // namespace spectra::px4
