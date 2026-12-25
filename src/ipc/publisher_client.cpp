#include <memory>
#include <spectra/topic.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <spectra/logger.hpp>

#include "codec.hpp"
#include "message.hpp"
#include "transport.hpp"

namespace spectra
{

namespace
{

ipc::TopicKind to_ipc_kind(Publisher::Kind k)
{
    return (k == Publisher::Kind::Scalar3D) ? ipc::TopicKind::Scalar3D : ipc::TopicKind::Scalar2D;
}

size_t stride_for(Publisher::Kind k)
{
    return (k == Publisher::Kind::Scalar3D) ? 3u : 2u;
}

// Candidate socket paths, in the order they should be tried:
//   1. explicit_path (user-supplied, or $SPECTRA_SOCKET) — the only candidate
//   2. spectra-*.sock in the runtime dir, newest first (broker discovery);
//      stale sockets left by crashed processes are skipped by trying the next
//   3. ipc::default_socket_path() as a last resort
std::vector<std::string> resolve_socket_candidates(const std::string& explicit_path)
{
    if (!explicit_path.empty())
        return {explicit_path};
    if (const char* env = std::getenv("SPECTRA_SOCKET"); env && *env)
        return {std::string(env)};
    auto candidates = ipc::broker_sockets();
    if (candidates.empty())
        candidates.push_back(ipc::default_socket_path());
    return candidates;
}

// Upper bound on how long the publisher waits for any broker reply
// (WELCOME, RESP_OK/RESP_ERR) so a wrong or wedged peer cannot hang the caller.
constexpr int PUBLISHER_REPLY_TIMEOUT_MS = 2000;

}   // namespace

struct Publisher::Impl
{
    std::unique_ptr<ipc::Connection> conn;
    std::string                      name;
    Kind                             kind            = Kind::Scalar2D;
    uint64_t                         next_request_id = 1;
    ipc::SessionId                   session_id      = ipc::INVALID_SESSION;

    // Reconnect state (set by create()).
    // explicit_socket_path is non-empty when the user pinned a specific path
    // (either via Options::socket_path or $SPECTRA_SOCKET). When empty, each
    // reconnect re-discovers the freshest spectra-*.sock so the publisher
    // follows broker PID changes across restarts.
    std::string                                explicit_socket_path;
    std::string                                socket_path;
    std::string                                unit;
    uint32_t                                   ring_capacity = 4096;
    uint64_t                                   dropped       = 0;
    uint64_t                                   unanswered    = 0;   // id of a late request
    std::string                                refusal;             // the last one reported
    std::chrono::steady_clock::time_point      next_reconnect_attempt;
    static constexpr std::chrono::milliseconds reconnect_backoff{500};

    // Establish socket + HELLO + DECLARE_TOPIC.  Replaces any existing
    // connection.  Returns true on success.
    bool connect_and_declare()
    {
        conn.reset();

        // Re-resolve the candidates on every attempt so we pick up the new
        // broker PID after a Spectra restart.  Try each one in turn: the
        // newest socket file may be stale (crashed process) or not a broker.
        for (const auto& path : resolve_socket_candidates(explicit_socket_path))
        {
            socket_path = path;
            if (try_connect_and_declare(path))
                return true;
        }
        return false;
    }

    bool try_connect_and_declare(const std::string& path)
    {
        conn.reset();

        auto c = ipc::Client::connect(path);
        if (!c || !c->is_open())
            return false;
        c->set_recv_timeout_ms(PUBLISHER_REPLY_TIMEOUT_MS);
        c->set_stall_timeout_ms(PUBLISHER_REPLY_TIMEOUT_MS);

        ipc::HelloPayload hello;
        hello.protocol_major = ipc::PROTOCOL_MAJOR;
        hello.protocol_minor = ipc::PROTOCOL_MINOR;
        hello.agent_build    = "spectra-publisher/0.1";
        hello.client_type    = "publisher";
        hello.capabilities   = ipc::CAPABILITY_FLATBUFFERS;
        {
            ipc::Message m;
            m.header.type        = ipc::MessageType::HELLO;
            m.payload            = ipc::encode_hello(hello);
            m.header.payload_len = static_cast<uint32_t>(m.payload.size());
            if (!c->send(m))
                return false;
        }

        auto welcome_msg = c->recv();
        if (!welcome_msg || welcome_msg->header.type != ipc::MessageType::WELCOME)
            return false;
        auto welcome = ipc::decode_welcome(welcome_msg->payload);
        if (!welcome)
            return false;

        conn       = std::move(c);
        session_id = welcome->session_id;
        unanswered = 0;

        ipc::ReqDeclareTopicPayload decl;
        decl.name          = name;
        decl.kind          = to_ipc_kind(kind);
        decl.unit          = unit;
        decl.ring_capacity = ring_capacity;
        if (!send_request_and_wait_ok(ipc::MessageType::REQ_DECLARE_TOPIC,
                                      ipc::encode_req_declare_topic(decl)))
        {
            conn.reset();
            return false;
        }
        return true;
    }

    // Try to reconnect, rate-limited by reconnect_backoff.  Returns true if
    // the connection is alive after the call (either it already was or the
    // reconnect succeeded).
    bool maybe_reconnect()
    {
        if (conn && conn->is_open())
            return true;
        const auto now = std::chrono::steady_clock::now();
        if (now < next_reconnect_attempt)
            return false;
        next_reconnect_attempt = now + reconnect_backoff;
        return connect_and_declare();
    }

    enum class Answer
    {
        Ok,
        Failed,   // refused, or the connection ended
        Late,     // the daemon has the request; its answer is still to come
    };

    bool send_request_and_wait_ok(ipc::MessageType type, std::vector<uint8_t> payload)
    {
        return request(type, std::move(payload)) == Answer::Ok;
    }

    // Samples that the daemon only does not confirm in time are not sent again:
    // they would be on the topic twice.
    bool send_samples(std::vector<uint8_t> payload)
    {
        return request(ipc::MessageType::REQ_PUBLISH_TOPIC_SAMPLES, std::move(payload))
               != Answer::Failed;
    }

    // False while the daemon has not answered a late request: it is busy, and a
    // publish loop does not wait for it again.
    bool caught_up()
    {
        while (unanswered != 0 && conn && conn->is_open())
        {
            ipc::PollSocket socket{.fd = conn->fd()};
            if (ipc::poll_sockets({&socket, 1}, 0) <= 0)
                return false;
            if (auto reply = conn->recv(); reply && reply->header.request_id == unanswered)
                unanswered = 0;
        }
        return true;
    }

    Answer request(ipc::MessageType type, std::vector<uint8_t> payload)
    {
        if (!conn || !conn->is_open())
            return Answer::Failed;
        ipc::Message msg;
        msg.header.type        = type;
        msg.header.request_id  = next_request_id++;
        msg.header.session_id  = session_id;
        msg.payload            = std::move(payload);
        msg.header.payload_len = static_cast<uint32_t>(msg.payload.size());
        if (!conn->send(msg))
            return Answer::Failed;
        // Wait for ack — RESP_OK or RESP_ERR, ignore stray events.
        const auto deadline = std::chrono::steady_clock::now()
                              + std::chrono::milliseconds(PUBLISHER_REPLY_TIMEOUT_MS);
        for (;;)
        {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now());
            ipc::PollSocket socket{.fd = conn->fd()};
            if (left.count() <= 0)
            {
                unanswered = msg.header.request_id;
                return Answer::Late;
            }
            const int ready = ipc::poll_sockets({&socket, 1}, static_cast<int>(left.count()));
            if (ready < 0)
                return Answer::Failed;
            if (ready == 0)
                continue;
            auto reply = conn->recv();
            if (!reply)
                return Answer::Failed;
            if (reply->header.request_id != msg.header.request_id)
                continue;
            if (reply->header.type == ipc::MessageType::RESP_OK)
                return Answer::Ok;
            report_refusal(*reply);
            return Answer::Failed;
        }
    }

    // Says once why the backend refuses this publisher: it tries again twice a second.
    void report_refusal(const ipc::Message& reply)
    {
        const auto err = ipc::decode_resp_err(reply.payload);
        if (!err || err->message == refusal)
            return;
        refusal = err->message;
        SPECTRA_LOG_WARN("publisher", "Topic '{}' is refused: {}", name, refusal);
    }
};

Publisher::~Publisher()                               = default;
Publisher::Publisher(Publisher&&) noexcept            = default;
Publisher& Publisher::operator=(Publisher&&) noexcept = default;

std::unique_ptr<Publisher> Publisher::create(std::string_view name)
{
    return Publisher::create(name, Publisher::Options{});
}

std::unique_ptr<Publisher> Publisher::create(std::string_view name, const Options& opts)
{
    if (name.empty())
        return nullptr;

    auto pub           = std::make_unique<Publisher>();
    pub->impl_         = std::make_unique<Impl>();
    auto& impl         = *pub->impl_;
    impl.name          = std::string(name);
    impl.kind          = opts.kind;
    impl.unit          = opts.unit;
    impl.ring_capacity = opts.ring_capacity;
    // Honour an explicit path (Options) OR $SPECTRA_SOCKET as a pinned target.
    // Otherwise leave empty so connect_and_declare() rediscovers each attempt.
    if (!opts.socket_path.empty())
        impl.explicit_socket_path = opts.socket_path;
    else if (const char* env = std::getenv("SPECTRA_SOCKET"); env && *env)
        impl.explicit_socket_path = env;

    if (!impl.connect_and_declare())
    {
        SPECTRA_LOG_DEBUG("publisher",
                          "spectra not running \u2014 publisher '{}' will auto-reconnect when the "
                          "daemon starts (samples silently dropped until then)",
                          impl.name);
        // Return the publisher in a disconnected state instead of nullptr.
        // publish() already handles a null conn: it calls maybe_reconnect() which
        // is rate-limited and drops samples silently, keeping the caller's loop alive.
        // This prevents a crash when the caller calls publish() without checking for null.
    }
    return pub;
}

bool Publisher::publish(double x, double y)
{
    if (!impl_ || impl_->kind != Kind::Scalar2D)
        return false;
    double buf[2] = {x, y};
    return publish(std::span<const double>(buf, 2));
}

bool Publisher::publish(double x, double y, double z)
{
    if (!impl_ || impl_->kind != Kind::Scalar3D)
        return false;
    double buf[3] = {x, y, z};
    return publish(std::span<const double>(buf, 3));
}

bool Publisher::publish(std::span<const double> interleaved)
{
    if (!impl_)
        return false;
    if (interleaved.empty())
        return true;
    size_t stride = stride_for(impl_->kind);
    if (interleaved.size() % stride != 0)
        return false;

    if (!impl_->caught_up())
    {
        impl_->dropped += interleaved.size() / stride;
        return true;
    }

    ipc::ReqPublishTopicSamplesPayload p;
    p.name = impl_->name;
    p.samples.assign(interleaved.begin(), interleaved.end());

    // First attempt — on the existing connection if any.
    if (impl_->conn && impl_->conn->is_open())
    {
        if (impl_->send_samples(ipc::encode_req_publish_topic_samples(p)))
            return true;
        // Send/recv failed — broker likely went away.  Drop the connection
        // and fall through to reconnect.
        impl_->conn.reset();
    }

    // Try to reconnect (rate-limited).  If the broker isn't back yet, drop
    // this sample and report success so the caller's loop keeps running — the
    // publisher will reattach as soon as the broker returns.
    const bool back = impl_->maybe_reconnect();
    if (back && impl_->send_samples(ipc::encode_req_publish_topic_samples(p)))
        return true;
    impl_->dropped += interleaved.size() / stride;
    return !back;
}

uint64_t Publisher::dropped() const noexcept
{
    return impl_ ? impl_->dropped : 0;
}

bool Publisher::is_connected() const noexcept
{
    return impl_ && impl_->conn && impl_->conn->is_open();
}

std::string_view Publisher::name() const noexcept
{
    return impl_ ? std::string_view{impl_->name} : std::string_view{};
}

Publisher::Kind Publisher::kind() const noexcept
{
    return impl_ ? impl_->kind : Kind::Scalar2D;
}

}   // namespace spectra
