#pragma once

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
    #include <process.h>
    #ifdef __MINGW32__
        #include <sys/types.h>
    #elif defined(_MSC_VER)
using pid_t = int;
    #endif
#else
    #include <sys/types.h>
#endif

#include "../ipc/message.hpp"
#include "../platform/win32_process.hpp"

namespace spectra::daemon
{

// Tracks a spawned agent process.
struct ProcessEntry
{
    pid_t         pid       = 0;
    ipc::WindowId window_id = ipc::INVALID_WINDOW;
    std::string   socket_path;
    bool          alive = true;
#ifdef _WIN32
    platform::ChildProcess process;
#endif
};

// Manages spawning and tracking of window-agent processes.
// Thread-safe — all public methods lock the internal mutex.
class ProcessManager
{
   public:
    ProcessManager() = default;

    // Set the path to the agent binary.
    void               set_agent_path(const std::string& path) { agent_path_ = path; }
    const std::string& agent_path() const { return agent_path_; }

    // Set the socket path that agents should connect to.
    void set_socket_path(const std::string& path) { socket_path_ = path; }

    // Spawn the process of window @p wid. Returns the PID on success, -1 on failure.
    // The agent will be launched with:
    //   spectra-window --socket <socket_path> --cascade-index <live agent count>
    //                  --window <wid>
    pid_t spawn_agent_for_window(ipc::WindowId wid);

    // Check if a PID is still alive (via waitpid WNOHANG).
    bool is_alive(pid_t pid) const;

    struct Ended
    {
        pid_t         pid       = 0;
        ipc::WindowId window_id = ipc::INVALID_WINDOW;
        std::string   how;   // "exit code 1", "signal 11"
    };

    // Reaps the child processes that ended.
    std::vector<Ended> reap_finished();

    // Get the number of tracked processes.
    size_t process_count() const;

    // Get all tracked process entries.
    std::vector<ProcessEntry> all_processes() const;

    // Ask every agent to end.  On Windows there is nothing to send: an agent
    // ends by itself when the backend closes its connection.
    void terminate_all() const;

    // Remove a process entry by PID.
    void remove_process(pid_t pid);

    // Associate a window ID with a PID (after handshake).
    void set_window_id(pid_t pid, ipc::WindowId wid);

    // Find PID by window ID. Returns 0 if not found.
    pid_t pid_for_window(ipc::WindowId wid) const;

   private:
    mutable std::mutex                      mu_;
    std::string                             agent_path_;
    std::string                             socket_path_;
    std::unordered_map<pid_t, ProcessEntry> processes_;
};

}   // namespace spectra::daemon
