#pragma once

#include "daemon_server.hpp"

namespace spectra::daemon
{

// Handles messages from render agents and the source app client:
// HELLO, EVT_HEARTBEAT, REQ_CREATE_WINDOW, REQ_CLOSE_WINDOW, REQ_DETACH_FIGURE,
// EVT_WINDOW, EVT_INPUT, STATE_SNAPSHOT, STATE_DIFF, ACK_STATE.

HandleResult handle_hello(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);
HandleResult handle_heartbeat(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);
HandleResult handle_req_create_window(DaemonContext&      ctx,
                                      ClientSlot&         slot,
                                      const ipc::Message& msg);
HandleResult handle_req_close_window(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);
HandleResult handle_req_detach_figure(DaemonContext&      ctx,
                                      ClientSlot&         slot,
                                      const ipc::Message& msg);
HandleResult handle_evt_window(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);
HandleResult handle_evt_input(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);
HandleResult handle_state_snapshot(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);
HandleResult handle_state_diff(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);
// STATE_DOCUMENT, STATE_SAMPLES and STATE_DOCUMENT_END from an app.
HandleResult handle_document_message(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);
// REQ_APPLY_OPS from a window: its structure change, applied to the model
// (FigureModel::apply_ops()) and sent as STATE_OPS to every window that shows
// the figure, the sender too; or refused with RESP_ERR (400 bad payload, 403
// an app's figure, 404 unknown figure, 409 the ops do not apply).
HandleResult handle_req_apply_ops(DaemonContext& ctx, ClientSlot& slot, const ipc::Message& msg);

}   // namespace spectra::daemon
