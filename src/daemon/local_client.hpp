#pragma once

#include <atomic>
#include <mutex>
#include <vector>

#include "../ipc/message.hpp"
#include "daemon_server.hpp"
#include "python_message_handler.hpp"

namespace spectra::daemon
{

// The backend for one client inside the client's own process: it answers the
// requests of the Python and Rust clients with the same handlers as
// spectra-backend, on figures of its own, without a socket, windows or other
// processes.  What needs those is refused with error 501 and the reason
// (showing a figure, topics, window messages).
//
// Thread-safe: one request at a time.
class LocalClient
{
   public:
    LocalClient();
    ~LocalClient();
    LocalClient(const LocalClient&)            = delete;
    LocalClient& operator=(const LocalClient&) = delete;

    // The answers to @p msg, in order.  Never throws: an exception while
    // handling the request becomes error 500.
    std::vector<ipc::Message> request(const ipc::Message& msg) noexcept;

   private:
    void hello(const ipc::Message& msg);
    void refuse(const ipc::Message& msg, uint32_t code, const std::string& why);
    std::vector<ipc::Message> failed(const ipc::Message& msg, const char* what) noexcept;

    std::mutex                mutex_;
    std::vector<ipc::Message> replies_;   // of the request being handled

    SessionGraph            graph_;
    FigureStore             store_;
    WindowFeed              feed_{store_};
    ProcessManager          processes_;
    std::vector<ClientSlot> clients_;   // the one client
    std::atomic<bool>       running_{true};
    TopicRegistry           topics_;
    SamplesChunkAssembler   chunks_;
    DaemonContext           ctx_;
};

}   // namespace spectra::daemon
