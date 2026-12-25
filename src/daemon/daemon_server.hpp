#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <initializer_list>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../ipc/message.hpp"
#include "../ipc/transport.hpp"
#include "client_router.hpp"
#include "figure_export.hpp"
#include "figure_store.hpp"
#include "process_manager.hpp"
#include "publish_pacer.hpp"
#include "session_graph.hpp"
#include "topic_registry.hpp"
#include "window_feed.hpp"

namespace spectra::daemon
{

// Per-connection bookkeeping.
struct ClientSlot
{
    std::unique_ptr<ipc::Connection> conn;
    ipc::WindowId                    window_id      = ipc::INVALID_WINDOW;
    bool                             handshake_done = false;
    bool       is_source_client = false;   // true = app pushing figures (not a render agent)
    ClientType client_type      = ClientType::UNKNOWN;
    uint64_t   client_id        = 0;   // monotonic, set on accept
    // A window: it sent a heartbeat, so it opened; and the backend told it to close.
    bool opened  = false;
    bool closing = false;
    // The figures it streams live (REQ_ANIM_START).
    std::unordered_set<uint64_t> live_figures;
    // The figures an app sent, until it is told to end.
    std::vector<uint64_t> app_figures;
    // Every figure an app sent, by the id the app gives it.  Each app numbers
    // its figures from the same start, so the backend's id can differ.
    std::unordered_map<uint64_t, uint64_t> app_ids;
    // The figures a script made, or came back for (REQ_RECONNECT).
    std::unordered_set<uint64_t> client_figures;
    // It said goodbye (REQ_DISCONNECT): it does not come back for them.
    bool finished = false;
    // Protocol 2 document messages from an app, and its full documents
    // waiting for the STATE_SNAPSHOT that names their figures.
    ipc::DocumentReceiver                             documents;
    std::unordered_map<uint64_t, ipc::FigureDocument> unclaimed_documents;
};

// Return value from message handlers — tells the event loop how to advance.
enum class HandleResult
{
    Continue,           // advance iterator normally (++it)
    EraseAndContinue,   // erase current slot, iterator already advanced
    Shutdown,           // source client disconnected, shut down
};

class SamplesChunkAssembler;

// What an app changed in one of its figures while a window that shows it did
// not read: its state now goes in one update when the window reads again.
struct HeldAppChange
{
    bool                         whole      = false;   // the document with all samples
    bool                         properties = false;
    std::unordered_set<uint32_t> series;   // new samples, by series index
};

// How long the figures of a script whose connection was lost wait for it.
inline constexpr std::chrono::seconds RECONNECT_TIME{30};

// A figure whose app or script is gone.  It goes when no window shows it, but
// not before keep_until.
struct EndedFigure
{
    uint64_t                              id = 0;
    std::chrono::steady_clock::time_point keep_until{};
};

// Shared context passed to all message handlers.
struct DaemonContext
{
    SessionGraph&            graph;
    FigureStore&             store;
    WindowFeed&              feed;   // what the windows were sent of store's figures
    ProcessManager&          proc_mgr;
    std::vector<ClientSlot>& clients;
    std::atomic<bool>&       running;
    TopicRegistry&           topics;
    bool                     idle_exit = false;
    // Owned by the daemon main loop; reassembles chunked REQ_SET_SAMPLES.
    SamplesChunkAssembler* samples_chunks = nullptr;
    // Windows a client asked to close before their agent process had connected;
    // the close is delivered as soon as the agent says HELLO.
    std::unordered_set<ipc::WindowId> closing_windows;
    // Owned by the daemon main loop; paces client changes to the windows.
    // Null: every change goes at once.
    PublishPacer* pacer = nullptr;
    // False in a LocalClient: REQ_SHOW is refused, with a reason.
    bool has_windows = true;
    // Figures of apps and scripts that are gone (drop_ended_figures()).
    std::vector<EndedFigure> ended_figures = {};
    // By figure id; flush_due() sends them.
    std::unordered_map<uint64_t, HeldAppChange> held_app_changes = {};
    // Owned by the daemon main loop, which sends the answers.  Null: a figure
    // is exported while its client's request is handled.
    ExportQueue* exports = nullptr;
};

// Answers the clients whose figures were exported.
void answer_exports(DaemonContext& ctx);

// ─── Helper functions (shared across handlers) ─────────────────────────────

bool send_assign_figures(ipc::Connection&             conn,
                         ipc::WindowId                wid,
                         ipc::SessionId               sid,
                         const std::vector<uint64_t>& figure_ids,
                         uint64_t                     active_figure_id);

bool send_state_snapshot(ipc::Connection&                 conn,
                         ipc::WindowId                    wid,
                         ipc::SessionId                   sid,
                         const ipc::StateSnapshotPayload& snap);

// Sends a window the figures @p figure_ids: their documents and samples, then
// the snapshot that names them (without axes and series) and the knobs.
bool send_figures(ipc::Connection&             conn,
                  ipc::WindowId                wid,
                  ipc::SessionId               sid,
                  const FigureStore&           store,
                  WindowFeed&                  feed,
                  const std::vector<uint64_t>& figure_ids);

bool send_state_diff(ipc::Connection&             conn,
                     ipc::WindowId                wid,
                     ipc::SessionId               sid,
                     const ipc::StateDiffPayload& diff);

bool send_close_window(ipc::Connection&   conn,
                       ipc::WindowId      wid,
                       ipc::SessionId     sid,
                       const std::string& reason);

bool send_python_response(ipc::Connection&            conn,
                          ipc::MessageType            type,
                          ipc::SessionId              sid,
                          ipc::RequestId              req_id,
                          const std::vector<uint8_t>& payload);

bool send_resp_err(ipc::Connection&   conn,
                   ipc::SessionId     sid,
                   ipc::RequestId     req_id,
                   uint32_t           code,
                   const std::string& message);

// Answers a request this version does not know, so that a client of a later one
// does not wait for it.  Nothing for a message that is not a request.
void refuse_unknown_request(ipc::Connection& conn, ipc::SessionId sid, const ipc::Message& msg);

bool send_resp_ok(ipc::Connection& conn,
                  ipc::SessionId   sid,
                  ipc::RequestId   req_id,
                  ipc::WindowId    wid = ipc::INVALID_WINDOW);

// Sends the windows the changes @p diff made to the model: each window that
// shows a changed figure gets that figure's update (a document or samples,
// WindowFeed::window_updates()), and every window a STATE_DIFF with the ops
// that are not part of a document.  @p skip_window (a window whose own change
// this is) gets no properties-only document, but the samples and structure
// changes all the same.  @p changed names figures changed without an op.
void publish_to_windows(DaemonContext&               ctx,
                        const ipc::StateDiffPayload& diff,
                        ipc::WindowId                skip_window = ipc::INVALID_WINDOW,
                        std::span<const uint64_t>    changed     = {});

// Sends STATE_OPS @p p to every window that shows figure p.figure_id.
void send_state_ops(DaemonContext& ctx, const ipc::StateOpsPayload& p);

// Call before a client's request changes the part @p what of figure @p id (any
// number that names the part): sends the frame that waits when it changed the same
// part before, so that windows get whole frames (PublishPacer).
void     begin_change(DaemonContext& ctx, uint64_t id, uint64_t what);
uint64_t part_id(ipc::MessageType type, std::initializer_list<uint64_t> numbers);

// Whether every window that shows figure @p id took all it was sent.
bool windows_ready(const DaemonContext& ctx, uint64_t id);

// Whether a message of type @p t is a client's change that the windows may
// get later (PublishPacer).
bool defers_publish(ipc::MessageType t);

// While alive, publish_to_windows() may hold back the change a message of
// type @p t makes (defers_publish()).  A window's own change
// (REQ_APPLY_OPS) first sends everything that waits, so that the windows get
// both in the order the model took them.  No-op without ctx.pacer.
class PublishScope
{
   public:
    PublishScope(DaemonContext& ctx, ipc::MessageType t);
    ~PublishScope();
    PublishScope(const PublishScope&)            = delete;
    PublishScope& operator=(const PublishScope&) = delete;

   private:
    DaemonContext& ctx_;
};

// Sends every waiting figure's update now.
void flush_waiting(DaemonContext& ctx);
// Sends figure @p id's update now, if one waits.
void flush_waiting(DaemonContext& ctx, uint64_t id);
// Sends the waiting figures that are due and whose windows are ready.
void flush_due(DaemonContext& ctx);
// How long the loop may sleep before flush_due() has work, in ms; -1 when
// nothing waits, or only for a window (waits_to_send()).
int publish_timeout_ms(const DaemonContext& ctx);
// Whether something waits until the socket of @p c takes more: the loop polls
// it for writing.
bool waits_to_send(const DaemonContext& ctx, const ClientSlot& c);

// Switches the continuous redraw of a figure's windows on or off, for windows
// that open later too.
void set_live_fps(DaemonContext& ctx, uint64_t figure_id, bool live, float fps);

// publish_to_windows().
void broadcast_diff_to_agents(DaemonContext& ctx, const ipc::StateDiffPayload& diff);

// publish_to_windows(), and the STATE_DIFF to every other handshaked client.
void broadcast_diff_to_all(DaemonContext& ctx, const ipc::StateDiffPayload& diff);

// Notify all Python clients about a window closed event.
void notify_python_window_closed(DaemonContext&     ctx,
                                 uint64_t           figure_id,
                                 ipc::WindowId      window_id,
                                 const std::string& reason);

// Tell each app that sent figures to end when none of them is in a window any
// more.
void end_apps_without_windows(DaemonContext& ctx);

// Removes the figures of apps and scripts that are gone from the model once no
// window shows them: nobody can show them again.
void drop_ended_figures(DaemonContext& ctx);

// Whether another client is connected, or a window shows a figure that the app
// @p slot did not send.
bool others_use_backend(const DaemonContext& ctx, const ClientSlot& slot);

// The reason of EVT_WINDOW_CLOSED for a window whose process ended (@p how) or
// whose connection was lost before it opened.  Clients look for the first words.
std::string failed_to_start(const std::string& how);

// Release everything a client slot owns before the slot is erased: removes its
// agent from the session graph (notifying Python clients about orphaned
// figures with `reason`) and marks the topics it published offline (then
// broadcasts the topic-list change). Every path that erases a slot must call
// this first. Idempotent: it clears slot.window_id and slot.client_id.
void release_client_slot(DaemonContext& ctx, ClientSlot& slot, const std::string& reason);

}   // namespace spectra::daemon
