#include "px4_bridge.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <optional>

#if !defined(_WIN32)
    #include <arpa/inet.h>
    #include <netinet/in.h>
    #include <sys/socket.h>
    #include <unistd.h>
#else
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #pragma comment(lib, "ws2_32.lib")
#endif

namespace spectra::adapters::px4
{

// ---------------------------------------------------------------------------
// MAVLink v1/v2 frame constants
// ---------------------------------------------------------------------------

static constexpr uint8_t MAVLINK_STX_V1 = 0xFE;
static constexpr uint8_t MAVLINK_STX_V2 = 0xFD;

static constexpr uint8_t MAVLINK_IFLAG_SIGNED = 0x01;

// UDP receive buffer requested from the kernel.
static constexpr int kReceiveBufferBytes = 1 << 20;

// Minimal MAVLink message IDs for common PX4 telemetry.
// Full MAVLink parsing would require the full dialect; we extract a subset.
static constexpr uint32_t MAVLINK_MSG_HEARTBEAT           = 0;
static constexpr uint32_t MAVLINK_MSG_SYS_STATUS          = 1;
static constexpr uint32_t MAVLINK_MSG_ATTITUDE            = 30;
static constexpr uint32_t MAVLINK_MSG_LOCAL_POSITION_NED  = 32;
static constexpr uint32_t MAVLINK_MSG_GLOBAL_POSITION_INT = 33;
static constexpr uint32_t MAVLINK_MSG_GPS_RAW_INT         = 24;
static constexpr uint32_t MAVLINK_MSG_SCALED_IMU          = 26;
static constexpr uint32_t MAVLINK_MSG_RC_CHANNELS         = 65;
static constexpr uint32_t MAVLINK_MSG_SERVO_OUTPUT_RAW    = 36;
static constexpr uint32_t MAVLINK_MSG_VFR_HUD             = 74;
static constexpr uint32_t MAVLINK_MSG_HIGHRES_IMU         = 105;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static float read_f32_le(const uint8_t* p)
{
    float v = 0.0f;
    std::memcpy(&v, p, 4);
    return v;
}

static int32_t read_i32_le(const uint8_t* p)
{
    int32_t v = 0;
    std::memcpy(&v, p, 4);
    return v;
}

static uint32_t read_u32_le(const uint8_t* p)
{
    uint32_t v = 0;
    std::memcpy(&v, p, 4);
    return v;
}

static uint64_t read_u64_le(const uint8_t* p)
{
    uint64_t v = 0;
    std::memcpy(&v, p, 8);
    return v;
}

static int16_t read_i16_le(const uint8_t* p)
{
    int16_t v = 0;
    std::memcpy(&v, p, 2);
    return v;
}

static uint16_t read_u16_le(const uint8_t* p)
{
    uint16_t v = 0;
    std::memcpy(&v, p, 2);
    return v;
}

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
// init
// ---------------------------------------------------------------------------

bool Px4Bridge::init(const std::string& host, uint16_t port)
{
    if (state() != BridgeState::Disconnected && state() != BridgeState::Stopped)
    {
        last_error_ = "Px4Bridge: already initialised";
        return false;
    }

    host_ = host;
    port_ = port;
    set_state(BridgeState::Disconnected);
    return true;
}

// ---------------------------------------------------------------------------
// start
// ---------------------------------------------------------------------------

bool Px4Bridge::start()
{
    if (state() != BridgeState::Disconnected && state() != BridgeState::Stopped)
    {
        last_error_ =
            "Px4Bridge: cannot start from state " + std::string(bridge_state_name(state()));
        return false;
    }

    set_state(BridgeState::Connecting);

#if !defined(_WIN32)
    socket_fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (socket_fd_ < 0)
    {
        last_error_ = "Px4Bridge: socket creation failed";
        set_state(BridgeState::Disconnected);
        return false;
    }

    // Set receive timeout so the thread can check stop_requested_ periodically.
    struct timeval tv
    {
    };
    tv.tv_sec  = 0;
    tv.tv_usec = 100000;   // 100ms
    setsockopt(socket_fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    // A larger kernel buffer rides out bursts at high telemetry rates; the
    // default can be a few KiB.  Failure is harmless.
    int rcvbuf = kReceiveBufferBytes;
    setsockopt(socket_fd_, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

    struct sockaddr_in addr
    {
    };
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(port_);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (::bind(socket_fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0)
    {
        last_error_ = "Px4Bridge: bind failed on port " + std::to_string(port_);
        ::close(socket_fd_);
        socket_fd_ = -1;
        set_state(BridgeState::Disconnected);
        return false;
    }
#else
    WSADATA wsa_data;
    WSAStartup(MAKEWORD(2, 2), &wsa_data);
    socket_fd_ = static_cast<int>(::socket(AF_INET, SOCK_DGRAM, 0));
    if (socket_fd_ < 0)
    {
        last_error_ = "Px4Bridge: socket creation failed";
        set_state(BridgeState::Disconnected);
        return false;
    }

    DWORD timeout_ms = 100;
    setsockopt(socket_fd_,
               SOL_SOCKET,
               SO_RCVTIMEO,
               reinterpret_cast<char*>(&timeout_ms),
               sizeof(timeout_ms));

    int rcvbuf = kReceiveBufferBytes;
    setsockopt(socket_fd_,
               SOL_SOCKET,
               SO_RCVBUF,
               reinterpret_cast<const char*>(&rcvbuf),
               sizeof(rcvbuf));

    struct sockaddr_in addr
    {
    };
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(port_);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (::bind(socket_fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0)
    {
        last_error_ = "Px4Bridge: bind failed on port " + std::to_string(port_);
        closesocket(socket_fd_);
        socket_fd_ = -1;
        set_state(BridgeState::Disconnected);
        return false;
    }
#endif

    begin_session();
    set_state(BridgeState::Connected);
    stop_requested_.store(false, std::memory_order_relaxed);
    recv_thread_ = std::thread(&Px4Bridge::receive_thread_func, this);

    return true;
}

// ---------------------------------------------------------------------------
// shutdown
// ---------------------------------------------------------------------------

void Px4Bridge::shutdown()
{
    if (state() == BridgeState::Disconnected || state() == BridgeState::Stopped)
        return;

    set_state(BridgeState::ShuttingDown);
    stop_requested_.store(true, std::memory_order_relaxed);

    if (recv_thread_.joinable())
        recv_thread_.join();

#if !defined(_WIN32)
    if (socket_fd_ >= 0)
    {
        ::close(socket_fd_);
        socket_fd_ = -1;
    }
#else
    if (socket_fd_ >= 0)
    {
        closesocket(socket_fd_);
        socket_fd_ = -1;
    }
    WSACleanup();
#endif

    set_state(BridgeState::Stopped);
}

// ---------------------------------------------------------------------------
// Data access
// ---------------------------------------------------------------------------

std::vector<std::string> Px4Bridge::channel_names() const
{
    std::lock_guard          lock(channels_mutex_);
    std::vector<std::string> names;
    names.reserve(channels_.size());
    for (auto& [name, ch] : channels_)
        names.push_back(name);
    std::sort(names.begin(), names.end());
    return names;
}

std::vector<TelemetryMessage> Px4Bridge::channel_snapshot(const std::string& name) const
{
    std::lock_guard lock(channels_mutex_);
    auto            it = channels_.find(name);
    if (it == channels_.end())
        return {};
    return it->second->snapshot();
}

size_t Px4Bridge::channel_read_since(const std::string&             name,
                                     uint64_t&                      cursor,
                                     std::vector<TelemetryMessage>& out) const
{
    const TelemetryChannel* ch = nullptr;
    {
        std::lock_guard lock(channels_mutex_);
        auto            it = channels_.find(name);
        if (it == channels_.end())
            return 0;
        // Channels are never erased, so the pointer outlives the lock.
        ch = it->second.get();
    }
    return ch->read_since(cursor, out);
}

std::optional<TelemetryMessage> Px4Bridge::channel_latest(const std::string& name) const
{
    std::lock_guard lock(channels_mutex_);
    auto            it = channels_.find(name);
    if (it == channels_.end())
        return std::nullopt;
    auto msg = it->second->latest();
    if (msg.name.empty())
        return std::nullopt;
    return msg;
}

// ---------------------------------------------------------------------------
// receive_thread_func
// ---------------------------------------------------------------------------

void Px4Bridge::receive_thread_func()
{
    // Socket is open and bound: listening, but no valid frame seen yet.
    if (!stop_requested_.load(std::memory_order_relaxed))
        begin_listening();

    uint8_t recv_buf[2048];

    while (!stop_requested_.load(std::memory_order_relaxed))
    {
        int n = static_cast<int>(::recvfrom(socket_fd_,
                                            reinterpret_cast<char*>(recv_buf),
                                            sizeof(recv_buf),
                                            0,
                                            nullptr,
                                            nullptr));

        if (n > 0)
            process_datagram(recv_buf, static_cast<size_t>(n));

        // Also runs when nothing arrived, so the rate decays to 0 and the
        // link-lost timeout fires.
        tick();
    }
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
    if (dt >= 1.0)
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
            TelemetryChannel& ch   = *entry.second;
            const uint64_t    seq  = ch.sequence();
            const double      rate = static_cast<double>(seq - ch.rate_prev_count) / dt;
            ch.rate_prev_count     = seq;
            const double want      = std::ceil(rate * window);
            const size_t cap =
                static_cast<size_t>(std::clamp(want,
                                               static_cast<double>(kMinChannelCapacity),
                                               static_cast<double>(kMaxChannelCapacity)));
            if (cap > ch.capacity)   // grow only: a rate dip must not drop history
                ch.set_capacity(cap);
        }
    }

    // No valid frame for a while: the link is lost.
    if (state() == BridgeState::Receiving
        && now - last_frame_s_.load(std::memory_order_relaxed) >= kLinkTimeoutS)
    {
        msg_rate_.store(0.0, std::memory_order_relaxed);
        set_state(BridgeState::LinkLost);
    }
}

// X of a message: its own boot time (time_boot_ms / time_usec) mapped by an
// offset fixed at the first message of its (sysid, compid) source, so X starts
// near 0 and does not shift when the ring wraps.  Messages without a time
// field use receive time since the session origin.
double Px4Bridge::map_time(const TelemetryMessage& msg, double now_rel)
{
    int    kind = 0;   // 1 = milliseconds, 2 = microseconds
    double src  = 0.0;
    for (const auto& f : msg.fields)
    {
        if (f.name == "time_boot_ms")
        {
            kind = 1;
            src  = f.value * 1e-3;
            break;
        }
        if (f.name == "time_usec")
        {
            kind = 2;
            src  = f.value * 1e-6;
            break;
        }
    }
    if (kind == 0)
        return now_rel;

    // The two stamps can have different epochs, so each gets its own offset.
    const uint32_t key = (static_cast<uint32_t>(msg.sysid) << 16)
                         | (static_cast<uint32_t>(msg.compid) << 8) | static_cast<uint32_t>(kind);
    auto [it, fresh] = anchors_.try_emplace(key);
    TimeAnchor& a    = it->second;
    // First message, or the vehicle's clock jumped back (reboot): re-anchor.
    if (fresh || src + 1.0 < a.last_src)
        a.offset = now_rel - src;
    a.last_src = src;
    return src + a.offset;
}

void Px4Bridge::track_sequence(uint8_t sysid, uint8_t compid, uint8_t seq)
{
    frames_received_.fetch_add(1, std::memory_order_relaxed);
    SourceSeq& s = sources_[static_cast<uint16_t>((sysid << 8) | compid)];
    if (s.seen)
    {
        const uint8_t gap = static_cast<uint8_t>(seq - static_cast<uint8_t>(s.last + 1));
        // A gap of 128 or more is a duplicate, a reordered frame or a restarted
        // sender, not that many lost packets.
        if (gap != 0 && gap < 128)
            packets_lost_.fetch_add(gap, std::memory_order_relaxed);
    }
    s.seen = true;
    s.last = seq;
}

// ---------------------------------------------------------------------------
// process_datagram
// ---------------------------------------------------------------------------

size_t Px4Bridge::process_datagram(const uint8_t* data, size_t n)
{
    const double now    = now_s();
    size_t       frames = 0;
    size_t       offset = 0;
    while (offset < n)
    {
        if (data[offset] != MAVLINK_STX_V1 && data[offset] != MAVLINK_STX_V2)
        {
            offset++;
            continue;
        }

        TelemetryMessage   msg;
        MavlinkFrameStatus status   = MavlinkFrameStatus::Invalid;
        const size_t       consumed = decode_mavlink_frame(data + offset, n - offset, msg, &status);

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
        {
            unknown_messages_.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        const double now_rel = now - origin_s_;
        msg.timestamp_us     = static_cast<uint64_t>(now * 1e6);
        msg.time_s           = map_time(msg, now_rel);

        auto& ch = get_channel(msg.name);
        ch.push(std::move(msg));
        total_msg_count_.fetch_add(1, std::memory_order_relaxed);
    }

    if (frames > 0)
    {
        last_frame_s_.store(now, std::memory_order_relaxed);
        const BridgeState st = state();
        if (st == BridgeState::Listening || st == BridgeState::LinkLost)
            set_state(BridgeState::Receiving);
    }
    return frames;
}

// ---------------------------------------------------------------------------
// MAVLink CRC (X.25) and CRC_EXTRA
// ---------------------------------------------------------------------------

static uint16_t x25_accumulate(uint8_t b, uint16_t crc)
{
    uint8_t tmp = static_cast<uint8_t>(b ^ static_cast<uint8_t>(crc & 0xFF));
    tmp         = static_cast<uint8_t>(tmp ^ (tmp << 4));
    return static_cast<uint16_t>((crc >> 8) ^ (static_cast<uint16_t>(tmp) << 8)
                                 ^ (static_cast<uint16_t>(tmp) << 3) ^ (tmp >> 4));
}

// CRC_EXTRA per message id, computed from MAVLink message_definitions/v1.0
// (minimal.xml, standard.xml, common.xml) using the mavgen algorithm.
// Returns -1 for ids we do not decode.
static int crc_extra_for(uint32_t msg_id)
{
    switch (msg_id)
    {
        case MAVLINK_MSG_HEARTBEAT:
            return 50;
        case MAVLINK_MSG_SYS_STATUS:
            return 124;
        case MAVLINK_MSG_GPS_RAW_INT:
            return 24;
        case MAVLINK_MSG_SCALED_IMU:
            return 170;
        case MAVLINK_MSG_ATTITUDE:
            return 39;
        case MAVLINK_MSG_LOCAL_POSITION_NED:
            return 185;
        case MAVLINK_MSG_GLOBAL_POSITION_INT:
            return 104;
        case MAVLINK_MSG_SERVO_OUTPUT_RAW:
            return 222;
        case MAVLINK_MSG_RC_CHANNELS:
            return 118;
        case MAVLINK_MSG_VFR_HUD:
            return 20;
        case MAVLINK_MSG_HIGHRES_IMU:
            return 93;
        default:
            return -1;
    }
}

// ---------------------------------------------------------------------------
// decode_mavlink_frame
// ---------------------------------------------------------------------------

size_t decode_mavlink_frame(const uint8_t*      data,
                            size_t              len,
                            TelemetryMessage&   out,
                            MavlinkFrameStatus* status)
{
    MavlinkFrameStatus  dummy;
    MavlinkFrameStatus& st = status ? *status : dummy;
    st                     = MavlinkFrameStatus::Invalid;

    if (len < 8 || (data[0] != MAVLINK_STX_V1 && data[0] != MAVLINK_STX_V2))
        return 0;

    const bool v2 = (data[0] == MAVLINK_STX_V2);
    if (v2 && len < 12)
        return 0;   // shorter than the smallest v2 frame
    const uint8_t  payload_len = data[1];
    uint32_t       msg_id      = 0;
    const uint8_t* payload     = nullptr;
    size_t         header_len  = 0;   // STX .. last header byte
    size_t         frame_len   = 0;

    if (v2)
    {
        const uint8_t incompat = data[2];
        if (incompat & ~MAVLINK_IFLAG_SIGNED)
            return 0;
        header_len = 10;
        msg_id     = static_cast<uint32_t>(data[7]) | (static_cast<uint32_t>(data[8]) << 8)
                 | (static_cast<uint32_t>(data[9]) << 16);
        frame_len = 12u + payload_len + ((incompat & MAVLINK_IFLAG_SIGNED) ? 13u : 0u);
    }
    else
    {
        header_len = 6;
        msg_id     = data[5];
        frame_len  = 8u + payload_len;
    }
    payload = data + header_len;

    // Sequence, system and component ids sit right before the message id.
    const uint8_t seq    = data[v2 ? 4 : 2];
    const uint8_t sysid  = data[v2 ? 5 : 3];
    const uint8_t compid = data[v2 ? 6 : 4];

    if (frame_len > len)
        return 0;

    const int crc_extra = crc_extra_for(msg_id);
    if (crc_extra < 0)
    {
        // Structurally complete frame of an id we do not decode: its CRC
        // cannot be verified. Consume it so its payload is not rescanned.
        st         = MavlinkFrameStatus::UnknownId;
        out.msg_id = msg_id;
        out.seq    = seq;
        out.sysid  = sysid;
        out.compid = compid;
        return frame_len;
    }

    // X.25 over everything after STX up to the end of the payload, then CRC_EXTRA.
    uint16_t crc = 0xFFFF;
    for (size_t i = 1; i < header_len + payload_len; ++i)
        crc = x25_accumulate(data[i], crc);
    crc = x25_accumulate(static_cast<uint8_t>(crc_extra), crc);

    const uint8_t* crc_bytes = data + header_len + payload_len;
    if (crc != (static_cast<uint16_t>(crc_bytes[0]) | (static_cast<uint16_t>(crc_bytes[1]) << 8)))
    {
        st = MavlinkFrameStatus::BadCrc;
        return 0;
    }

    // MAVLink 2 senders strip trailing zero bytes: decode from a zero-extended copy.
    uint8_t buf[255] = {};
    std::memcpy(buf, payload, payload_len);
    const uint8_t* p = buf;

    out.msg_id = msg_id;
    out.seq    = seq;
    out.sysid  = sysid;
    out.compid = compid;
    out.timestamp_us =
        static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                  std::chrono::steady_clock::now().time_since_epoch())
                                  .count());

    switch (msg_id)
    {
        case MAVLINK_MSG_HEARTBEAT:
            out.name = "HEARTBEAT";
            out.fields.push_back({"custom_mode", static_cast<double>(read_u32_le(p))});
            out.fields.push_back({"type", static_cast<double>(p[4])});
            out.fields.push_back({"autopilot", static_cast<double>(p[5])});
            out.fields.push_back({"base_mode", static_cast<double>(p[6])});
            out.fields.push_back({"system_status", static_cast<double>(p[7])});
            out.fields.push_back({"mavlink_version", static_cast<double>(p[8])});
            break;

        case MAVLINK_MSG_ATTITUDE:
            out.name = "ATTITUDE";
            out.fields.push_back({"time_boot_ms", static_cast<double>(read_u32_le(p))});
            out.fields.push_back({"roll", static_cast<double>(read_f32_le(p + 4))});
            out.fields.push_back({"pitch", static_cast<double>(read_f32_le(p + 8))});
            out.fields.push_back({"yaw", static_cast<double>(read_f32_le(p + 12))});
            out.fields.push_back({"rollspeed", static_cast<double>(read_f32_le(p + 16))});
            out.fields.push_back({"pitchspeed", static_cast<double>(read_f32_le(p + 20))});
            out.fields.push_back({"yawspeed", static_cast<double>(read_f32_le(p + 24))});
            break;

        case MAVLINK_MSG_LOCAL_POSITION_NED:
            out.name = "LOCAL_POSITION_NED";
            out.fields.push_back({"time_boot_ms", static_cast<double>(read_u32_le(p))});
            out.fields.push_back({"x", static_cast<double>(read_f32_le(p + 4))});
            out.fields.push_back({"y", static_cast<double>(read_f32_le(p + 8))});
            out.fields.push_back({"z", static_cast<double>(read_f32_le(p + 12))});
            out.fields.push_back({"vx", static_cast<double>(read_f32_le(p + 16))});
            out.fields.push_back({"vy", static_cast<double>(read_f32_le(p + 20))});
            out.fields.push_back({"vz", static_cast<double>(read_f32_le(p + 24))});
            break;

        case MAVLINK_MSG_GLOBAL_POSITION_INT:
            out.name = "GLOBAL_POSITION_INT";
            out.fields.push_back({"time_boot_ms", static_cast<double>(read_u32_le(p))});
            out.fields.push_back({"lat", static_cast<double>(read_i32_le(p + 4)) * 1e-7});
            out.fields.push_back({"lon", static_cast<double>(read_i32_le(p + 8)) * 1e-7});
            out.fields.push_back({"alt", static_cast<double>(read_i32_le(p + 12)) * 1e-3});
            out.fields.push_back({"relative_alt", static_cast<double>(read_i32_le(p + 16)) * 1e-3});
            out.fields.push_back({"vx", static_cast<double>(read_i16_le(p + 20)) * 0.01});
            out.fields.push_back({"vy", static_cast<double>(read_i16_le(p + 22)) * 0.01});
            out.fields.push_back({"vz", static_cast<double>(read_i16_le(p + 24)) * 0.01});
            out.fields.push_back({"hdg", static_cast<double>(read_u16_le(p + 26)) * 0.01});
            break;

        case MAVLINK_MSG_GPS_RAW_INT:
            out.name = "GPS_RAW_INT";
            out.fields.push_back({"time_usec", static_cast<double>(read_u64_le(p))});
            out.fields.push_back({"lat", static_cast<double>(read_i32_le(p + 8)) * 1e-7});
            out.fields.push_back({"lon", static_cast<double>(read_i32_le(p + 12)) * 1e-7});
            out.fields.push_back({"alt", static_cast<double>(read_i32_le(p + 16)) * 1e-3});
            out.fields.push_back({"eph", static_cast<double>(read_u16_le(p + 20))});
            out.fields.push_back({"epv", static_cast<double>(read_u16_le(p + 22))});
            out.fields.push_back({"vel", static_cast<double>(read_u16_le(p + 24))});
            out.fields.push_back({"cog", static_cast<double>(read_u16_le(p + 26))});
            out.fields.push_back({"fix_type", static_cast<double>(p[28])});
            out.fields.push_back({"satellites_visible", static_cast<double>(p[29])});
            break;

        case MAVLINK_MSG_HIGHRES_IMU:
            out.name = "HIGHRES_IMU";
            out.fields.push_back({"time_usec", static_cast<double>(read_u64_le(p))});
            out.fields.push_back({"xacc", static_cast<double>(read_f32_le(p + 8))});
            out.fields.push_back({"yacc", static_cast<double>(read_f32_le(p + 12))});
            out.fields.push_back({"zacc", static_cast<double>(read_f32_le(p + 16))});
            out.fields.push_back({"xgyro", static_cast<double>(read_f32_le(p + 20))});
            out.fields.push_back({"ygyro", static_cast<double>(read_f32_le(p + 24))});
            out.fields.push_back({"zgyro", static_cast<double>(read_f32_le(p + 28))});
            out.fields.push_back({"xmag", static_cast<double>(read_f32_le(p + 32))});
            out.fields.push_back({"ymag", static_cast<double>(read_f32_le(p + 36))});
            out.fields.push_back({"zmag", static_cast<double>(read_f32_le(p + 40))});
            out.fields.push_back({"abs_pressure", static_cast<double>(read_f32_le(p + 44))});
            out.fields.push_back({"diff_pressure", static_cast<double>(read_f32_le(p + 48))});
            out.fields.push_back({"pressure_alt", static_cast<double>(read_f32_le(p + 52))});
            out.fields.push_back({"temperature", static_cast<double>(read_f32_le(p + 56))});
            break;

        case MAVLINK_MSG_VFR_HUD:
            out.name = "VFR_HUD";
            out.fields.push_back({"airspeed", static_cast<double>(read_f32_le(p))});
            out.fields.push_back({"groundspeed", static_cast<double>(read_f32_le(p + 4))});
            out.fields.push_back({"alt", static_cast<double>(read_f32_le(p + 8))});
            out.fields.push_back({"climb", static_cast<double>(read_f32_le(p + 12))});
            out.fields.push_back({"heading", static_cast<double>(read_i16_le(p + 16))});
            out.fields.push_back({"throttle", static_cast<double>(read_u16_le(p + 18))});
            break;

        case MAVLINK_MSG_SYS_STATUS:
            out.name = "SYS_STATUS";
            // Wire order is by descending field size: load @12, voltage @14,
            // current @16, battery_remaining (int8) @30.
            out.fields.push_back({"load", static_cast<double>(read_u16_le(p + 12))});
            out.fields.push_back(
                {"voltage_battery", static_cast<double>(read_u16_le(p + 14)) * 0.001});
            out.fields.push_back(
                {"current_battery", static_cast<double>(read_i16_le(p + 16)) * 0.01});
            out.fields.push_back(
                {"battery_remaining", static_cast<double>(static_cast<int8_t>(p[30]))});
            break;

        case MAVLINK_MSG_SCALED_IMU:
            out.name = "SCALED_IMU";
            out.fields.push_back({"time_boot_ms", static_cast<double>(read_u32_le(p))});
            out.fields.push_back({"xacc", static_cast<double>(read_i16_le(p + 4)) * 0.001});
            out.fields.push_back({"yacc", static_cast<double>(read_i16_le(p + 6)) * 0.001});
            out.fields.push_back({"zacc", static_cast<double>(read_i16_le(p + 8)) * 0.001});
            out.fields.push_back({"xgyro", static_cast<double>(read_i16_le(p + 10)) * 0.001});
            out.fields.push_back({"ygyro", static_cast<double>(read_i16_le(p + 12)) * 0.001});
            out.fields.push_back({"zgyro", static_cast<double>(read_i16_le(p + 14)) * 0.001});
            out.fields.push_back({"xmag", static_cast<double>(read_i16_le(p + 16)) * 0.001});
            out.fields.push_back({"ymag", static_cast<double>(read_i16_le(p + 18)) * 0.001});
            out.fields.push_back({"zmag", static_cast<double>(read_i16_le(p + 20)) * 0.001});
            break;

        case MAVLINK_MSG_RC_CHANNELS:
            out.name = "RC_CHANNELS";
            out.fields.push_back({"time_boot_ms", static_cast<double>(read_u32_le(p))});
            out.fields.push_back({"chancount", static_cast<double>(p[40])});
            out.fields.push_back({"rssi", static_cast<double>(p[41])});
            for (int i = 0; i < 18; ++i)
            {
                out.fields.push_back({"chan" + std::to_string(i + 1) + "_raw",
                                      static_cast<double>(read_u16_le(p + 4 + i * 2))});
            }
            break;

        case MAVLINK_MSG_SERVO_OUTPUT_RAW:
            out.name = "SERVO_OUTPUT_RAW";
            out.fields.push_back({"time_usec", static_cast<double>(read_u32_le(p))});
            out.fields.push_back({"port", static_cast<double>(p[20])});
            for (int i = 0; i < 8; ++i)
            {
                out.fields.push_back({"servo" + std::to_string(i + 1) + "_raw",
                                      static_cast<double>(read_u16_le(p + 4 + i * 2))});
            }
            break;

        default:
            // Unreachable: ids without a CRC_EXTRA are rejected above.
            break;
    }

    st = MavlinkFrameStatus::Ok;
    return frame_len;
}

// ---------------------------------------------------------------------------
// get_channel
// ---------------------------------------------------------------------------

TelemetryChannel& Px4Bridge::get_channel(const std::string& name)
{
    std::lock_guard lock(channels_mutex_);
    auto            it = channels_.find(name);
    if (it != channels_.end())
        return *it->second;

    auto ch         = std::make_unique<TelemetryChannel>();
    ch->name        = name;
    auto& ref       = *ch;
    channels_[name] = std::move(ch);
    return ref;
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

}   // namespace spectra::adapters::px4
