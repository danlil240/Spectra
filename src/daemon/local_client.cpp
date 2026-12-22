#include "local_client.hpp"

#include <exception>
#include <string>
#include <utility>

#include "../ipc/codec.hpp"

namespace spectra::daemon
{

namespace
{

constexpr uint64_t CLIENT_ID = 1;

// An export runs a headless App, which takes over the process's signal
// handlers while it runs: one at a time in a process, whatever the client.
std::mutex& export_mutex()
{
    static std::mutex m;
    return m;
}

}   // namespace

LocalClient::LocalClient()
    : ctx_{graph_,
           store_,
           feed_,
           processes_,
           clients_,
           running_,
           topics_,
           /*idle_exit=*/false,
           &chunks_,
           {},
           /*pacer=*/nullptr,
           /*has_windows=*/false}
{
    ClientSlot slot;
    slot.conn        = ipc::Connection::to_queue(replies_);
    slot.client_type = ClientType::PYTHON;
    slot.client_id   = CLIENT_ID;
    clients_.push_back(std::move(slot));
}

LocalClient::~LocalClient() = default;

void LocalClient::refuse(const ipc::Message& msg, uint32_t code, const std::string& why)
{
    send_resp_err(*clients_[0].conn, graph_.session_id(), msg.header.request_id, code, why);
}

void LocalClient::hello(const ipc::Message& msg)
{
    const auto hello = ipc::decode_hello(msg.payload);
    if (!hello)
        return refuse(msg, 400, "Bad HELLO payload");
    if (const auto reason = ipc::protocol_mismatch_reason(*hello))
        return refuse(msg, ipc::ERR_PROTOCOL_VERSION, *reason);
    if (classify_client(*hello) != ClientType::PYTHON)
        return refuse(msg, 501, "Only a client that makes figures can run in the process itself");
    clients_[0].handshake_done = true;

    ipc::WelcomePayload wp;
    wp.session_id     = graph_.session_id();
    wp.mode           = "local";
    wp.protocol_major = ipc::PROTOCOL_MAJOR;
    wp.protocol_minor = ipc::PROTOCOL_MINOR;
    send_python_response(*clients_[0].conn,
                         ipc::MessageType::WELCOME,
                         wp.session_id,
                         msg.header.request_id,
                         ipc::encode_welcome(wp));
}

std::vector<ipc::Message> LocalClient::request(const ipc::Message& msg) noexcept
{
    const std::lock_guard<std::mutex> lock(mutex_);
    replies_.clear();
    try
    {
        std::unique_lock<std::mutex> exporting;
        if (msg.header.type == ipc::MessageType::REQ_EXPORT_FIGURE)
            exporting = std::unique_lock<std::mutex>(export_mutex());

        if (msg.header.type == ipc::MessageType::HELLO)
            hello(msg);
        else if (!handle_client_request(ctx_, clients_[0], msg))
            refuse(msg,
                   501,
                   "This request needs the Spectra backend: the session draws in its own process");
        if (!clients_[0].conn->is_open())   // REQ_DISCONNECT
        {
            chunks_.drop_client(CLIENT_ID);
            clients_[0].conn = ipc::Connection::to_queue(replies_);
        }
        return std::exchange(replies_, {});
    }
    catch (const std::exception& e)
    {
        return failed(msg, e.what());
    }
    catch (...)
    {
        return failed(msg, "unknown exception");
    }
}

std::vector<ipc::Message> LocalClient::failed(const ipc::Message& msg, const char* what) noexcept
{
    replies_.clear();
    try
    {
        refuse(msg, 500, std::string("The request failed: ") + what);
    }
    catch (...)   // no memory for the answer either
    {
        replies_.clear();
    }
    return std::exchange(replies_, {});
}

}   // namespace spectra::daemon
