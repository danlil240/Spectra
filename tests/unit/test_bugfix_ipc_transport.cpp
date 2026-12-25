// Regression tests for ipc transport / publisher discovery fixes.

#include <gtest/gtest.h>

#ifndef _WIN32
    #include <fcntl.h>
#endif

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>

#include <spectra/topic.hpp>

#include "ipc/codec.hpp"
#include "ipc/message.hpp"
#include "ipc/transport.hpp"

#include "platform/win32_process.hpp"
#include "sockets.hpp"

#ifndef _WIN32
    #include <pthread.h>
    #include <sys/wait.h>
    #include <unistd.h>
#endif

using namespace spectra::ipc;
using namespace spectra::test;
namespace fs = std::filesystem;

namespace
{

std::string unique_sock(const std::string& tag)
{
    static std::atomic<int> counter{0};
    const std::string       name = "spectra-bugfix-" + tag + "-" + std::to_string(own_pid()) + "-"
                             + std::to_string(counter++) + ".sock";
    return (fs::temp_directory_path() / name).string();
}

#ifndef _WIN32
void noop_handler(int) {}
#endif

}   // namespace

// ─── Bug #89: EINTR is retried, not treated as connection loss ──────────────

#ifndef _WIN32   // no signals there
TEST(BugfixIpcTransport, RecvRetriesOnEintr)
{
    struct sigaction sa
    {
    };
    struct sigaction old_sa
    {
    };
    sa.sa_handler = noop_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;   // no SA_RESTART: blocking read() returns EINTR
    ASSERT_EQ(::sigaction(SIGUSR1, &sa, &old_sa), 0);

    const std::string path = unique_sock("eintr");
    Server            server;
    ASSERT_TRUE(server.listen(path));

    auto client = Client::connect(path);
    ASSERT_NE(client, nullptr);
    auto server_conn = server.accept();
    ASSERT_NE(server_conn, nullptr);

    std::atomic<bool>      started{false};
    std::optional<Message> got;
    pthread_t              reader_tid{};
    std::thread            reader(
        [&]()
        {
            reader_tid = ::pthread_self();
            started    = true;
            got        = server_conn->recv();
        });
    while (!started)
        std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    ::pthread_kill(reader_tid, SIGUSR1);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    Message m;
    m.header.type = MessageType::EVT_HEARTBEAT;
    m.payload     = {1, 2, 3};
    ASSERT_TRUE(client->send(m));
    reader.join();

    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got->payload.size(), 3u);
    EXPECT_TRUE(server_conn->is_open());

    ::sigaction(SIGUSR1, &old_sa, nullptr);
    server.close();
}
#endif

// ─── Bug #42: a peer stalling mid-frame cannot block recv() forever ─────────

TEST(BugfixIpcTransport, StallMidHeaderTimesOut)
{
    const std::string path = unique_sock("stallhdr");
    Server            server;
    ASSERT_TRUE(server.listen(path));
    auto client = Client::connect(path);
    ASSERT_NE(client, nullptr);
    auto server_conn = server.accept();
    ASSERT_NE(server_conn, nullptr);
    server_conn->set_stall_timeout_ms(100);

    Message m;
    m.header.type = MessageType::EVT_HEARTBEAT;
    auto wire     = encode_message(m);
    ASSERT_TRUE(send_raw(client->fd(), wire.data(), 10));

    auto t0  = std::chrono::steady_clock::now();
    auto got = server_conn->recv();
    auto dt  = std::chrono::steady_clock::now() - t0;
    EXPECT_FALSE(got.has_value());
    EXPECT_LT(dt, std::chrono::seconds(3));
    EXPECT_FALSE(server_conn->is_open());   // stream desynced -> closed
    server.close();
}

TEST(BugfixIpcTransport, StallMidPayloadWithHugeLengthTimesOut)
{
    const std::string path = unique_sock("stallpl");
    Server            server;
    ASSERT_TRUE(server.listen(path));
    auto client = Client::connect(path);
    ASSERT_NE(client, nullptr);
    auto server_conn = server.accept();
    ASSERT_NE(server_conn, nullptr);
    server_conn->set_stall_timeout_ms(100);

    // Header claims a ~256 MiB payload; only a few bytes are ever sent.
    Message m;
    m.header.type = MessageType::EVT_HEARTBEAT;
    m.payload.assign(16, 0xAB);
    auto wire = encode_message(m);
    // Patch payload_len by re-encoding the header with a large length.
    MessageHeader hdr = m.header;
    hdr.payload_len   = static_cast<uint32_t>(MAX_PAYLOAD_SIZE);
    std::vector<uint8_t> hdr_bytes;
    encode_header(hdr, hdr_bytes);
    ASSERT_EQ(hdr_bytes.size(), HEADER_SIZE);
    ASSERT_TRUE(send_raw(client->fd(), hdr_bytes.data(), hdr_bytes.size()));
    ASSERT_TRUE(send_raw(client->fd(), wire.data() + HEADER_SIZE, 16));

    auto t0  = std::chrono::steady_clock::now();
    auto got = server_conn->recv();
    auto dt  = std::chrono::steady_clock::now() - t0;
    EXPECT_FALSE(got.has_value());
    EXPECT_LT(dt, std::chrono::seconds(3));
    server.close();
}

TEST(BugfixIpcTransport, LargePayloadStillRoundTrips)
{
    const std::string path = unique_sock("large");
    Server            server;
    ASSERT_TRUE(server.listen(path));
    auto client = Client::connect(path);
    ASSERT_NE(client, nullptr);
    auto server_conn = server.accept();
    ASSERT_NE(server_conn, nullptr);

    Message m;
    m.header.type = MessageType::EVT_HEARTBEAT;
    m.payload.resize(3u * 1024u * 1024u + 17u);
    for (size_t i = 0; i < m.payload.size(); ++i)
        m.payload[i] = static_cast<uint8_t>(i * 31u);

    std::thread writer([&]() { EXPECT_TRUE(client->send(m)); });
    auto        got = server_conn->recv();
    writer.join();
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got->payload, m.payload);
    server.close();
}

TEST(BugfixIpcTransport, RecvTimeoutWithNoData)
{
    const std::string path = unique_sock("rto");
    Server            server;
    ASSERT_TRUE(server.listen(path));
    auto client = Client::connect(path);
    ASSERT_NE(client, nullptr);
    auto server_conn = server.accept();
    ASSERT_NE(server_conn, nullptr);

    client->set_recv_timeout_ms(100);
    auto t0  = std::chrono::steady_clock::now();
    auto got = client->recv();
    EXPECT_FALSE(got.has_value());
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(3));
    server.close();
}

// ─── Bug #90: listen() must not steal a live socket; close() must not unlink
//              a socket another server bound ───────────────────────────────────

TEST(BugfixIpcTransport, ListenRefusesLiveSocket)
{
    const std::string path = unique_sock("live");
    Server            first;
    ASSERT_TRUE(first.listen(path));

    Server second;
    EXPECT_FALSE(second.listen(path));

    // First server is still reachable.
    auto c = Client::connect(path);
    ASSERT_NE(c, nullptr);
    auto accepted = first.accept();
    EXPECT_NE(accepted, nullptr);
    first.close();
}

TEST(BugfixIpcTransport, ListenReplacesStaleSocket)
{
    const std::string path = unique_sock("stale");
    ASSERT_TRUE(make_stale_socket(path));
    Server server;
    EXPECT_TRUE(server.listen(path));
    server.close();
    EXPECT_FALSE(file_exists(path));
}

TEST(BugfixIpcTransport, CloseDoesNotUnlinkReplacedSocket)
{
    const std::string path = unique_sock("replaced");
    Server            first;
    ASSERT_TRUE(first.listen(path));
    ASSERT_EQ(std::remove(path.c_str()), 0);   // e.g. removed externally

    Server second;
    ASSERT_TRUE(second.listen(path));

    first.close();   // must not remove second's socket
    EXPECT_TRUE(file_exists(path));
    auto c = Client::connect(path);
    EXPECT_NE(c, nullptr);

    second.close();
    EXPECT_FALSE(file_exists(path));
}

// ─── QA H4: sockets of killed processes are swept ───────────────────────────

TEST(BugfixIpcTransport, RemoveStaleSocketsOnlyTouchesDeadOwners)
{
    const fs::path dir = fs::temp_directory_path() / ("spectra-sweep-" + std::to_string(own_pid()));
    fs::remove_all(dir);
    fs::create_directories(dir);

    // A pid that certainly is not running: a child that already exited.
#ifdef _WIN32
    const auto ended = spectra::platform::start_program("C:/Windows/System32/whoami.exe", {});
    ASSERT_TRUE(ended);
    spectra::platform::wait_for_exit(ended);   // its handle stays open
    const int child = ended.pid;
#else
    const pid_t child = ::fork();
    if (child == 0)
        ::_exit(0);
    ASSERT_GT(child, 0);
    ::waitpid(child, nullptr, 0);
#endif

    const std::string dead  = (dir / ("spectra-" + std::to_string(child) + ".sock")).string();
    const std::string mine  = (dir / ("spectra-" + std::to_string(own_pid()) + ".sock")).string();
    const std::string other = (dir / "spectra-backend-x.sock").string();
    ASSERT_TRUE(make_stale_socket(dead));
    ASSERT_TRUE(make_stale_socket(mine));
    ASSERT_TRUE(make_stale_socket(other));

    EXPECT_EQ(remove_stale_sockets(dir.string()), 1u);
    EXPECT_FALSE(file_exists(dead));
    EXPECT_TRUE(file_exists(mine));    // our own pid: never touched
    EXPECT_TRUE(file_exists(other));   // not spectra-<pid>.sock

    // A dead owner's socket that something still answers on is kept.
    Server server;
    ASSERT_TRUE(server.listen(dead));
    EXPECT_EQ(remove_stale_sockets(dir.string()), 0u);
    EXPECT_TRUE(file_exists(dead));
    server.close();
    fs::remove_all(dir);
}

#ifndef _WIN32
// In a directory that others can write to, another account's socket may pose as
// a backend.  Only root can make such a file here.
TEST(BugfixIpcTransport, ForeignSocketsInASharedDirectoryAreIgnored)
{
    ScopedRuntimeDir  runtime;
    const std::string dir  = runtime_dir();
    const std::string path = dir + "/spectra-100.sock";
    Server            server;
    ASSERT_TRUE(server.listen(path));
    fs::permissions(dir, fs::perms::all | fs::perms::sticky_bit);
    EXPECT_EQ(broker_sockets().size(), 1u);
    if (::lchown(path.c_str(), 1, static_cast<gid_t>(-1)) != 0)
        GTEST_SKIP() << "needs root";
    EXPECT_TRUE(broker_sockets().empty());
    // Nobody else can write to this one: whoever set it up is trusted.
    fs::permissions(dir, fs::perms::owner_all);
    EXPECT_EQ(broker_sockets().size(), 1u);
}
#endif

// ─── Bug #41: publisher discovery skips stale/automation sockets ────────────

TEST(BugfixIpcTransport, PublisherSkipsStaleAndAutomationSockets)
{
    ScopedRuntimeDir runtime;
    EnvGuard         sock_guard("SPECTRA_SOCKET");
    sock_guard.unset();
    const std::string dir = runtime_dir();

    const std::string broker_path = dir + "/spectra-100.sock";
    const std::string stale_path  = dir + "/spectra-200.sock";
    const std::string auto_path   = dir + "/spectra-auto-300.sock";

    Server broker;
    ASSERT_TRUE(broker.listen(broker_path));
    ASSERT_TRUE(make_stale_socket(stale_path));
    Server automation;   // never replies, like the JSON-lines automation server
    ASSERT_TRUE(automation.listen(auto_path));

    // Broker oldest, stale socket newer, automation socket newest.
    ASSERT_TRUE(set_age(broker_path, 30));
    ASSERT_TRUE(set_age(stale_path, 10));
    ASSERT_TRUE(set_age(auto_path, 0));
    const std::vector<std::string> found = broker_sockets();
    ASSERT_EQ(found.size(), 2u);
    EXPECT_TRUE(found[0].ends_with("spectra-200.sock"));
    EXPECT_TRUE(found[1].ends_with("spectra-100.sock"));

    std::atomic<bool> declared{false};
    std::atomic<bool> stop{false};
    std::thread       broker_thread(
        [&]()
        {
            std::unique_ptr<Connection> conn;
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (!conn && !stop && std::chrono::steady_clock::now() < deadline)
            {
                conn = broker.try_accept();
                if (!conn)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            if (!conn)
                return;
            auto hello = conn->recv();
            if (!hello || hello->header.type != MessageType::HELLO)
                return;
            Message welcome;
            welcome.header.type = MessageType::WELCOME;
            welcome.payload     = encode_welcome({42, INVALID_WINDOW, 1, 5000, "inproc"});
            conn->send(welcome);
            auto decl = conn->recv();
            if (!decl || decl->header.type != MessageType::REQ_DECLARE_TOPIC)
                return;
            Message ok;
            ok.header.type       = MessageType::RESP_OK;
            ok.header.request_id = decl->header.request_id;
            ok.payload           = encode_resp_ok({decl->header.request_id});
            conn->send(ok);
            declared = true;
            // Keep the connection open until the test is done.
            while (!stop)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        });

    auto t0  = std::chrono::steady_clock::now();
    auto pub = spectra::Publisher::create("bugfix/topic");
    auto dt  = std::chrono::steady_clock::now() - t0;
    ASSERT_NE(pub, nullptr);
    EXPECT_TRUE(pub->is_connected());
    EXPECT_LT(dt, std::chrono::seconds(5));

    stop = true;
    broker_thread.join();
    EXPECT_TRUE(declared.load());

    pub.reset();
    broker.close();
    automation.close();
}

TEST(BugfixIpcTransport, PublisherDoesNotHangOnSilentPeer)
{
    const std::string path = unique_sock("silent");
    Server            silent;   // accepts at the kernel level but never replies
    ASSERT_TRUE(silent.listen(path));

    spectra::Publisher::Options opts;
    opts.socket_path = path;
    auto t0          = std::chrono::steady_clock::now();
    auto pub         = spectra::Publisher::create("bugfix/silent", opts);
    auto dt          = std::chrono::steady_clock::now() - t0;
    ASSERT_NE(pub, nullptr);
    EXPECT_FALSE(pub->is_connected());
    EXPECT_LT(dt, std::chrono::seconds(10));
    silent.close();
}

// ─── A peer that does not read does not hold the sender up ──────────────────

namespace
{
Message numbered(uint64_t id, size_t bytes)
{
    Message m;
    m.header.type       = MessageType::STATE_DIFF;
    m.header.request_id = id;
    m.payload.assign(bytes, static_cast<uint8_t>(id));
    return m;
}
}   // namespace

TEST(BufferedSend, DoesNotWaitAndKeepsTheOrder)
{
    int fds[2] = {-1, -1};
    ASSERT_TRUE(roomy_socketpair(fds));
    Connection backend(fds[0]);
    Connection peer(fds[1]);
    backend.set_buffered_send({});

    constexpr size_t BYTES = 300'000;
    const auto       start = std::chrono::steady_clock::now();
    for (uint64_t i = 0; i < 40; ++i)   // 12 MB: far more than the socket takes
        ASSERT_TRUE(backend.send(numbered(i, BYTES)));
    // A send that waits gives up after 10 s (see roomy_socketpair()).
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(5));
    EXPECT_GT(backend.unsent(), 1'000'000u);

    std::thread reader(
        [&]
        {
            for (uint64_t i = 0; i < 40; ++i)
            {
                const auto m = peer.recv();
                ASSERT_TRUE(m) << i;
                EXPECT_EQ(m->header.request_id, i);
                EXPECT_EQ(m->payload, numbered(i, BYTES).payload) << i;
            }
        });
    while (backend.unsent() > 0)
    {
        PollSocket s{.fd = backend.fd(), .want_write = true};
        ASSERT_GE(poll_sockets({&s, 1}, 10'000), 1);
        ASSERT_TRUE(backend.flush());
    }
    reader.join();
}

TEST(BufferedSend, ClosesAPeerOnlyWhenItIsStuckAndTooMuchWaits)
{
    int fds[2] = {-1, -1};
    ASSERT_TRUE(roomy_socketpair(fds));
    Connection backend(fds[0]);
    Connection peer(fds[1]);

    // Much waits, but the peer took something a moment ago.
    backend.set_buffered_send({.bytes = 1000, .stuck = std::chrono::hours(1)});
    for (uint64_t i = 0; i < 40; ++i)
        ASSERT_TRUE(backend.send(numbered(i, 300'000)));

    // The peer took nothing for long, but little waits.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    backend.set_buffered_send({.bytes = size_t{1} << 30, .stuck = std::chrono::milliseconds(1)});
    EXPECT_TRUE(backend.send(numbered(40, 10)));

    backend.set_buffered_send({.bytes = 1000, .stuck = std::chrono::milliseconds(1)});
    EXPECT_FALSE(backend.send(numbered(41, 10)));
    EXPECT_FALSE(backend.is_open());
}

// A daemon that was busy for longer than the publisher waits got the samples
// twice, over a second connection.
TEST(PublisherLateAnswer, SamplesAreSentOnce)
{
    const std::string path = unique_sock("late");
    Server            broker;
    ASSERT_TRUE(broker.listen(path));
    std::atomic<int>  batches{0};
    std::atomic<bool> answer{false};
    std::atomic<bool> stop{false};
    std::thread       daemon(
        [&]
        {
            std::vector<std::unique_ptr<Connection>>      conns;
            std::vector<std::pair<Connection*, uint64_t>> late;
            const auto                                    ok = [](Connection& c, uint64_t id)
            {
                Message m;
                m.header.type       = MessageType::RESP_OK;
                m.header.request_id = id;
                m.payload           = encode_resp_ok({id});
                c.send(m);
            };
            while (!stop)
            {
                if (auto c = broker.try_accept())
                    conns.push_back(std::move(c));
                for (auto& c : conns)
                {
                    PollSocket socket{.fd = c->fd()};
                    if (!c->is_open() || poll_sockets({&socket, 1}, 5) <= 0)
                        continue;
                    const auto m = c->recv();
                    if (!m)
                        continue;
                    if (m->header.type == MessageType::HELLO)
                    {
                        Message welcome;
                        welcome.header.type = MessageType::WELCOME;
                        welcome.payload = encode_welcome({42, INVALID_WINDOW, 1, 5000, ""});
                        c->send(welcome);
                    }
                    else if (m->header.type == MessageType::REQ_DECLARE_TOPIC)
                        ok(*c, m->header.request_id);
                    else if (m->header.type == MessageType::REQ_PUBLISH_TOPIC_SAMPLES)
                    {
                        ++batches;
                        if (answer)
                            ok(*c, m->header.request_id);
                        else
                            late.emplace_back(c.get(), m->header.request_id);
                    }
                }
                if (answer)
                    for (; !late.empty(); late.pop_back())
                        ok(*late.back().first, late.back().second);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });

    spectra::Publisher::Options opts;
    opts.socket_path = path;
    auto pub         = spectra::Publisher::create("late", opts);
    ASSERT_TRUE(pub && pub->is_connected());
    EXPECT_TRUE(pub->publish(1.0, 2.0));   // waits as long as it does
    EXPECT_EQ(batches, 1);
    EXPECT_EQ(pub->dropped(), 0u);

    // The loop goes on while the daemon is busy...
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_TRUE(pub->publish(2.0, 2.0));
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(1));
    EXPECT_EQ(pub->dropped(), 1u);
    // ...and publishes again once it answers.
    answer = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_TRUE(pub->publish(3.0, 2.0));
    EXPECT_EQ(batches, 2);
    EXPECT_EQ(pub->dropped(), 1u);

    stop = true;
    daemon.join();
    broker.close();
}

#ifndef _WIN32
// The windows that a backend starts held its sockets too: after a crash of the
// backend, clients connected to nobody, and nobody saw a connection end.
TEST(BugfixIpcTransport, SocketsAreNotPassedToStartedPrograms)
{
    const std::string path = unique_sock("cloexec");
    Server            server;
    ASSERT_TRUE(server.listen(path));
    const auto client   = Client::connect(path);
    const auto accepted = server.accept();
    ASSERT_TRUE(client && accepted);
    for (const int fd : {server.listen_fd(), client->fd(), accepted->fd()})
        EXPECT_TRUE(::fcntl(fd, F_GETFD) & FD_CLOEXEC);
}
#endif
